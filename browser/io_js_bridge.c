// Bidirectional Io-JS bridge.
// Io side: JSObject proto with forward dispatch to JS via binary serialization.
// JS side: Proxy wrapping Io objects via ioHandles.

#include "IoState.h"
#include "IoObject.h"
#include "IoSeq.h"
#include "IoNumber.h"
#include "IoList.h"
#include "IoMap.h"
#include "IoTag.h"
#include "IoMessage.h"
#include "PHash_inline.h"
#include "IoState_symbols.h"
#include "io_js_bridge.h"
#include "io_future.h"
#include "IoBigInt.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stddef.h>

// ---- Proto ID ----

static const char *protoId = "JSObject";

// ---- JsTypes undefined singleton ----

IoObject *ioUndefined = NULL;

#define HANDLE(self) ((int)(intptr_t)IoObject_dataPointer(self))
#define SET_HANDLE(self, h) IoObject_setDataPointer_(self, (void *)(intptr_t)(h))

static IoObject *IoJSObject_rawClone(IoObject *proto);
#define IS_JSOBJECT(self) IoObject_hasCloneFunc_(self, (IoTagCloneFunc *)IoJSObject_rawClone)

// ---- Bridge buffer ----
//
// Values cross between Io and JS as bytes in this buffer. It grows to fit
// what is sent, so the size of a value is limited only by memory. A buffer
// that one large value left big is given back when the next value starts.
//
// Growing moves the buffer, so nothing here keeps a pointer into it across
// a call that can write to it: writers and readers work with offsets.

#define BRIDGE_BUF_INITIAL ((size_t)64 * 1024)
#define BRIDGE_BUF_KEEP    ((size_t)1024 * 1024)

static unsigned char *bridge_buf = NULL;
static size_t bridge_cap = 0;

// Make room for `size` bytes, keeping what is there. 0 if out of memory.
static int bridge_reserve(size_t size) {
	if (bridge_buf && size <= bridge_cap) return 1;

	size_t cap = bridge_cap ? bridge_cap : BRIDGE_BUF_INITIAL;
	while (cap < size) {
		if (cap > SIZE_MAX / 2) { cap = size; break; }
		cap *= 2;
	}
	unsigned char *grown = realloc(bridge_buf, cap);
	if (!grown && cap > size) {
		cap = size;
		grown = realloc(bridge_buf, cap);
	}
	if (!grown) return 0;
	bridge_buf = grown;
	bridge_cap = cap;
	return 1;
}

// A new value is about to be written from the start: what the buffer holds
// is no longer needed, so one grown large can be given back.
static void bridge_begin(void) {
	if (bridge_cap > BRIDGE_BUF_KEEP) {
		unsigned char *smaller = realloc(bridge_buf, BRIDGE_BUF_INITIAL);
		if (smaller) {
			bridge_buf = smaller;
			bridge_cap = BRIDGE_BUF_INITIAL;
		}
	}
}

// Are there `n` bytes at `pos`?
static int bridge_has(size_t pos, size_t n) {
	return bridge_buf && n <= bridge_cap && pos <= bridge_cap - n;
}

static int bridge_put(size_t off, const void *data, size_t len) {
	if (len > SIZE_MAX - off || !bridge_reserve(off + len)) return 0;
	if (len) memcpy(bridge_buf + off, data, len);
	return 1;
}

static int bridge_put_byte(size_t off, unsigned char b) {
	return bridge_put(off, &b, 1);
}

static int bridge_put_u32(size_t off, uint32_t v) {
	return bridge_put(off, &v, 4);
}

static uint32_t bridge_get_u32(size_t pos) {
	uint32_t v = 0;
	if (bridge_has(pos, 4)) memcpy(&v, bridge_buf + pos, 4);
	return v;
}

__attribute__((export_name("io_get_bridge_buf")))
unsigned char *io_get_bridge_buf(void) { return bridge_buf; }

// The buffer's size now. It grows: see io_bridge_reserve.
__attribute__((export_name("io_get_bridge_buf_size")))
size_t io_get_bridge_buf_size(void) { return bridge_cap; }

// Exported: JS is about to write a value of `size` bytes. Returns where to
// write it, or 0 if there isn't the memory.
__attribute__((export_name("io_bridge_reserve")))
unsigned char *io_bridge_reserve(size_t size) {
	bridge_begin();
	return bridge_reserve(size) ? bridge_buf : NULL;
}

// ---- Type tags (must match JS side) ----

#define TYPE_NIL    0
#define TYPE_TRUE   1
#define TYPE_FALSE  2
#define TYPE_NUMBER 3
#define TYPE_STRING 4
#define TYPE_ARRAY  5
#define TYPE_OBJECT 6
#define TYPE_JSREF  7
#define TYPE_IOREF  8
#define TYPE_ERROR      9
#define TYPE_UNDEFINED 10
#define TYPE_TYPEDARRAY 11
#define TYPE_FUTURE     12
#define TYPE_BIGINT     13

// ---- WASM imports from "js" module ----

#define JS_IMPORT(name) __attribute__((import_module("js"), import_name(#name)))

JS_IMPORT(js_call)       extern int js_call(int handle, const char *name, int name_len, int argc);
JS_IMPORT(js_get_prop)   extern int js_get_prop(int handle, const char *name, int name_len);
JS_IMPORT(js_set_prop)   extern int js_set_prop(int handle, const char *name, int name_len);
JS_IMPORT(js_call_func)  extern int js_call_func(int handle, int argc);
JS_IMPORT(js_typeof)     extern int js_typeof(int handle, char *buf, int sz);
JS_IMPORT(js_get_global) extern int js_get_global(void);
JS_IMPORT(js_release)    extern void js_release(int h);
JS_IMPORT(js_new_function) extern int js_new_function(const char *code, int code_len);
JS_IMPORT(js_watch_promise) extern void js_watch_promise(int promise_handle, int future_io_handle);
JS_IMPORT(js_new_promise) extern int js_new_promise(int io_handle);
JS_IMPORT(js_settle_promise) extern void js_settle_promise(int promise_handle, int how, int argc);

// ---- Io handle table (for JS→Io references) ----

// Grows on demand: starts at IO_HANDLES_INITIAL slots and doubles when full.
// A handle is an index, so growing never changes a handle JS already holds.

#define IO_HANDLES_INITIAL 1024
static IoObject **ioHandles = NULL;
static int ioHandles_capacity = 0;
static int ioHandles_next = 1; // 0 = nil/invalid

