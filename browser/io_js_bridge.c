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

// ---- Proto ID ----

static const char *protoId = "JSObject";

// ---- JsTypes undefined singleton ----

IoObject *ioUndefined = NULL;

#define HANDLE(self) ((int)(intptr_t)IoObject_dataPointer(self))
#define SET_HANDLE(self, h) IoObject_setDataPointer_(self, (void *)(intptr_t)(h))

static IoObject *IoJSObject_rawClone(IoObject *proto);
#define IS_JSOBJECT(self) IoObject_hasCloneFunc_(self, (IoTagCloneFunc *)IoJSObject_rawClone)

// ---- Bridge buffer ----

#define BRIDGE_BUF_SIZE (64 * 1024)
static unsigned char bridge_buf[BRIDGE_BUF_SIZE];

__attribute__((export_name("io_get_bridge_buf")))
unsigned char *io_get_bridge_buf(void) { return bridge_buf; }

__attribute__((export_name("io_get_bridge_buf_size")))
int io_get_bridge_buf_size(void) { return BRIDGE_BUF_SIZE; }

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
JS_IMPORT(js_set_prop)   extern void js_set_prop(int handle, const char *name, int name_len);
JS_IMPORT(js_call_func)  extern int js_call_func(int handle, int argc);
JS_IMPORT(js_typeof)     extern int js_typeof(int handle, char *buf, int sz);
JS_IMPORT(js_get_global) extern int js_get_global(void);
JS_IMPORT(js_release)    extern void js_release(int h);
JS_IMPORT(js_new_function) extern int js_new_function(const char *code, int code_len);
JS_IMPORT(js_watch_promise) extern void js_watch_promise(int promise_handle, int future_io_handle);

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

