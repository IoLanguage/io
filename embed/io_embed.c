// The Io VM as a library-style WebAssembly component.
//
// Implements the `iolanguage:io/vm` interface in wit/io.wit, through the C
// bindings wit-bindgen generates from it (gen/). Another component, or a
// host program, calls these exports: evaluate code, send messages to Io
// objects, read and set slots.
//
// One instance of the component is one VM, created on the first call.
// Values cross as the JS bridge sends them: plain data is copied, anything
// else is a handle (a WIT resource) that keeps its Io object alive.
//
// See agents/wasm/subplans/Component.md.

#include "IoState.h"
#include "IoObject.h"
#include "IoSeq.h"
#include "IoNumber.h"
#include "IoMessage.h"
#include "IoCoroutine.h"
#include "IoBigInt.h"
#include "UArray.h"
#include "embed.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef exports_iolanguage_io_vm_object_t Rep;
typedef exports_iolanguage_io_vm_value_t Value;
typedef exports_iolanguage_io_vm_arg_t Arg;
typedef exports_iolanguage_io_vm_error_t Error;

void IoAddonsInit(IoObject *context) { (void)context; }

static IoState *state = NULL;

// --- Handles ---
//
// The representation of an `object` resource: one node per handle, in a
// list the collector marks from. Two handles to one Io object are two
// nodes. The component model calls the destructor when a handle is dropped.

struct exports_iolanguage_io_vm_object_t {
	IoObject *io;
	Rep *prev;
	Rep *next;
};

static Rep *reps = NULL;

// Defined in IoCoroutine.c: called when the main coroutine is marked. The
// JS bridge uses it in the browser build; this build has no JS bridge, so
// it has to install its own or held objects would be collected.
extern void (*IoJSBridge_markIoHandlesFunc)(void);

static void mark_reps(void) {
	for (Rep *r = reps; r; r = r->next) IoObject_shouldMarkIfNonNull(r->io);
}

static exports_iolanguage_io_vm_own_object_t handle_for(IoObject *io) {
	Rep *r = io_malloc(sizeof(Rep));
	r->io = io;
	r->prev = NULL;
	r->next = reps;
	if (reps) reps->prev = r;
	reps = r;
	// The list is marked as part of the main coroutine, so tell the
	// collector that coroutine now refers to the object.
	IoObject_addingRef_(state->mainCoroutine, io);
	return exports_iolanguage_io_vm_object_new(r);
}

void exports_iolanguage_io_vm_object_destructor(Rep *r) {
	if (r->prev) r->prev->next = r->next;
	else reps = r->next;
	if (r->next) r->next->prev = r->prev;
	io_free(r);
}

// --- VM lifetime ---

// Exceptions are returned to the caller, so nothing is printed for them
static void exception_callback(void *context, IoObject *coroutine) {
	(void)context;
	(void)coroutine;
}

static void ensure_vm(void) {
	if (state) return;
	state = IoState_new();
	IoState_init(state);
	IoState_exceptionCallback_(state, exception_callback);

	const char *argv[] = {"io"};
	IoState_argc_argv_(state, 1, argv);

	IoObject_setSlot_to_(state->core,
		IoState_symbolWithCString_(state, "BigInt"), IoBigInt_proto(state));

	IoJSBridge_markIoHandlesFunc = mark_reps;
}

// --- Strings and errors going out ---

static void string_out(embed_string_t *ret, const char *s, size_t len) {
	ret->len = len;
	ret->ptr = NULL;
	if (len > 0) {
		ret->ptr = malloc(len);   // the host frees it: not io_malloc
		if (!ret->ptr) io_outOfMemory_(len);
		memcpy(ret->ptr, s, len);
	}
}

static void error_out(Error *err, const char *message) {
	string_out(&err->message, message, strlen(message));
	string_out(&err->stack, "", 0);
}