static int ioHandles_grow(void) {
	int newCapacity = ioHandles_capacity ? ioHandles_capacity * 2 : IO_HANDLES_INITIAL;
	IoObject **grown = realloc(ioHandles, sizeof(IoObject *) * (size_t)newCapacity);

	if (!grown) return 0;
	memset(grown + ioHandles_capacity, 0,
	       sizeof(IoObject *) * (size_t)(newCapacity - ioHandles_capacity));
	ioHandles = grown;
	ioHandles_capacity = newCapacity;
	return 1;
}

static int ioHandles_register(IoObject *obj) {
	// The table is marked as part of the main coroutine, which a cycle of
	// incremental marking may have traversed already: tell the collector
	// that coroutine now refers to obj.
	{
		IoState *state = (IoState *)IoObject_tag(obj)->state;
		IoObject_addingRef_(state->mainCoroutine, obj);
	}
	// Linear scan for free slot (starting from hint)
	for (int i = 0; i < ioHandles_capacity; i++) {
		int idx = (ioHandles_next + i) % ioHandles_capacity;
		if (idx == 0) continue; // reserve 0
		if (ioHandles[idx] == NULL) {
			ioHandles[idx] = obj;
			ioHandles_next = (idx + 1) % ioHandles_capacity;
			return idx;
		}
	}

	// Full (or not yet allocated): the first new slot is free
	{
		int idx = ioHandles_capacity ? ioHandles_capacity : 1;

		if (!ioHandles_grow()) return -1; // out of memory
		ioHandles[idx] = obj;
		ioHandles_next = idx + 1;
		return idx;
	}
}

static IoObject *ioHandles_get(int h) {
	if (h <= 0 || h >= ioHandles_capacity) return NULL;
	return ioHandles[h];
}

static void ioHandles_release(int h) {
	if (h > 0 && h < ioHandles_capacity) {
		ioHandles[h] = NULL;
	}
}

void IoJSBridge_markIoHandles(void) {
	for (int i = 1; i < ioHandles_capacity; i++) {
		IoObject_shouldMarkIfNonNull(ioHandles[i]);
	}
	IoObject_shouldMarkIfNonNull(ioUndefined);
}

// ---- Serialization: Io → bridge_buf ----

// itemType byte mapping for TypedArray wire format (must match JS side)
// 0=uint8, 1=uint16, 2=uint32, 3=int8, 4=int16, 5=int32, 6=float32, 7=float64
static int ctype_to_wire_itemtype(CTYPE ct) {
	switch (ct) {
	case CTYPE_uint8_t:   return 0;
	case CTYPE_uint16_t:  return 1;
	case CTYPE_uint32_t:  return 2;
	case CTYPE_int8_t:    return 3;
	case CTYPE_int16_t:   return 4;
	case CTYPE_int32_t:   return 5;
	case CTYPE_float32_t: return 6;
	case CTYPE_float64_t: return 7;
	default:              return -1;
	}
}

static CTYPE wire_itemtype_to_ctype(int wt) {
	switch (wt) {
	case 0: return CTYPE_uint8_t;
	case 1: return CTYPE_uint16_t;
	case 2: return CTYPE_uint32_t;
	case 3: return CTYPE_int8_t;
	case 4: return CTYPE_int16_t;
	case 5: return CTYPE_int32_t;
	case 6: return CTYPE_float32_t;
	case 7: return CTYPE_float64_t;
	default: return CTYPE_uint8_t;
	}
}

// Bytes per element for each wire itemType
static const int wire_itemtype_sizes[] = {
	1, // 0: uint8
	2, // 1: uint16
	4, // 2: uint32
	1, // 3: int8
	2, // 4: int16
	4, // 5: int32
	4, // 6: float32
	8, // 7: float64
};

#define VISITED_MAX 64

// What bridge_write_r returns when it can't write a value
#define BRIDGE_CYCLE (-1)
#define BRIDGE_DEEP  (-2)
#define BRIDGE_NOMEM (-3)

static const char *bridge_write_error(ptrdiff_t code) {
	switch (code) {
	case BRIDGE_CYCLE: return "cyclic structure cannot be serialized";
	case BRIDGE_DEEP:  return "structure nested more than 64 deep cannot be serialized";
	default:           return "not enough memory to send a value this large";
	}
}

// Handles given out while a value is written. If the write fails JS never
// hears of them, so they are released again.
static int *written_handles = NULL;
static int written_count = 0;
static int written_cap = 0;

static void written_note(int h) {
	if (written_count == written_cap) {
		int cap = written_cap ? written_cap * 2 : 16;
		int *grown = realloc(written_handles, sizeof(int) * (size_t)cap);

		if (!grown) return;   // the handle stays registered: a leak, not a fault
		written_handles = grown;
		written_cap = cap;
	}
	written_handles[written_count++] = h;
}

static void written_release(void) {
	for (int i = 0; i < written_count; i++) ioHandles_release(written_handles[i]);
	written_count = 0;
}

// A Sequence's text as UTF-8. Text with characters outside ASCII is held
// wide (UCS-2 or UCS-4: a literal such as "héllo" is), and is converted;
// *owned is then memory for the caller to free. Returns NULL only if there
// isn't the memory.
const unsigned char *IoJSBridge_seqAsUTF8(IoObject *seq, size_t *len, void **owned) {
	UArray *ua = IoSeq_rawUArray(seq);
	size_t count = ua->size;

	*owned = NULL;
	if (ua->encoding != CENCODING_UCS2 && ua->encoding != CENCODING_UCS4) {
		*len = UArray_sizeInBytes(ua);
		return UArray_bytes(ua);
	}
	if (count > (SIZE_MAX - 1) / 4) return NULL;

	unsigned char *out = malloc(count * 4 + 1);
	unsigned char *d = out;
	const unsigned char *src = UArray_bytes(ua);

	if (!out) return NULL;
	for (size_t i = 0; i < count; i++) {
		uint32_t c;

		if (ua->encoding == CENCODING_UCS2) {
			uint16_t u;
			memcpy(&u, src + i * 2, 2);
			c = u;
		} else {
			memcpy(&c, src + i * 4, 4);
		}
		// Not a character: half a surrogate pair, or past the end of Unicode
		if ((c >= 0xD800 && c <= 0xDFFF) || c > 0x10FFFF) c = 0xFFFD;

		if (c < 0x80) {
			*d++ = (unsigned char)c;
		} else if (c < 0x800) {
			*d++ = (unsigned char)(0xC0 | (c >> 6));
			*d++ = (unsigned char)(0x80 | (c & 0x3F));
		} else if (c < 0x10000) {
			*d++ = (unsigned char)(0xE0 | (c >> 12));
			*d++ = (unsigned char)(0x80 | ((c >> 6) & 0x3F));
			*d++ = (unsigned char)(0x80 | (c & 0x3F));
		} else {
			*d++ = (unsigned char)(0xF0 | (c >> 18));
			*d++ = (unsigned char)(0x80 | ((c >> 12) & 0x3F));
			*d++ = (unsigned char)(0x80 | ((c >> 6) & 0x3F));
			*d++ = (unsigned char)(0x80 | (c & 0x3F));
		}
	}
	*len = (size_t)(d - out);
	*owned = out;
	return out;
}