static int serialize_io_to_buf_r(IoState *state, IoObject *obj, unsigned char *buf, int maxLen,
                                  IoObject **visited, int *visitedCount) {
	if (maxLen < 1) return 0;

	if (obj == state->ioNil) {
		buf[0] = TYPE_NIL;
		return 1;
	}

	if (ioUndefined && obj == ioUndefined) {
		buf[0] = TYPE_UNDEFINED;
		return 1;
	}

	if (obj == state->ioTrue) {
		buf[0] = TYPE_TRUE;
		return 1;
	}

	if (obj == state->ioFalse) {
		buf[0] = TYPE_FALSE;
		return 1;
	}

	if (ISNUMBER(obj)) {
		if (maxLen < 9) return 0;
		buf[0] = TYPE_NUMBER;
		double val = IoObject_dataDouble(obj);
		memcpy(buf + 1, &val, 8);
		return 9;
	}

	if (ISSEQ(obj)) {
		UArray *uarray = IoSeq_rawUArray(obj);
		// Numeric sequence (Vector) → TypedArray
		if (uarray->encoding == CENCODING_NUMBER) {
			int wt = ctype_to_wire_itemtype(uarray->itemType);
			if (wt < 0) goto seq_as_string; // unsupported type, fall through to string
			int count = (int)uarray->size;
			int byteLen = count * uarray->itemSize;
			if (maxLen < 6 + byteLen) return 0;
			buf[0] = TYPE_TYPEDARRAY;
			buf[1] = (unsigned char)wt;
			memcpy(buf + 2, &count, 4);
			memcpy(buf + 6, uarray->data, byteLen);
			return 6 + byteLen;
		}
	seq_as_string:;
		const char *str = CSTRING(obj);
		int slen = (int)IoSeq_rawSize(obj);
		if (maxLen < 5 + slen) return 0;
		buf[0] = TYPE_STRING;
		memcpy(buf + 1, &slen, 4);
		memcpy(buf + 5, str, slen);
		return 5 + slen;
	}

	if (ISLIST(obj)) {
		// Cycle detection for containers
		for (int i = 0; i < *visitedCount; i++) {
			if (visited[i] == obj) return -1; // cycle
		}
		if (*visitedCount >= VISITED_MAX) return -1;
		visited[(*visitedCount)++] = obj;

		List *list = IoList_rawList((IoList *)obj);
		int count = (int)List_size(list);
		if (maxLen < 5) return 0;
		buf[0] = TYPE_ARRAY;
		memcpy(buf + 1, &count, 4);
		int offset = 5;
		for (int i = 0; i < count; i++) {
			IoObject *item = (IoObject *)List_at_(list, i);
			int wrote = serialize_io_to_buf_r(state, item, buf + offset, maxLen - offset, visited, visitedCount);
			if (wrote <= 0) return wrote; // 0=overflow, -1=cycle
			offset += wrote;
		}
		(*visitedCount)--;
		return offset;
	}

	if (ISMAP(obj)) {
		// Cycle detection for containers
		for (int i = 0; i < *visitedCount; i++) {
			if (visited[i] == obj) return -1; // cycle
		}
		if (*visitedCount >= VISITED_MAX) return -1;
		visited[(*visitedCount)++] = obj;

		PHash *hash = IoMap_rawHash((IoMap *)obj);
		int count = (int)PHash_count(hash);
		if (maxLen < 5) return 0;
		buf[0] = TYPE_OBJECT;
		memcpy(buf + 1, &count, 4);
		int offset = 5;
		PHASH_FOREACH(hash, k, v,
			const char *kstr = CSTRING((IoObject *)k);
			int klen = (int)IoSeq_rawSize((IoObject *)k);
			if (offset + 4 + klen >= maxLen) return 0;
			memcpy(buf + offset, &klen, 4);
			offset += 4;
			memcpy(buf + offset, kstr, klen);
			offset += klen;
			int wrote = serialize_io_to_buf_r(state, (IoObject *)v, buf + offset, maxLen - offset, visited, visitedCount);
			if (wrote <= 0) { (*visitedCount)--; return wrote; }
			offset += wrote;
		);
		(*visitedCount)--;
		return offset;
	}

	if (IoBigInt_isBigInt(obj)) {
		// Wire format: [13][len:u32 LE][decimal_string]
		int radixSize = 0;
		mp_radix_size(IoBigInt_mp(obj), 10, &radixSize);
		if (maxLen < 5 + radixSize) return 0;
		char *tmp = malloc(radixSize + 1);
		size_t written = 0;
		mp_to_radix(IoBigInt_mp(obj), tmp, radixSize + 1, &written, 10);
		int slen = (int)written;
		// mp_to_radix includes null terminator in written, exclude it
		if (slen > 0 && tmp[slen - 1] == '\0') slen--;
		buf[0] = TYPE_BIGINT;
		memcpy(buf + 1, &slen, 4);
		memcpy(buf + 5, tmp, slen);
		free(tmp);
		return 5 + slen;
	}

	if (IS_JSOBJECT(obj)) {
		if (maxLen < 5) return 0;
		buf[0] = TYPE_JSREF;
		int h = HANDLE(obj);
		memcpy(buf + 1, &h, 4);
		return 5;
	}

	// Other Io objects: register as ioHandle reference
	{
		if (maxLen < 5) return 0;
		int h = ioHandles_register(obj);
		if (h < 0) return 0;
		buf[0] = TYPE_IOREF;
		memcpy(buf + 1, &h, 4);
		return 5;
	}
}

// Top-level serialize wrapper with cycle detection init
static int serialize_io_to_buf(IoState *state, IoObject *obj, unsigned char *buf, int maxLen) {
	IoObject *visited[VISITED_MAX];
	int visitedCount = 0;
	int result = serialize_io_to_buf_r(state, obj, buf, maxLen, visited, &visitedCount);
	return result < 0 ? 0 : result; // -1 (cycle) → 0 (error) for callers that don't distinguish
}

// Serialize with cycle error reporting (for callers that can report errors)
static int serialize_io_to_buf_checked(IoState *state, IoMessage *m, IoObject *obj, unsigned char *buf, int maxLen) {
	IoObject *visited[VISITED_MAX];
	int visitedCount = 0;
	int result = serialize_io_to_buf_r(state, obj, buf, maxLen, visited, &visitedCount);
	if (result == -1) {
		IoState_error_(state, m, "bridge error: cyclic structure cannot be serialized");
		return 0;
	}
	return result;
}