// `System exit` ends the VM: IoState_exit sets shouldExit, nothing clears
// it, and the eval loop unwinds at once while it is set. The call that
// exits and every later one report it. The host is not ended.
static int vm_exited(Error *err) {
	if (!state->shouldExit) return 0;
	if (err) {
		char msg[96];
		snprintf(msg, sizeof(msg),
			"the Io VM has exited (System exit, code %d)", state->exitResult);
		error_out(err, msg);
	}
	return 1;
}

// A WIT string must be valid Unicode: the canonical ABI traps on anything
// else. Strict UTF-8: no overlong forms, no surrogates, nothing above
// U+10FFFF.
static int is_utf8(const uint8_t *s, size_t len) {
	size_t i = 0;
	while (i < len) {
		uint8_t c = s[i];
		size_t n;
		uint32_t cp;
		if (c < 0x80) { i++; continue; }
		else if ((c & 0xE0) == 0xC0) { n = 1; cp = c & 0x1F; }
		else if ((c & 0xF0) == 0xE0) { n = 2; cp = c & 0x0F; }
		else if ((c & 0xF8) == 0xF0) { n = 3; cp = c & 0x07; }
		else return 0;
		if (i + n >= len) return 0;
		for (size_t k = 1; k <= n; k++) {
			if ((s[i + k] & 0xC0) != 0x80) return 0;
			cp = (cp << 6) | (s[i + k] & 0x3F);
		}
		if (n == 1 && cp < 0x80) return 0;
		if (n == 2 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) return 0;
		if (n == 3 && (cp < 0x10000 || cp > 0x10FFFF)) return 0;
		i += n + 1;
	}
	return 1;
}

// --- Io value -> WIT value ---

static int item_type_out(CTYPE ct) {
	switch (ct) {
	case CTYPE_uint8_t:   return EXPORTS_IOLANGUAGE_IO_VM_ITEM_TYPE_UINT8;
	case CTYPE_uint16_t:  return EXPORTS_IOLANGUAGE_IO_VM_ITEM_TYPE_UINT16;
	case CTYPE_uint32_t:  return EXPORTS_IOLANGUAGE_IO_VM_ITEM_TYPE_UINT32;
	case CTYPE_int8_t:    return EXPORTS_IOLANGUAGE_IO_VM_ITEM_TYPE_INT8;
	case CTYPE_int16_t:   return EXPORTS_IOLANGUAGE_IO_VM_ITEM_TYPE_INT16;
	case CTYPE_int32_t:   return EXPORTS_IOLANGUAGE_IO_VM_ITEM_TYPE_INT32;
	case CTYPE_float32_t: return EXPORTS_IOLANGUAGE_IO_VM_ITEM_TYPE_FLOAT32;
	case CTYPE_float64_t: return EXPORTS_IOLANGUAGE_IO_VM_ITEM_TYPE_FLOAT64;
	default:              return -1;
	}
}

static void bytes_out(embed_list_u8_t *ret, const uint8_t *data, size_t len) {
	ret->len = len;
	ret->ptr = NULL;
	if (len > 0) {
		ret->ptr = malloc(len);   // the host frees it: not io_malloc
		if (!ret->ptr) io_outOfMemory_(len);
		memcpy(ret->ptr, data, len);
	}
}