// [length:u32][bytes] at `off`. Returns the offset after it, or BRIDGE_NOMEM.
// ---- Io Futures as JS Promises ----
//
// An actor Future (Actor.io) that Io hands to JS arrives there as a JS
// Promise, the mirror of a JS Promise arriving in Io as a JSFuture. So does
// the FutureProxy that futureSend returns, for as long as it has no result:
// once it has one it has become that value, and crosses as the value.
//
// The first time a Future crosses, JS makes the Promise (js_new_promise) and
// the Future keeps it in its hostPromise slot, so it is the same Promise
// each time. When the Future settles, Io code (Future hostSettle, in
// io_browser.c) settles the Promise through Scheduler hostSettlePromise,
// below. JS is given a handle to the Io object that crossed, so that the
// Promise, handed back to Io before it settles, arrives as that object.
// Both sides let go of the other's handle when the Promise settles.
//
// Nothing here sends the Future or its proxy a message: any message to a
// proxy with no result waits for one.

void io_browser_run_later(IoObject *target, IoMessage *msg);   // io_browser.c

static IoSymbol *bridge_symbol(IoState *state, const char *s) {
	return IoState_symbolWithCString_(state, s);
}

// The actor Future that `obj` is, or is the proxy for. NULL if neither.
static IoObject *actor_future_of(IoState *state, IoObject *obj) {
	IoObject *proto = IoObject_rawGetSlot_(state->lobby, bridge_symbol(state, "Future"));

	if (!proto || obj == proto) return NULL;
	if (IoObject_rawHasProto_(obj, proto)) return obj;

	// A FutureProxy has no protos, and holds its Future in this slot
	// until it becomes the result
	IoObject *held = IoObject_rawGetSlot_(obj, bridge_symbol(state, "_future"));

	if (held && held != proto && IoObject_rawHasProto_(held, proto)) return held;
	return NULL;
}

// The JS handle of the Promise that stands for `future`, made now if it
// has none. `crossing` is the object being sent: the Future or its proxy.
// Returns 0 if a Promise could not be made, < 0 if out of memory.
static int actor_future_promise(IoState *state, IoObject *crossing, IoObject *future) {
	IoSymbol *slot = bridge_symbol(state, "hostPromise");
	IoObject *held = IoObject_rawGetSlot_(future, slot);

	if (held && IS_JSOBJECT(held) && HANDLE(held)) return HANDLE(held);

	int ioH = ioHandles_register(crossing);
	if (ioH < 0) return -1;

	int jsH = js_new_promise(ioH);
	if (jsH <= 0) {
		ioHandles_release(ioH);
		return 0;
	}
	IoObject_setSlot_to_(future, slot, IoJSObject_newWithHandle_(state, jsH));

	// One that has settled already tells JS so as soon as Io next runs.
	// Not now: this is in the middle of writing the buffer.
	IoObject *st = IoObject_rawGetSlot_(future, bridge_symbol(state, "state"));
	if (st && ISSEQ(st) && strcmp(CSTRING(st), "pending") != 0) {
		io_browser_run_later(future, IoMessage_newWithName_(state, bridge_symbol(state, "hostSettle")));
	}
	return jsH;
}

static ptrdiff_t bridge_put_text(size_t off, IoObject *seq) {
	size_t len;
	void *owned;
	const unsigned char *bytes = IoJSBridge_seqAsUTF8(seq, &len, &owned);
	int ok = bytes && len <= UINT32_MAX &&
		bridge_put_u32(off, (uint32_t)len) && bridge_put(off + 4, bytes, len);

	free(owned);
	return ok ? (ptrdiff_t)(off + 4 + len) : BRIDGE_NOMEM;
}