// ---- Deserialization: bridge_buf → Io ----

static IoObject *deserialize_buf_to_io(IoState *state, unsigned char **ptr, unsigned char *end) {
	if (*ptr >= end) return state->ioNil;

	unsigned char type = **ptr;
	(*ptr)++;

	switch (type) {
	case TYPE_NIL:
		return state->ioNil;

	case TYPE_TRUE:
		return state->ioTrue;

	case TYPE_FALSE:
		return state->ioFalse;

	case TYPE_NUMBER: {
		if (*ptr + 8 > end) return state->ioNil;
		double val;
		memcpy(&val, *ptr, 8);
		*ptr += 8;
		return (IoObject *)IoNumber_newWithDouble_(state, val);
	}

	case TYPE_STRING: {
		if (*ptr + 4 > end) return state->ioNil;
		int slen;
		memcpy(&slen, *ptr, 4);
		*ptr += 4;
		if (*ptr + slen > end) return state->ioNil;
		IoObject *seq = (IoObject *)IoSeq_newWithData_length_(state, *ptr, slen);
		*ptr += slen;
		return seq;
	}

	case TYPE_ARRAY: {
		if (*ptr + 4 > end) return state->ioNil;
		int count;
		memcpy(&count, *ptr, 4);
		*ptr += 4;
		IoList *list = IoList_new(state);
		for (int i = 0; i < count; i++) {
			IoObject *item = deserialize_buf_to_io(state, ptr, end);
			IoList_rawAppend_(list, item);
		}
		return (IoObject *)list;
	}

	case TYPE_OBJECT: {
		if (*ptr + 4 > end) return state->ioNil;
		int count;
		memcpy(&count, *ptr, 4);
		*ptr += 4;
		IoMap *map = IoMap_new(state);
		for (int i = 0; i < count; i++) {
			if (*ptr + 4 > end) break;
			int klen;
			memcpy(&klen, *ptr, 4);
			*ptr += 4;
			if (*ptr + klen > end) break;
			*ptr += klen;
			IoSymbol *key = IoState_symbolWithCString_length_(state, (const char *)(*ptr - klen), klen);
			IoObject *val = deserialize_buf_to_io(state, ptr, end);
			IoMap_rawAtPut(map, key, val);
		}
		return (IoObject *)map;
	}

	case TYPE_JSREF: {
		if (*ptr + 4 > end) return state->ioNil;
		int h;
		memcpy(&h, *ptr, 4);
		*ptr += 4;
		return IoJSObject_newWithHandle_(state, h);
	}

	case TYPE_IOREF: {
		if (*ptr + 4 > end) return state->ioNil;
		int h;
		memcpy(&h, *ptr, 4);
		*ptr += 4;
		IoObject *obj = ioHandles_get(h);
		return obj ? obj : state->ioNil;
	}

	case TYPE_UNDEFINED:
		return ioUndefined ? ioUndefined : state->ioNil;

	case TYPE_TYPEDARRAY: {
		if (*ptr + 5 > end) return state->ioNil;
		int wt = (int)(**ptr);
		(*ptr)++;
		int count;
		memcpy(&count, *ptr, 4);
		*ptr += 4;
		CTYPE ct = wire_itemtype_to_ctype(wt);
		int itemSize = (wt >= 0 && wt < 8) ? wire_itemtype_sizes[wt] : 1;
		int byteLen = count * itemSize;
		if (*ptr + byteLen > end) return state->ioNil;
		UArray *ua = UArray_newWithData_type_encoding_size_copy_(
			*ptr, ct, CENCODING_NUMBER, count, 1);
		*ptr += byteLen;
		return (IoObject *)IoSeq_newWithUArray_copy_(state, ua, 0);
	}

	case TYPE_FUTURE: {
		if (*ptr + 4 > end) return state->ioNil;
		int promiseH;
		memcpy(&promiseH, *ptr, 4);
		*ptr += 4;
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
		if (*ptr + 4 > end) return state->ioNil;
		int slen;
		memcpy(&slen, *ptr, 4);
		*ptr += 4;
		if (*ptr + slen > end) return state->ioNil;
		// Null-terminate for mp_read_radix
		char *tmp = malloc(slen + 1);
		memcpy(tmp, *ptr, slen);
		tmp[slen] = '\0';
		*ptr += slen;
		IoObject *bigint = IoBigInt_newFromCString(state, tmp);
		free(tmp);
		return bigint;
	}

	case TYPE_ERROR: {
		if (*ptr + 4 > end) return state->ioNil;
		int slen;
		memcpy(&slen, *ptr, 4);
		*ptr += 4;
		if (*ptr + slen > end) return state->ioNil;
		// We don't raise here — caller checks for TYPE_ERROR before deserializing
		*ptr += slen;
		// Skip the error handle (4 bytes) if present
		if (*ptr + 4 <= end) *ptr += 4;
		return state->ioNil;
	}

	default:
		return state->ioNil;
	}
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

// forward: dispatched for any unrecognized message on JSObject
IO_METHOD(IoObject, JSObject_forward) {
	IoSymbol *name = IoMessage_name(m);
	const char *cname = CSTRING(name);
	int nameLen = (int)IoSeq_rawSize(name);
	int argc = IoMessage_argCount(m);

	// Evaluate all args into a local array first (buffer re-entrancy safety)
	IoObject *args[32];
	int argCount = argc < 32 ? argc : 32;
	for (int i = 0; i < argCount; i++) {
		args[i] = IoMessage_locals_valueArgAt_(m, locals, i);
		if (IOSTATE->errorRaised) return IONIL(self);
	}

	// Serialize args to bridge_buf
	int offset = 0;
	for (int i = 0; i < argCount; i++) {
		int wrote = serialize_io_to_buf_checked(IOSTATE, m, args[i], bridge_buf + offset, BRIDGE_BUF_SIZE - offset);
		if (wrote == 0) {
			if (!IOSTATE->errorRaised)
				IoState_error_(IOSTATE, m, "JS bridge: argument serialization overflow");
			return IONIL(self);
		}
		offset += wrote;
	}

	// Call into JS
	int resultType = js_call(HANDLE(self), cname, nameLen, argCount);

	// Check for error
	if (resultType < 0 || bridge_buf[0] == TYPE_ERROR) {
		if (bridge_buf[0] == TYPE_ERROR) {
			unsigned char *p = bridge_buf + 1;
			int errLen = 0;
			if (p + 4 <= bridge_buf + BRIDGE_BUF_SIZE) {
				memcpy(&errLen, p, 4);
				p += 4;
			}
			char errBuf[1024];
			int copyLen = errLen < (int)sizeof(errBuf) - 1 ? errLen : (int)sizeof(errBuf) - 1;
			memcpy(errBuf, p, copyLen);
			errBuf[copyLen] = '\0';
			p += errLen;
			// Read error handle (exception proxy)
			int errHandle = 0;
			if (p + 4 <= bridge_buf + BRIDGE_BUF_SIZE) {
				memcpy(&errHandle, p, 4);
			}
			IoState_error_(IOSTATE, m, "JS error: %s", errBuf);
		} else {
			IoState_error_(IOSTATE, m, "JS bridge: call failed");
		}
		return IONIL(self);
	}

	// Deserialize result
	unsigned char *ptr = bridge_buf;
	unsigned char *end = bridge_buf + BRIDGE_BUF_SIZE;
	return deserialize_buf_to_io(IOSTATE, &ptr, end);
}

// get(name) — pure property get, never auto-calls functions
IO_METHOD(IoObject, JSObject_get) {
	IoSymbol *name = IoMessage_locals_symbolArgAt_(m, locals, 0);
	if (IOSTATE->errorRaised) return IONIL(self);
	const char *cname = CSTRING(name);
	int nameLen = (int)IoSeq_rawSize(name);

	js_get_prop(HANDLE(self), cname, nameLen);

	if (bridge_buf[0] == TYPE_ERROR) {
		IoState_error_(IOSTATE, m, "JS error in get");
		return IONIL(self);
	}

	unsigned char *ptr = bridge_buf;
	unsigned char *end = bridge_buf + BRIDGE_BUF_SIZE;
	return deserialize_buf_to_io(IOSTATE, &ptr, end);
}

// set(name, value) — property set, returns self
IO_METHOD(IoObject, JSObject_set) {
	IoSymbol *name = IoMessage_locals_symbolArgAt_(m, locals, 0);
	if (IOSTATE->errorRaised) return IONIL(self);
	IoObject *val = IoMessage_locals_valueArgAt_(m, locals, 1);
	if (IOSTATE->errorRaised) return IONIL(self);

	const char *cname = CSTRING(name);
	int nameLen = (int)IoSeq_rawSize(name);

	// Serialize value into bridge_buf
	int wrote = serialize_io_to_buf_checked(IOSTATE, m, val, bridge_buf, BRIDGE_BUF_SIZE);
	if (wrote == 0) {
		if (!IOSTATE->errorRaised)
			IoState_error_(IOSTATE, m, "JS bridge: value serialization overflow");
		return IONIL(self);
	}

	js_set_prop(HANDLE(self), cname, nameLen);
	return self;
}

// at(index) — array index access: obj[index]
IO_METHOD(IoObject, JSObject_at) {
	IoObject *idx = IoMessage_locals_numberArgAt_(m, locals, 0);
	if (IOSTATE->errorRaised) return IONIL(self);
	int index = (int)IoObject_dataDouble(idx);

	// Use js_call with numeric index converted to string
	char numBuf[32];
	int numLen = snprintf(numBuf, sizeof(numBuf), "%d", index);

	js_get_prop(HANDLE(self), numBuf, numLen);

	if (bridge_buf[0] == TYPE_ERROR) {
		IoState_error_(IOSTATE, m, "JS error in at");
		return IONIL(self);
	}

	unsigned char *ptr = bridge_buf;
	unsigned char *end = bridge_buf + BRIDGE_BUF_SIZE;
	return deserialize_buf_to_io(IOSTATE, &ptr, end);
}

// call(args...) — invoke self as function: obj(args...)
IO_METHOD(IoObject, JSObject_call) {
	int argc = IoMessage_argCount(m);

	IoObject *args[32];
	int argCount = argc < 32 ? argc : 32;
	for (int i = 0; i < argCount; i++) {
		args[i] = IoMessage_locals_valueArgAt_(m, locals, i);
		if (IOSTATE->errorRaised) return IONIL(self);
	}

	int offset = 0;
	for (int i = 0; i < argCount; i++) {
		int wrote = serialize_io_to_buf_checked(IOSTATE, m, args[i], bridge_buf + offset, BRIDGE_BUF_SIZE - offset);
		if (wrote == 0) {
			if (!IOSTATE->errorRaised)
				IoState_error_(IOSTATE, m, "JS bridge: argument serialization overflow");
			return IONIL(self);
		}
		offset += wrote;
	}

	js_call_func(HANDLE(self), argCount);

	if (bridge_buf[0] == TYPE_ERROR) {
		IoState_error_(IOSTATE, m, "JS error in call");
		return IONIL(self);
	}

	unsigned char *ptr = bridge_buf;
	unsigned char *end = bridge_buf + BRIDGE_BUF_SIZE;
	return deserialize_buf_to_io(IOSTATE, &ptr, end);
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
	const char *ccode = CSTRING(code);
	int codeLen = (int)IoSeq_rawSize(code);

	int handle = js_new_function(ccode, codeLen);
	if (handle <= 0) {
		// Error details are in bridge_buf
		if (bridge_buf[0] == TYPE_ERROR) {
			unsigned char *p = bridge_buf + 1;
			int errLen = 0;
			if (p + 4 <= bridge_buf + BRIDGE_BUF_SIZE) {
				memcpy(&errLen, p, 4);
				p += 4;
			}
			char errBuf[1024];
			int copyLen = errLen < (int)sizeof(errBuf) - 1 ? errLen : (int)sizeof(errBuf) - 1;
			memcpy(errBuf, p, copyLen);
			errBuf[copyLen] = '\0';
			IoState_error_(IOSTATE, m, "jsfunction error: %s", errBuf);
		} else {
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

__attribute__((export_name("io_send")))
int io_send(int io_handle, const char *name_ptr, int name_len, int argc) {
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

static int io_send_inner(IoState *state, int io_handle, const char *name_ptr, int name_len, int argc) {

	IoObject *target = ioHandles_get(io_handle);
	if (!target) return -1;

	if (state->shouldExit) {
		// After System exit the eval loop runs nothing: say so, rather
		// than hand JS a nil that looks like a result.
		static const char exited[] = "the Io VM has exited";
		int len = (int)sizeof(exited) - 1;
		int noHandle = 0;
		bridge_buf[0] = TYPE_ERROR;
		memcpy(bridge_buf + 1, &len, 4);
		memcpy(bridge_buf + 5, exited, len);
		memcpy(bridge_buf + 5 + len, &noHandle, 4);
		return 1;
	}

	// Create symbol for message name
	char nameBuf[256];
	int copyLen = name_len < (int)sizeof(nameBuf) - 1 ? name_len : (int)sizeof(nameBuf) - 1;
	memcpy(nameBuf, name_ptr, copyLen);
	nameBuf[copyLen] = '\0';

	IoSymbol *msgName = IoState_symbolWithCString_(state, nameBuf);

	// Build message with cached (pre-evaluated) args
	IoMessage *msg = IoMessage_newWithName_(state, msgName);

	// Deserialize args from bridge_buf
	unsigned char *ptr = bridge_buf;
	unsigned char *end = bridge_buf + BRIDGE_BUF_SIZE;
	for (int i = 0; i < argc; i++) {
		IoObject *arg = deserialize_buf_to_io(state, &ptr, end);
		IoMessage_addCachedArg_(msg, arg);
	}

	// Perform the message send. From inside Io (JS called back during an Io
	// call) it runs nested, on the caller's coroutine. From the JS event loop
	// it runs as its own coroutine under the scheduler, so it may wait.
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
		// Get error message from exception if available
		const char *errMsg = "Io error";
		int errHandle = 0;
		if (exception != state->ioNil) {
			// Try to get the error message
			IoObject *errMsgObj = IoObject_rawGetSlot_(exception,
				IoState_symbolWithCString_(state, "error"));
			if (errMsgObj && ISSEQ(errMsgObj)) {
				errMsg = CSTRING(errMsgObj);
			}
			// Register exception as handle for proxy access
			errHandle = ioHandles_register(exception);
			if (errHandle < 0) errHandle = 0;
		}
		int errLen = (int)strlen(errMsg);
		bridge_buf[0] = TYPE_ERROR;
		memcpy(bridge_buf + 1, &errLen, 4);
		memcpy(bridge_buf + 5, errMsg, errLen);
		memcpy(bridge_buf + 5 + errLen, &errHandle, 4);
		state->errorRaised = 0;
		return 1;
	}

	// Serialize result to bridge_buf
	int wrote = serialize_io_to_buf(state, result, bridge_buf, BRIDGE_BUF_SIZE);
	if (wrote == 0) {
		bridge_buf[0] = TYPE_NIL;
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
	unsigned char *ptr = bridge_buf;
	unsigned char *end = bridge_buf + BRIDGE_BUF_SIZE;
	int topLevel = (state->currentFrame == NULL);
	if (topLevel) IoState_pushRetainPool(state);   // see io_send
	IoObject *value = deserialize_buf_to_io(state, &ptr, end);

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
	unsigned char *ptr = bridge_buf;
	unsigned char *end = bridge_buf + BRIDGE_BUF_SIZE;
	int topLevel = (state->currentFrame == NULL);
	if (topLevel) IoState_pushRetainPool(state);   // see io_send
	IoObject *error = deserialize_buf_to_io(state, &ptr, end);

	IoFuture_reject(future, error);
	ioHandles_release(future_io_handle);   // see io_resolve_future
	if (topLevel) IoState_popRetainPool(state);
	return 0;
}