// A Sequence is text if its bytes, as UTF-8, are valid Unicode. Io keeps
// non-ASCII string literals in a fixed-width encoding, so those are
// transcoded first.
static void seq_out(IoObject *seq, Value *ret) {
	UArray *ua = IoSeq_rawUArray(seq);
	size_t byteLen = ua->size * (size_t)ua->itemSize;

	if (ua->encoding == CENCODING_NUMBER) {
		int it = item_type_out(ua->itemType);
		if (it >= 0) {
			ret->tag = EXPORTS_IOLANGUAGE_IO_VM_VALUE_NUMBERS;
			ret->val.numbers.items = (exports_iolanguage_io_vm_item_type_t)it;
			bytes_out(&ret->val.numbers.data, ua->data, byteLen);
			return;
		}
		// A Vector of 64-bit integers has no case: the caller gets a handle
		ret->tag = EXPORTS_IOLANGUAGE_IO_VM_VALUE_OBJ;
		ret->val.obj = handle_for(seq);
		return;
	}

	if (ua->itemSize == 1) {
		if (is_utf8(ua->data, byteLen)) {
			ret->tag = EXPORTS_IOLANGUAGE_IO_VM_VALUE_TEXT;
			string_out(&ret->val.text, (const char *)ua->data, byteLen);
			return;
		}
	} else {
		UArray *utf8 = UArray_asUTF8(ua);
		size_t len = utf8->size * (size_t)utf8->itemSize;
		int ok = is_utf8(utf8->data, len);
		if (ok) {
			ret->tag = EXPORTS_IOLANGUAGE_IO_VM_VALUE_TEXT;
			string_out(&ret->val.text, (const char *)utf8->data, len);
		}
		UArray_free(utf8);
		if (ok) return;
	}

	ret->tag = EXPORTS_IOLANGUAGE_IO_VM_VALUE_BYTES;
	bytes_out(&ret->val.bytes, ua->data, byteLen);
}

static void value_out(IoObject *v, Value *ret) {
	if (!v || v == state->ioNil) {
		ret->tag = EXPORTS_IOLANGUAGE_IO_VM_VALUE_NIL;
	} else if (v == state->ioTrue || v == state->ioFalse) {
		ret->tag = EXPORTS_IOLANGUAGE_IO_VM_VALUE_BOOLEAN;
		ret->val.boolean = (v == state->ioTrue);
	} else if (ISNUMBER(v)) {
		ret->tag = EXPORTS_IOLANGUAGE_IO_VM_VALUE_NUMBER;
		ret->val.number = IoNumber_asDouble(v);
	} else if (ISSEQ(v)) {
		seq_out(v, ret);
	} else if (IoBigInt_isBigInt(v)) {
		int size = 0;
		size_t written = 0;
		char *digits = NULL;
		if (mp_radix_size(IoBigInt_mp(v), 10, &size) == MP_OKAY) {
			digits = io_malloc((size_t)size + 1);
			if (mp_to_radix(IoBigInt_mp(v), digits, (size_t)size + 1, &written, 10) != MP_OKAY) written = 0;
		}
		if (written > 0 && digits[written - 1] == '\0') written--;   // counts the terminator
		ret->tag = EXPORTS_IOLANGUAGE_IO_VM_VALUE_BIG_INT;
		string_out(&ret->val.big_int, digits, written);
		io_free(digits);
	} else {
		ret->tag = EXPORTS_IOLANGUAGE_IO_VM_VALUE_OBJ;
		ret->val.obj = handle_for(v);
	}
}

// --- WIT arg -> Io value ---

static const CTYPE item_types_in[] = {
	CTYPE_uint8_t, CTYPE_uint16_t, CTYPE_uint32_t,
	CTYPE_int8_t, CTYPE_int16_t, CTYPE_int32_t,
	CTYPE_float32_t, CTYPE_float64_t,
};
static const size_t item_sizes_in[] = {1, 2, 4, 1, 2, 4, 4, 8};