// Write obj at `off`. Returns the offset after it, or one of the negative
// codes above.
static ptrdiff_t bridge_write_r(IoState *state, IoObject *obj, size_t off,
                                IoObject **visited, int *visitedCount) {
	if (obj == state->ioNil) {
		return bridge_put_byte(off, TYPE_NIL) ? (ptrdiff_t)off + 1 : BRIDGE_NOMEM;
	}

	if (ioUndefined && obj == ioUndefined) {
		return bridge_put_byte(off, TYPE_UNDEFINED) ? (ptrdiff_t)off + 1 : BRIDGE_NOMEM;
	}

	if (obj == state->ioTrue) {
		return bridge_put_byte(off, TYPE_TRUE) ? (ptrdiff_t)off + 1 : BRIDGE_NOMEM;
	}

	if (obj == state->ioFalse) {
		return bridge_put_byte(off, TYPE_FALSE) ? (ptrdiff_t)off + 1 : BRIDGE_NOMEM;
	}

	if (ISNUMBER(obj)) {
		double val = IoObject_dataDouble(obj);

		if (!bridge_put_byte(off, TYPE_NUMBER) || !bridge_put(off + 1, &val, 8)) return BRIDGE_NOMEM;
		return (ptrdiff_t)off + 9;
	}

	if (ISSEQ(obj)) {
		UArray *uarray = IoSeq_rawUArray(obj);
		int wt = uarray->encoding == CENCODING_NUMBER ? ctype_to_wire_itemtype(uarray->itemType) : -1;

		// Numeric sequence (Vector) → TypedArray
		if (wt >= 0) {
			size_t count = uarray->size;
			size_t byteLen = UArray_sizeInBytes(uarray);
			unsigned char header[2] = { TYPE_TYPEDARRAY, (unsigned char)wt };

			if (count > UINT32_MAX) return BRIDGE_NOMEM;
			if (!bridge_put(off, header, 2) || !bridge_put_u32(off + 2, (uint32_t)count) ||
			    !bridge_put(off + 6, UArray_bytes(uarray), byteLen)) {
				return BRIDGE_NOMEM;
			}
			return (ptrdiff_t)(off + 6 + byteLen);
		}

		if (!bridge_put_byte(off, TYPE_STRING)) return BRIDGE_NOMEM;
		return bridge_put_text(off + 1, obj);
	}

	if (ISLIST(obj) || ISMAP(obj)) {
		ptrdiff_t at;

		// Containers are copied, so one that holds itself has no end
		for (int i = 0; i < *visitedCount; i++) {
			if (visited[i] == obj) return BRIDGE_CYCLE;
		}
		if (*visitedCount >= VISITED_MAX) return BRIDGE_DEEP;
		visited[(*visitedCount)++] = obj;

		if (ISLIST(obj)) {
			List *list = IoList_rawList((IoList *)obj);
			size_t count = List_size(list);

			if (!bridge_put_byte(off, TYPE_ARRAY) || !bridge_put_u32(off + 1, (uint32_t)count)) return BRIDGE_NOMEM;
			at = (ptrdiff_t)off + 5;
			for (size_t i = 0; i < count; i++) {
				at = bridge_write_r(state, (IoObject *)List_at_(list, i), (size_t)at, visited, visitedCount);
				if (at < 0) return at;
			}
		} else {
			PHash *hash = IoMap_rawHash((IoMap *)obj);

			if (!bridge_put_byte(off, TYPE_OBJECT) || !bridge_put_u32(off + 1, (uint32_t)PHash_count(hash))) return BRIDGE_NOMEM;
			at = (ptrdiff_t)off + 5;
			PHASH_FOREACH(hash, k, v,
				at = bridge_put_text((size_t)at, (IoObject *)k);
				if (at < 0) return at;
				at = bridge_write_r(state, (IoObject *)v, (size_t)at, visited, visitedCount);
				if (at < 0) return at;
			);
		}
		(*visitedCount)--;
		return at;
	}

	if (IoBigInt_isBigInt(obj)) {
		// Wire format: [13][len:u32 LE][decimal_string]
		int radixSize = 0;
		if (mp_radix_size(IoBigInt_mp(obj), 10, &radixSize) != MP_OKAY || radixSize < 0) return BRIDGE_NOMEM;
		char *tmp = malloc((size_t)radixSize + 1);
		size_t written = 0;
		int ok;

		if (!tmp) return BRIDGE_NOMEM;
		if (mp_to_radix(IoBigInt_mp(obj), tmp, (size_t)radixSize + 1, &written, 10) != MP_OKAY) {
			free(tmp);
			return BRIDGE_NOMEM;
		}
		// mp_to_radix includes null terminator in written, exclude it
		if (written > 0 && tmp[written - 1] == '\0') written--;
		ok = bridge_put_byte(off, TYPE_BIGINT) && bridge_put_u32(off + 1, (uint32_t)written) &&
			bridge_put(off + 5, tmp, written);
		free(tmp);
		return ok ? (ptrdiff_t)(off + 5 + written) : BRIDGE_NOMEM;
	}

	if (IS_JSOBJECT(obj)) {
		if (!bridge_put_byte(off, TYPE_JSREF) || !bridge_put_u32(off + 1, (uint32_t)HANDLE(obj))) return BRIDGE_NOMEM;
		return (ptrdiff_t)off + 5;
	}

	// A JS Promise that Io was given (a JSFuture) goes back as that Promise
	if (IoFuture_isFuture(obj) && IoFuture_promiseHandle(obj) > 0) {
		if (!bridge_put_byte(off, TYPE_JSREF) ||
			!bridge_put_u32(off + 1, (uint32_t)IoFuture_promiseHandle(obj))) return BRIDGE_NOMEM;
		return (ptrdiff_t)off + 5;
	}

	// An actor Future, or the proxy for one with no result yet, goes as a
	// JS Promise (see "Io Futures as JS Promises")
	{
		IoObject *future = actor_future_of(state, obj);

		if (future) {
			int jsH = actor_future_promise(state, obj, future);

			if (jsH < 0) return BRIDGE_NOMEM;
			if (jsH > 0) {
				if (!bridge_put_byte(off, TYPE_JSREF) || !bridge_put_u32(off + 1, (uint32_t)jsH)) return BRIDGE_NOMEM;
				return (ptrdiff_t)off + 5;
			}
		}
	}

	// Other Io objects: register as ioHandle reference
	{
		int h = ioHandles_register(obj);

		if (h < 0) return BRIDGE_NOMEM;
		written_note(h);
		if (!bridge_put_byte(off, TYPE_IOREF) || !bridge_put_u32(off + 1, (uint32_t)h)) return BRIDGE_NOMEM;
		return (ptrdiff_t)off + 5;
	}
}

// Write `count` values one after another from the start of the buffer.
// Returns NULL, or what went wrong (and then nothing has been sent: the
// handles the values were given are released).
static const char *bridge_write_values(IoState *state, IoObject **values, int count) {
	IoObject *visited[VISITED_MAX];
	ptrdiff_t at = 0;

	bridge_begin();
	written_count = 0;
	for (int i = 0; i < count && at >= 0; i++) {
		int visitedCount = 0;
		at = bridge_write_r(state, values[i], (size_t)at, visited, &visitedCount);
	}
	if (at < 0) {
		written_release();
		return bridge_write_error(at);
	}
	written_count = 0;
	return NULL;
}

// Write an error for JS to throw: [TYPE_ERROR][length:u32][message][handle:i32]
static void bridge_write_error_message(const unsigned char *msg, size_t len, int handle) {
	static const char tooLarge[] = "Io error (its message is too large to send)";

	bridge_begin();
	if (len > UINT32_MAX - 9 || !bridge_reserve(len + 9)) {
		msg = (const unsigned char *)tooLarge;
		len = sizeof(tooLarge) - 1;
		if (!bridge_reserve(len + 9)) return;
	}
	bridge_put_byte(0, TYPE_ERROR);
	bridge_put_u32(1, (uint32_t)len);
	bridge_put(5, msg, len);
	bridge_put_u32(5 + len, (uint32_t)handle);
}

static void bridge_write_error_cstring(const char *msg) {
	bridge_write_error_message((const unsigned char *)msg, strlen(msg), 0);
}

// ---- Deserialization: bridge_buf → Io ----

// The character at s[*i] in UTF-8, moving *i past it. A byte that is not
// the start of a well-formed character reads as U+FFFD.
static uint32_t utf8_next(const unsigned char *s, size_t len, size_t *i) {
	unsigned char b = s[(*i)++];
	uint32_t c;
	int more;

	if (b < 0x80) return b;
	if (b >= 0xC2 && b <= 0xDF) { c = b & 0x1F; more = 1; }
	else if (b >= 0xE0 && b <= 0xEF) { c = b & 0x0F; more = 2; }
	else if (b >= 0xF0 && b <= 0xF4) { c = b & 0x07; more = 3; }
	else return 0xFFFD;

	if ((size_t)more > len - *i) return 0xFFFD;
	for (int k = 0; k < more; k++) {
		if ((s[*i + k] & 0xC0) != 0x80) return 0xFFFD;
	}
	for (int k = 0; k < more; k++) c = (c << 6) | (s[(*i)++] & 0x3F);
	// Longer than it needed to be, half a surrogate pair, or past the end
	if ((more == 2 && c < 0x800) || (more == 3 && c < 0x10000) ||
	    (c >= 0xD800 && c <= 0xDFFF) || c > 0x10FFFF) {
		return 0xFFFD;
	}
	return c;
}

// A string from JS, which sends UTF-8, as a Sequence. It is held as Io
// holds a literal of the same text, so that the two are equal and size
// counts characters: ASCII as bytes, text whose characters take at most two
// bytes in UTF-8 as UCS-2, anything else as UCS-4. (The VM's own converters
// stop at a zero character, which a JS string may contain.)
static IoObject *bridge_new_string(IoState *state, const unsigned char *s, size_t len) {
	size_t i = 0;
	size_t count = 0;
	uint32_t widest = 0;
	UArray *ua;

	// Most text is all ASCII: look for a byte that isn't, eight at a time
	while (len - i >= 8) {
		uint64_t word;
		memcpy(&word, s + i, 8);
		if (word & UINT64_C(0x8080808080808080)) break;
		i += 8;
	}
	while (i < len && s[i] < 0x80) i++;
	if (i == len) {
		ua = UArray_newWithData_type_encoding_size_copy_((void *)s, CTYPE_uint8_t, CENCODING_ASCII, len, 1);
		return (IoObject *)IoSeq_newWithUArray_copy_(state, ua, 0);
	}

	for (i = 0; i < len; count++) {
		uint32_t c = utf8_next(s, len, &i);
		if (c > widest) widest = c;
	}

	ua = UArray_new();
	UArray_setEncoding_(ua, widest < 0x800 ? CENCODING_UCS2 : CENCODING_UCS4);
	UArray_setSize_(ua, count);
	if (widest < 0x800) {
		uint16_t *d = (uint16_t *)ua->data;
		for (i = 0; i < len;) *d++ = (uint16_t)utf8_next(s, len, &i);
	} else {
		uint32_t *d = (uint32_t *)ua->data;
		for (i = 0; i < len;) *d++ = utf8_next(s, len, &i);
	}
	return (IoObject *)IoSeq_newWithUArray_copy_(state, ua, 0);
}

// Read the value at *pos and move *pos past it. A value cut short by the
// end of the buffer reads as nil.
static IoObject *bridge_read(IoState *state, size_t *pos) {
	if (!bridge_has(*pos, 1)) return state->ioNil;

	unsigned char type = bridge_buf[(*pos)++];

	switch (type) {
	case TYPE_NIL:
		return state->ioNil;

	case TYPE_TRUE:
		return state->ioTrue;

	case TYPE_FALSE:
		return state->ioFalse;

	case TYPE_NUMBER: {
		double val;

		if (!bridge_has(*pos, 8)) return state->ioNil;
		memcpy(&val, bridge_buf + *pos, 8);
		*pos += 8;
		return (IoObject *)IoNumber_newWithDouble_(state, val);
	}

	case TYPE_STRING: {
		if (!bridge_has(*pos, 4)) return state->ioNil;
		size_t slen = bridge_get_u32(*pos);
		*pos += 4;
		if (!bridge_has(*pos, slen)) return state->ioNil;
		// Copied before anything else can run and reuse the buffer
		IoObject *text = bridge_new_string(state, bridge_buf + *pos, slen);
		*pos += slen;
		return text;
	}

	case TYPE_ARRAY: {
		if (!bridge_has(*pos, 4)) return state->ioNil;
		uint32_t count = bridge_get_u32(*pos);
		*pos += 4;
		IoList *list = IoList_new(state);
		for (uint32_t i = 0; i < count && bridge_has(*pos, 1); i++) {
			IoList_rawAppend_(list, bridge_read(state, pos));
		}
		return (IoObject *)list;
	}

	case TYPE_OBJECT: {
		if (!bridge_has(*pos, 4)) return state->ioNil;
		uint32_t count = bridge_get_u32(*pos);
		*pos += 4;
		IoMap *map = IoMap_new(state);
		for (uint32_t i = 0; i < count; i++) {
			if (!bridge_has(*pos, 4)) break;
			size_t klen = bridge_get_u32(*pos);
			*pos += 4;
			if (!bridge_has(*pos, klen)) break;
			IoSymbol *key = IoState_symbolWithCString_length_(state, (const char *)(bridge_buf + *pos), klen);
			*pos += klen;
			IoMap_rawAtPut(map, key, bridge_read(state, pos));
		}
		return (IoObject *)map;
	}

	case TYPE_JSREF: {
		if (!bridge_has(*pos, 4)) return state->ioNil;
		int h = (int)bridge_get_u32(*pos);
		*pos += 4;
		return IoJSObject_newWithHandle_(state, h);
	}

	case TYPE_IOREF: {
		if (!bridge_has(*pos, 4)) return state->ioNil;
		int h = (int)bridge_get_u32(*pos);
		*pos += 4;
		IoObject *obj = ioHandles_get(h);
		return obj ? obj : state->ioNil;
	}

	case TYPE_UNDEFINED:
		return ioUndefined ? ioUndefined : state->ioNil;

	case TYPE_TYPEDARRAY: {
		if (!bridge_has(*pos, 5)) return state->ioNil;
		int wt = (int)bridge_buf[*pos];
		size_t count = bridge_get_u32(*pos + 1);
		*pos += 5;
		CTYPE ct = wire_itemtype_to_ctype(wt);
		size_t itemSize = (wt >= 0 && wt < 8) ? (size_t)wire_itemtype_sizes[wt] : 1;
		if (count > SIZE_MAX / itemSize || !bridge_has(*pos, count * itemSize)) return state->ioNil;
		UArray *ua = UArray_newWithData_type_encoding_size_copy_(
			bridge_buf + *pos, ct, CENCODING_NUMBER, count, 1);
		*pos += count * itemSize;
		return (IoObject *)IoSeq_newWithUArray_copy_(state, ua, 0);
	}

	case TYPE_FUTURE: {
		if (!bridge_has(*pos, 4)) return state->ioNil;
		int promiseH = (int)bridge_get_u32(*pos);
		*pos += 4;
		IoObject *future = IoFuture_newWithPromiseHandle(state, promiseH);
		// Register as ioHandle so JS can call io_resolve with it
		int futureIoH = ioHandles_register(future);
		if (futureIoH > 0) {
			js_watch_promise(promiseH, futureIoH);
		} else {
			// Nothing would ever settle it, so fail now rather than hang
			IoFuture_reject(future, IoState_symbolWithCString_(state,
				"out of memory growing the table of Io objects referenced from JS"));
		}
		return future;
	}

	case TYPE_BIGINT: {
		if (!bridge_has(*pos, 4)) return state->ioNil;
		size_t slen = bridge_get_u32(*pos);
		*pos += 4;
		if (!bridge_has(*pos, slen)) return state->ioNil;
		// Null-terminate for mp_read_radix
		char *tmp = malloc(slen + 1);
		if (!tmp) return state->ioNil;
		memcpy(tmp, bridge_buf + *pos, slen);
		tmp[slen] = '\0';
		*pos += slen;
		IoObject *bigint = IoBigInt_newFromCString(state, tmp);
		free(tmp);
		return bigint;
	}

	case TYPE_ERROR: {
		// Not raised here: callers look for TYPE_ERROR before they read
		if (!bridge_has(*pos, 4)) return state->ioNil;
		size_t slen = bridge_get_u32(*pos);
		*pos += 4;
		if (!bridge_has(*pos, slen)) return state->ioNil;
		*pos += slen;
		if (bridge_has(*pos, 4)) *pos += 4;   // the error handle
		return state->ioNil;
	}

	default:
		return state->ioNil;
	}
}