// Returns the Io value, or NULL with *problem set. Nothing in the VM is
// changed by a failed conversion.
static IoObject *arg_in(Arg *a, const char **problem) {
	switch (a->tag) {
	case EXPORTS_IOLANGUAGE_IO_VM_ARG_NIL:
		return state->ioNil;
	case EXPORTS_IOLANGUAGE_IO_VM_ARG_BOOLEAN:
		return a->val.boolean ? state->ioTrue : state->ioFalse;
	case EXPORTS_IOLANGUAGE_IO_VM_ARG_NUMBER:
		return IoState_numberWithDouble_(state, a->val.number);
	case EXPORTS_IOLANGUAGE_IO_VM_ARG_TEXT:
		// What a string literal is in Io: an immutable Sequence, in a
		// fixed-width encoding if it has non-ASCII characters
		return IoState_symbolWithCString_length_(state,
			(const char *)a->val.text.ptr, a->val.text.len);
	case EXPORTS_IOLANGUAGE_IO_VM_ARG_BYTES:
		return IoSeq_newWithData_length_(state, a->val.bytes.ptr, a->val.bytes.len);
	case EXPORTS_IOLANGUAGE_IO_VM_ARG_BIG_INT: {
		// IoBigInt_newFromCString ignores parse errors, so check here
		const uint8_t *s = a->val.big_int.ptr;
		size_t len = a->val.big_int.len;
		size_t first = (len > 0 && s[0] == '-') ? 1 : 0;
		int ok = len > first;
		for (size_t i = first; ok && i < len; i++) ok = (s[i] >= '0' && s[i] <= '9');
		if (!ok) {
			*problem = "big-int: not a decimal integer";
			return NULL;
		}
		char *digits = io_malloc(len + 1);
		memcpy(digits, s, len);
		digits[len] = '\0';
		IoObject *big = IoBigInt_newFromCString(state, digits);
		io_free(digits);
		return big;
	}
	case EXPORTS_IOLANGUAGE_IO_VM_ARG_NUMBERS: {
		unsigned it = a->val.numbers.items;
		if (it >= sizeof(item_types_in) / sizeof(item_types_in[0])) {
			*problem = "numbers: unknown item type";
			return NULL;
		}
		size_t len = a->val.numbers.data.len;
		if (len % item_sizes_in[it] != 0) {
			*problem = "numbers: data length is not a multiple of the item size";
			return NULL;
		}
		UArray *ua = UArray_newWithData_type_encoding_size_copy_(
			a->val.numbers.data.ptr, item_types_in[it], CENCODING_NUMBER,
			len / item_sizes_in[it], 1);
		return IoSeq_newWithUArray_copy_(state, ua, 0);
	}
	case EXPORTS_IOLANGUAGE_IO_VM_ARG_OBJ:
		return a->val.obj->io;
	default:
		*problem = "unknown kind of value";
		return NULL;
	}
}

// --- Running Io code ---

// Send m to target in its own try coroutine, so an exception is caught and
// reported here, not left to unwind. Returns 1 with *ret set, or 0 with
// *err set. Blocks until the code finishes, as the command-line VM does:
// `wait` and switches to other coroutines happen inside this call.
static int run_message(IoObject *target, IoMessage *m, Value *ret, Error *err) {
	IoCoroutine *tryCoro = IoCoroutine_newWithTry(state, target, target, m);
	state->errorRaised = 0;
	if (vm_exited(err)) return 0;

	IoObject *exception = IoCoroutine_rawException(tryCoro);
	if (exception == state->ioNil) {
		value_out(IoCoroutine_rawResult(tryCoro), ret);
		return 1;
	}

	const char *message = "Io exception";
	size_t messageLen = strlen(message);
	IoObject *text = IoObject_rawGetSlot_(exception, IoState_symbolWithCString_(state, "error"));
	UArray *utf8 = NULL;
	if (text && ISSEQ(text)) {
		utf8 = UArray_asUTF8(IoSeq_rawUArray(text));
		size_t len = utf8->size * (size_t)utf8->itemSize;
		if (is_utf8(utf8->data, len)) {
			message = (const char *)utf8->data;
			messageLen = len;
		}
	}
	string_out(&err->message, message, messageLen);
	if (utf8) UArray_free(utf8);

	// The backtrace is built by Io code. Should that fail, go without.
	string_out(&err->stack, "", 0);
	IoMessage *bt = IoMessage_newWithName_(state, IoState_symbolWithCString_(state, "backTraceString"));
	IoCoroutine *btCoro = IoCoroutine_newWithTry(state, tryCoro, tryCoro, bt);
	state->errorRaised = 0;
	if (!state->shouldExit && IoCoroutine_rawException(btCoro) == state->ioNil) {
		IoObject *trace = IoCoroutine_rawResult(btCoro);
		if (trace && ISSEQ(trace)) {
			UArray *t = UArray_asUTF8(IoSeq_rawUArray(trace));
			size_t len = t->size * (size_t)t->itemSize;
			if (is_utf8(t->data, len)) string_out(&err->stack, (const char *)t->data, len);
			UArray_free(t);
		}
	}
	return 0;
}