// After a call into JS: if it left an error in the buffer, raise it in Io
// and return 1.
static int bridge_raise_js_error(IoState *state, IoMessage *m) {
	if (!bridge_has(0, 5) || bridge_buf[0] != TYPE_ERROR) return 0;

	size_t len = bridge_get_u32(1);
	if (!bridge_has(5, len)) len = bridge_cap - 5;
	char *text = malloc(len + 1);

	if (!text) {
		IoState_error_(state, m, "JS error");
		return 1;
	}
	memcpy(text, bridge_buf + 5, len);
	text[len] = '\0';
	IoState_error_(state, m, "JS error: %s", text);
	free(text);
	return 1;
}

// ---- JSObject tag ----

static IoObject *IoJSObject_rawClone(IoObject *proto) {
	IoObject *self = IoObject_rawClonePrimitive(proto);
	IoObject_tag_(self, IoObject_tag(proto));
	SET_HANDLE(self, 0);
	return self;
}

static void IoJSObject_free(IoObject *self) {
	int h = HANDLE(self);
	if (h) js_release(h);
}

// For a JSObject that wraps a handle something else owns (a Future's
// Promise): stop it releasing the handle when it is collected.
void IoJSObject_disownHandle(IoObject *self) {
	IoObject_setDataPointer_(self, NULL);
}

void IoJSBridge_releaseJsHandle(int handle) {
	if (handle) js_release(handle);
}

static IoTag *IoJSObject_newTag(void *state) {
	IoTag *tag = IoTag_newWithName_(protoId);
	IoTag_state_(tag, state);
	IoTag_cloneFunc_(tag, (IoTagCloneFunc *)IoJSObject_rawClone);
	IoTag_freeFunc_(tag, (IoTagFreeFunc *)IoJSObject_free);
	return tag;
}

// ---- JSObject instance factory ----

IoObject *IoJSObject_newWithHandle_(void *state, int handle) {
	if (handle == 0) return ((IoState *)state)->ioNil;
	IoObject *proto = IoState_protoWithId_((IoState *)state, protoId);
	IoObject *self = IOCLONE(proto);
	SET_HANDLE(self, handle);
	return self;
}

// ---- JSObject methods ----

// The most arguments a call into JS can carry
#define JS_ARGS_MAX 32

// Evaluate a message's arguments and write them to the bridge buffer.
// Returns how many, or -1 having raised an Io error.
static int bridge_write_args(IoObject *self, IoObject *locals, IoMessage *m) {
	int argc = IoMessage_argCount(m);
	IoObject *args[JS_ARGS_MAX];

	if (argc > JS_ARGS_MAX) {
		IoState_error_(IOSTATE, m, "JS bridge: %d arguments, and a call into JS takes at most %d",
			argc, JS_ARGS_MAX);
		return -1;
	}

	// All of them first: evaluating one can use the buffer itself
	for (int i = 0; i < argc; i++) {
		args[i] = IoMessage_locals_valueArgAt_(m, locals, i);
		if (IOSTATE->errorRaised) return -1;
	}

	const char *problem = bridge_write_values(IOSTATE, args, argc);
	if (problem) {
		IoState_error_(IOSTATE, m, "bridge error: %s", problem);
		return -1;
	}
	return argc;
}

// What a call into JS left in the buffer: its value, or an Io error raised
static IoObject *bridge_read_result(IoObject *self, IoMessage *m) {
	size_t pos = 0;

	if (bridge_raise_js_error(IOSTATE, m)) return IONIL(self);
	return bridge_read(IOSTATE, &pos);
}

// Scheduler hostSettlePromise(aJSPromise, rejected, values...)
// Tells JS that the Io Future a Promise stands for has settled. Resolved:
// one value, the result. Rejected: the exception's message, its backtrace
// and the exception.
IoObject *IoJSBridge_settlePromise(IoObject *self, IoObject *locals, IoMessage *m) {
	IoState *state = IOSTATE;
	int argc = IoMessage_argCount(m) - 2;
	IoObject *args[3];

	if (argc < 0 || argc > 3) {
		IoState_error_(state, m, "hostSettlePromise takes a Promise, whether it is rejected, and up to 3 values");
		return IONIL(self);
	}

	IoObject *promise = IoMessage_locals_valueArgAt_(m, locals, 0);
	if (state->errorRaised) return IONIL(self);
	IoObject *rejected = IoMessage_locals_valueArgAt_(m, locals, 1);
	if (state->errorRaised) return IONIL(self);
	for (int i = 0; i < argc; i++) {
		args[i] = IoMessage_locals_valueArgAt_(m, locals, i + 2);
		if (state->errorRaised) return IONIL(self);
	}
	if (!IS_JSOBJECT(promise) || !HANDLE(promise)) return IONIL(self);

	// how: 0 resolved, 1 rejected by an Io exception, 2 the result can't cross
	int how = ISTRUE(rejected) ? 1 : 0;
	const char *problem = bridge_write_values(state, args, argc);

	if (problem) {
		char text[160];
		IoObject *reason;

		snprintf(text, sizeof(text), "bridge error: the result can't be sent to JS: %s", problem);
		reason = IoState_symbolWithCString_(state, text);
		how = 2;
		argc = bridge_write_values(state, &reason, 1) ? 0 : 1;
	}
	js_settle_promise(HANDLE(promise), how, argc);
	return self;
}

// forward: dispatched for any unrecognized message on JSObject
IO_METHOD(IoObject, JSObject_forward) {
	IoSymbol *name = IoMessage_name(m);
	size_t nameLen;
	void *owned;
	int argc = bridge_write_args(self, locals, m);

	if (argc < 0) return IONIL(self);

	const unsigned char *cname = IoJSBridge_seqAsUTF8(name, &nameLen, &owned);
	if (!cname) {
		IoState_error_(IOSTATE, m, "JS bridge: out of memory");
		return IONIL(self);
	}
	int status = js_call(HANDLE(self), (const char *)cname, (int)nameLen, argc);
	free(owned);

	if (status < 0 && !(bridge_has(0, 1) && bridge_buf[0] == TYPE_ERROR)) {
		IoState_error_(IOSTATE, m, "JS bridge: call failed");
		return IONIL(self);
	}
	return bridge_read_result(self, m);
}

// get(name) — pure property get, never auto-calls functions
IO_METHOD(IoObject, JSObject_get) {
	IoSymbol *name = IoMessage_locals_symbolArgAt_(m, locals, 0);
	if (IOSTATE->errorRaised) return IONIL(self);
	size_t nameLen;
	void *owned;
	const unsigned char *cname = IoJSBridge_seqAsUTF8(name, &nameLen, &owned);

	if (!cname) {
		IoState_error_(IOSTATE, m, "JS bridge: out of memory");
		return IONIL(self);
	}
	js_get_prop(HANDLE(self), (const char *)cname, (int)nameLen);
	free(owned);
	return bridge_read_result(self, m);
}

// set(name, value) — property set, returns self
IO_METHOD(IoObject, JSObject_set) {
	IoSymbol *name = IoMessage_locals_symbolArgAt_(m, locals, 0);
	if (IOSTATE->errorRaised) return IONIL(self);
	IoObject *val = IoMessage_locals_valueArgAt_(m, locals, 1);
	if (IOSTATE->errorRaised) return IONIL(self);

	const char *problem = bridge_write_values(IOSTATE, &val, 1);
	if (problem) {
		IoState_error_(IOSTATE, m, "bridge error: %s", problem);
		return IONIL(self);
	}

	size_t nameLen;
	void *owned;
	const unsigned char *cname = IoJSBridge_seqAsUTF8(name, &nameLen, &owned);
	if (!cname) {
		IoState_error_(IOSTATE, m, "JS bridge: out of memory");
		return IONIL(self);
	}
	int status = js_set_prop(HANDLE(self), (const char *)cname, (int)nameLen);
	free(owned);
	// A setter that throws, or a frozen object in strict mode
	if (status < 0 && bridge_raise_js_error(IOSTATE, m)) return IONIL(self);
	return self;
}

// at(index) — array index access: obj[index]
IO_METHOD(IoObject, JSObject_at) {
	IoObject *idx = IoMessage_locals_numberArgAt_(m, locals, 0);
	if (IOSTATE->errorRaised) return IONIL(self);
	int index = (int)IoObject_dataDouble(idx);

	// A property get, with the index as the property's name
	char numBuf[32];
	int numLen = snprintf(numBuf, sizeof(numBuf), "%d", index);

	js_get_prop(HANDLE(self), numBuf, numLen);
	return bridge_read_result(self, m);
}

// call(args...) — invoke self as function: obj(args...)
IO_METHOD(IoObject, JSObject_call) {
	int argc = bridge_write_args(self, locals, m);

	if (argc < 0) return IONIL(self);
	js_call_func(HANDLE(self), argc);
	return bridge_read_result(self, m);
}

// typeof — JS typeof string
IO_METHOD(IoObject, JSObject_typeof) {
	(void)locals; (void)m;
	char typeBuf[64];
	int len = js_typeof(HANDLE(self), typeBuf, sizeof(typeBuf));
	if (len < 0) len = 0;
	typeBuf[len] = '\0';
	return IoState_symbolWithCString_(IOSTATE, typeBuf);
}

// type — standard Io convention, returns "JSObject"
IO_METHOD(IoObject, JSObject_type) {
	(void)locals; (void)m;
	return IoState_symbolWithCString_(IOSTATE, "JSObject");
}

// ---- jsfunction(codeString) — create a JS function from a code string ----

IO_METHOD(IoObject, jsfunction) {
	IoSymbol *code = IoMessage_locals_seqArgAt_(m, locals, 0);
	if (IOSTATE->errorRaised) return IONIL(self);
	size_t codeLen;
	void *owned;
	const unsigned char *ccode = IoJSBridge_seqAsUTF8(code, &codeLen, &owned);

	if (!ccode) {
		IoState_error_(IOSTATE, m, "jsfunction: out of memory");
		return IONIL(self);
	}
	int handle = js_new_function((const char *)ccode, (int)codeLen);
	free(owned);
	if (handle <= 0) {
		// The JS error, if there is one, is in the bridge buffer
		if (!bridge_raise_js_error(IOSTATE, m)) {
			IoState_error_(IOSTATE, m, "jsfunction: failed to create function");
		}
		return IONIL(self);
	}

	return IoJSObject_newWithHandle_(IOSTATE, handle);
}

// ---- JSObject proto ----

// Set GC marking hook (defined in IoCoroutine.c)
extern void (*IoJSBridge_markIoHandlesFunc)(void);

// ---- JsTypes undefined type method ----

IO_METHOD(IoObject, JsUndefined_type) {
	(void)locals; (void)m;
	return IoState_symbolWithCString_(IOSTATE, "undefined");
}

IO_METHOD(IoObject, JsUndefined_asString) {
	(void)locals; (void)m;
	return IoState_symbolWithCString_(IOSTATE, "undefined");
}

IoObject *IoJSObject_proto(void *state) {
	// Wire up GC marking for ioHandles
	IoJSBridge_markIoHandlesFunc = IoJSBridge_markIoHandles;

	IoMethodTable methodTable[] = {
		{"forward", IoObject_JSObject_forward},
		{"get",     IoObject_JSObject_get},
		{"set",     IoObject_JSObject_set},
		{"at",      IoObject_JSObject_at},
		{"call",    IoObject_JSObject_call},
		{"typeof",  IoObject_JSObject_typeof},
		{"type",    IoObject_JSObject_type},
		{NULL, NULL},
	};

	bridge_reserve(BRIDGE_BUF_INITIAL);

	IoObject *self = IoObject_new(state);
	IoObject_tag_(self, IoJSObject_newTag(state));
	SET_HANDLE(self, 0);
	IoState_registerProtoWithId_((IoState *)state, self, protoId);
	IoObject_addMethodTable_(self, methodTable);

	// Create JsTypes undefined singleton
	IoObject *jsTypes = IoObject_new(state);
	ioUndefined = IoObject_new(state);
	IoMethodTable undefMethods[] = {
		{"type",     IoObject_JsUndefined_type},
		{"asString", IoObject_JsUndefined_asString},
		{NULL, NULL},
	};
	IoObject_addMethodTable_(ioUndefined, undefMethods);
	IoObject_setSlot_to_(jsTypes,
		IoState_symbolWithCString_((IoState *)state, "undefined"), ioUndefined);
	IoObject_setSlot_to_(((IoState *)state)->core,
		IoState_symbolWithCString_((IoState *)state, "JsTypes"), jsTypes);

	return self;
}