// What the code printed has to reach the host by the time the call returns.
// Nothing else would flush it: a library component never exits, and libc
// buffers standard output fully when it is not a terminal.
static int run(IoObject *target, IoMessage *m, Value *ret, Error *err) {
	int ok = run_message(target, m, ret, err);
	fflush(stdout);
	return ok;
}

// --- Exports ---
//
// Each call allocates on the main coroutine's retain stack, which nothing
// else pops, so each is wrapped in a retain pool. Arguments are ours to
// free; results are freed by the generated post-return functions.

bool exports_iolanguage_io_vm_eval(embed_string_t *code, Value *ret, Error *err) {
	ensure_vm();
	int ok = 0;
	if (!vm_exited(err)) {
		IoState_pushRetainPool(state);
		IoMessage *m = IoMessage_newWithName_andCachedArg_(state,
			IoState_symbolWithCString_(state, "doString"),
			IoState_symbolWithCString_length_(state, (const char *)code->ptr, code->len));
		IoMessage_addCachedArg_(m, IoState_symbolWithCString_(state, "eval"));
		ok = run(state->lobby, m, ret, err);
		IoState_popRetainPool(state);
	}
	embed_string_free(code);
	return ok;
}

exports_iolanguage_io_vm_own_object_t exports_iolanguage_io_vm_lobby(void) {
	ensure_vm();
	return handle_for(state->lobby);
}

bool exports_iolanguage_io_vm_method_object_perform(Rep *self, embed_string_t *name,
		exports_iolanguage_io_vm_list_arg_t *args, Value *ret, Error *err) {
	ensure_vm();
	int ok = 0;
	if (!vm_exited(err)) {
		IoState_pushRetainPool(state);
		IoMessage *m = IoMessage_newWithName_(state,
			IoState_symbolWithCString_length_(state, (const char *)name->ptr, name->len));
		const char *problem = NULL;
		for (size_t i = 0; i < args->len && !problem; i++) {
			IoObject *v = arg_in(&args->ptr[i], &problem);
			if (v) IoMessage_addCachedArg_(m, v);
		}
		if (problem) error_out(err, problem);
		else ok = run(self->io, m, ret, err);
		IoState_popRetainPool(state);
	}
	embed_string_free(name);
	exports_iolanguage_io_vm_list_arg_free(args);
	return ok;
}

void exports_iolanguage_io_vm_method_object_get_slot(Rep *self, embed_string_t *name, Value *ret) {
	ensure_vm();
	IoState_pushRetainPool(state);
	IoObject *v = IoObject_rawGetSlot_(self->io,
		IoState_symbolWithCString_length_(state, (const char *)name->ptr, name->len));
	value_out(v, ret);
	IoState_popRetainPool(state);
	embed_string_free(name);
}

bool exports_iolanguage_io_vm_method_object_set_slot(Rep *self, embed_string_t *name, Arg *v, Error *err) {
	ensure_vm();
	int ok = 0;
	if (!vm_exited(err)) {
		IoState_pushRetainPool(state);
		const char *problem = NULL;
		IoObject *value = arg_in(v, &problem);
		if (value) {
			IoObject_setSlot_to_(self->io,
				IoState_symbolWithCString_length_(state, (const char *)name->ptr, name->len), value);
			ok = 1;
		} else {
			error_out(err, problem);
		}
		IoState_popRetainPool(state);
	}
	embed_string_free(name);
	exports_iolanguage_io_vm_arg_free(v);
	return ok;
}

bool exports_iolanguage_io_vm_method_object_is_same(Rep *self, Rep *other) {
	return self->io == other->io;
}