// ---- WASM exports for JS→Io direction ----

// Reference to the global IoState (defined in io_browser.c)
extern IoState *io_bridge_state;
extern int io_browser_send(IoObject *target, IoMessage *msg, IoObject **result, IoObject **exception);

static int io_send_inner(IoState *state, int io_handle, const char *name_ptr, int name_len, int argc);

static int io_send_pooled(int io_handle, const char *name_ptr, int name_len, int argc) {
	IoState *state = io_bridge_state;
	if (!state) return -1;

	// Called from the JS event loop, allocations land on the main coroutine's
	// retain stack, which nothing else ever pops. (Inside an Io call they go
	// on the running coroutine's stack and its frames release them.)
	int topLevel = (state->currentFrame == NULL);
	if (topLevel) IoState_pushRetainPool(state);
	int status = io_send_inner(state, io_handle, name_ptr, name_len, argc);
	if (topLevel) IoState_popRetainPool(state);
	return status;
}

// Exported: send a message to the Io object behind a handle. The arguments
// are in the bridge buffer, and the name is at name_ptr (JS puts it in the
// buffer after them). Returns 0 with the result in the buffer, 1 with an
// error in the buffer for JS to throw, or -1 if there is no such object.
__attribute__((export_name("io_send")))
int io_send(int io_handle, const char *name_ptr, int name_len, int argc) {
	return io_send_pooled(io_handle, name_ptr, name_len, argc);
}

static int io_send_inner(IoState *state, int io_handle, const char *name_ptr, int name_len, int argc) {

	IoObject *target = ioHandles_get(io_handle);
	if (!target) return -1;

	if (state->shouldExit) {
		// After System exit the eval loop runs nothing: say so, rather
		// than hand JS a nil that looks like a result.
		bridge_write_error_cstring("the Io VM has exited");
		return 1;
	}

	// The name first: it is in the buffer, which reading the arguments can
	// in principle disturb
	IoSymbol *msgName = IoState_symbolWithCString_length_(state, name_ptr, name_len < 0 ? 0 : (size_t)name_len);

	// Build message with cached (pre-evaluated) args
	IoMessage *msg = IoMessage_newWithName_(state, msgName);

	// Deserialize args from bridge_buf
	size_t pos = 0;
	for (int i = 0; i < argc; i++) {
		IoMessage_addCachedArg_(msg, bridge_read(state, &pos));
	}

	// Perform the message send. From inside Io (JS called back during an Io
	// call) it runs nested, on the caller's coroutine. From the JS event loop
	// it runs as its own coroutine under the scheduler. Either way JS is
	// waiting for the result, so the code may not wait (io_browser_send).
	IoObject *result = state->ioNil;
	IoObject *exception = NULL;
	state->errorRaised = 0;
	if (state->currentFrame) {
		result = IoMessage_locals_performOn_(msg, target, target);
		if (state->errorRaised) {
			exception = IoCoroutine_rawException(state->currentCoroutine);
			if (!exception) exception = state->ioNil;
		}
	} else {
		io_browser_send(target, msg, &result, &exception);
	}

	if (exception) {
		// Its message, and a handle so that JS can ask it for more
		IoObject *errMsgObj = NULL;
		int errHandle = 0;

		if (exception != state->ioNil) {
			errMsgObj = IoObject_rawGetSlot_(exception, IoState_symbolWithCString_(state, "error"));
			errHandle = ioHandles_register(exception);
			if (errHandle < 0) errHandle = 0;
		}
		if (errMsgObj && ISSEQ(errMsgObj)) {
			size_t len;
			void *owned;
			const unsigned char *text = IoJSBridge_seqAsUTF8(errMsgObj, &len, &owned);

			if (text) bridge_write_error_message(text, len, errHandle);
			else bridge_write_error_message((const unsigned char *)"Io error", 8, errHandle);
			free(owned);
		} else {
			bridge_write_error_message((const unsigned char *)"Io error", 8, errHandle);
		}
		state->errorRaised = 0;
		return 1;
	}

	// Serialize result to bridge_buf
	const char *problem = bridge_write_values(state, &result, 1);
	if (problem) {
		// Tell JS, rather than hand it a nil that looks like a result
		char text[160];
		snprintf(text, sizeof(text), "bridge error: the result can't be sent to JS: %s", problem);
		bridge_write_error_cstring(text);
		return 1;
	}
	return 0;
}

__attribute__((export_name("io_release")))
void io_release(int io_handle) {
	ioHandles_release(io_handle);
}

__attribute__((export_name("io_get_lobby_handle")))
int io_get_lobby_handle(void) {
	IoState *state = io_bridge_state;
	if (!state) return 0;
	IoObject *lobby = state->lobby;
	return ioHandles_register(lobby);
}

// ---- io_resolve / io_reject: JS calls these when a Promise settles ----

__attribute__((export_name("io_resolve_future")))
int io_resolve_future(int future_io_handle) {
	IoState *state = io_bridge_state;
	if (!state) return -1;

	IoObject *future = ioHandles_get(future_io_handle);
	if (!future) return -1;

	// Deserialize the resolved value from bridge_buf
	size_t pos = 0;
	int topLevel = (state->currentFrame == NULL);
	if (topLevel) IoState_pushRetainPool(state);   // see io_send
	IoObject *value = bridge_read(state, &pos);

	IoFuture_resolve(future, value);
	// A Promise settles once, so JS has no further use for this handle.
	// Without this every Promise would hold a slot in the table forever.
	ioHandles_release(future_io_handle);
	if (topLevel) IoState_popRetainPool(state);
	return 0;
}

__attribute__((export_name("io_reject_future")))
int io_reject_future(int future_io_handle) {
	IoState *state = io_bridge_state;
	if (!state) return -1;

	IoObject *future = ioHandles_get(future_io_handle);
	if (!future) return -1;

	// Deserialize the error from bridge_buf
	size_t pos = 0;
	int topLevel = (state->currentFrame == NULL);
	if (topLevel) IoState_pushRetainPool(state);   // see io_send
	IoObject *error = bridge_read(state, &pos);

	IoFuture_reject(future, error);
	ioHandles_release(future_io_handle);   // see io_resolve_future
	if (topLevel) IoState_popRetainPool(state);
	return 0;
}
