// Test guest for the embed component: a program that imports
// iolanguage:io/vm and calls it. `make check-embed` composes this with
// io_embed.wasm (wac plug) and runs the result under wasmtime, so every
// call here crosses a component boundary.
//
//   test.wasm        the main checks
//   test.wasm exit   what System exit does to the instance (separate run:
//                    the VM is unusable afterwards)
//   test.wasm output what Io prints, interleaved with this program's own
//                    output; the Makefile compares it with output.expected

#include "caller.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef iolanguage_io_vm_value_t Value;
typedef iolanguage_io_vm_arg_t Arg;
typedef iolanguage_io_vm_error_t Error;
typedef iolanguage_io_vm_own_object_t Own;
typedef iolanguage_io_vm_borrow_object_t Borrow;

static int checks = 0;
static int failures = 0;

static void check(int ok, const char *what) {
	checks++;
	if (!ok) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

// --- Calling ---

static Error last_error;        // of the last call that failed
static int have_error = 0;

static void clear_error(void) {
	if (have_error) iolanguage_io_vm_error_free(&last_error);
	have_error = 0;
}

static int eval(const char *code, Value *ret) {
	caller_string_t s;
	caller_string_set(&s, code);
	clear_error();
	int ok = iolanguage_io_vm_eval(&s, ret, &last_error);
	have_error = !ok;
	return ok;
}

static int perform(Own target, const char *name, Arg *args, size_t count, Value *ret) {
	caller_string_t s;
	caller_string_set(&s, name);
	iolanguage_io_vm_list_arg_t list = { args, count };
	clear_error();
	int ok = iolanguage_io_vm_method_object_perform(iolanguage_io_vm_borrow_object(target), &s, &list, ret, &last_error);
	have_error = !ok;
	return ok;
}

static int set_slot(Own target, const char *name, Arg *v) {
	caller_string_t s;
	caller_string_set(&s, name);
	clear_error();
	int ok = iolanguage_io_vm_method_object_set_slot(iolanguage_io_vm_borrow_object(target), &s, v, &last_error);
	have_error = !ok;
	return ok;
}

static void get_slot(Own target, const char *name, Value *ret) {
	caller_string_t s;
	caller_string_set(&s, name);
	iolanguage_io_vm_method_object_get_slot(iolanguage_io_vm_borrow_object(target), &s, ret);
}

static int error_has(const char *text) {
	if (!have_error) return 0;
	size_t n = strlen(text);
	for (size_t i = 0; i + n <= last_error.message.len; i++)
		if (memcmp(last_error.message.ptr + i, text, n) == 0) return 1;
	return 0;
}

// --- Values ---

static Arg number(double n) { Arg a; a.tag = IOLANGUAGE_IO_VM_ARG_NUMBER; a.val.number = n; return a; }
static Arg text(const char *s) { Arg a; a.tag = IOLANGUAGE_IO_VM_ARG_TEXT; caller_string_set(&a.val.text, s); return a; }
static Arg big(const char *s) { Arg a; a.tag = IOLANGUAGE_IO_VM_ARG_BIG_INT; caller_string_set(&a.val.big_int, s); return a; }
static Arg object(Own o) { Arg a; a.tag = IOLANGUAGE_IO_VM_ARG_OBJ; a.val.obj = iolanguage_io_vm_borrow_object(o); return a; }

static int is_number(Value *v, double n) { return v->tag == IOLANGUAGE_IO_VM_VALUE_NUMBER && v->val.number == n; }
static int is_text(Value *v, const char *s) {
	return v->tag == IOLANGUAGE_IO_VM_VALUE_TEXT && v->val.text.len == strlen(s)
		&& memcmp(v->val.text.ptr, s, v->val.text.len) == 0;
}
static int is_big(Value *v, const char *s) {
	return v->tag == IOLANGUAGE_IO_VM_VALUE_BIG_INT && v->val.big_int.len == strlen(s)
		&& memcmp(v->val.big_int.ptr, s, v->val.big_int.len) == 0;
}

// Evaluate, check, free
static void eval_number(const char *code, double n) {
	Value v;
	check(eval(code, &v) && is_number(&v, n), code);
	if (!have_error) iolanguage_io_vm_value_free(&v);
}
static void eval_text(const char *code, const char *s) {
	Value v;
	check(eval(code, &v) && is_text(&v, s), code);
	if (!have_error) iolanguage_io_vm_value_free(&v);
}

// Evaluate something that comes back as a handle
static Own eval_object(const char *code) {
	Value v;
	int ok = eval(code, &v) && v.tag == IOLANGUAGE_IO_VM_VALUE_OBJ;
	check(ok, code);
	if (!ok) {
		printf("cannot continue without %s\n", code);
		exit(1);
	}
	return v.val.obj;
}

// --- The checks ---

static void values_out(void) {
	Value v;
	eval_number("1 + 1", 2);
	eval_text("\"hello\" .. \" world\"", "hello world");
	eval_text("\"h\xC3\xA9llo\"", "h\xC3\xA9llo");                 // kept by Io as UCS-2
	eval_text("\"h\xC3\xA9llo\" asMutable appendSeq(\"!\")", "h\xC3\xA9llo!");
	eval_text("\"\"", "");
	check(eval("nil", &v) && v.tag == IOLANGUAGE_IO_VM_VALUE_NIL, "nil");
	check(eval("1 == 1", &v) && v.tag == IOLANGUAGE_IO_VM_VALUE_BOOLEAN && v.val.boolean, "true");
	check(eval("1 == 2", &v) && v.tag == IOLANGUAGE_IO_VM_VALUE_BOOLEAN && !v.val.boolean, "false");

	// A Sequence that is not valid UTF-8 cannot be a WIT string
	int ok = eval("s := Sequence clone; s append(255); s append(65); s", &v);
	check(ok && v.tag == IOLANGUAGE_IO_VM_VALUE_BYTES && v.val.bytes.len == 2
		&& v.val.bytes.ptr[0] == 255 && v.val.bytes.ptr[1] == 65, "invalid UTF-8 comes back as bytes");
	if (ok) iolanguage_io_vm_value_free(&v);

	ok = eval("BigInt from(\"123456789012345678901234567890\")", &v);
	check(ok && is_big(&v, "123456789012345678901234567890"), "BigInt out");
	if (ok) iolanguage_io_vm_value_free(&v);

	ok = eval("v := Vector clone setSize(2); v atPut(0, 1.5); v atPut(1, -2); v", &v);
	float f[2] = {0, 0};
	if (ok && v.tag == IOLANGUAGE_IO_VM_VALUE_NUMBERS && v.val.numbers.data.len == 8)
		memcpy(f, v.val.numbers.data.ptr, 8);
	check(ok && v.tag == IOLANGUAGE_IO_VM_VALUE_NUMBERS
		&& v.val.numbers.items == IOLANGUAGE_IO_VM_ITEM_TYPE_FLOAT32 && f[0] == 1.5f && f[1] == -2.0f, "Vector out");
	if (ok) iolanguage_io_vm_value_free(&v);

	eval_number("wait(0.05); 3", 3);
}

static void errors(void) {
	Value v;
	check(!eval("1 foo", &v) && error_has("does not respond to 'foo'"), "an exception is an error");
	check(have_error && last_error.stack.len > 0, "with a backtrace");
	check(!eval("Exception raise(\"custom\")", &v) && error_has("custom"), "raised message");
	check(!eval("list(1, 2", &v), "a syntax error is an error");
	eval_number("40 + 2", 42);   // and the VM carries on
}

static void state_and_slots(Own lobby) {
	Value v;
	eval_number("counter := 41", 41);
	eval_number("counter + 1", 42);

	get_slot(lobby, "counter", &v);
	check(is_number(&v, 41), "get-slot reads what eval set");
	get_slot(lobby, "noSuchSlotAnywhere", &v);
	check(v.tag == IOLANGUAGE_IO_VM_VALUE_NIL, "get-slot of a missing slot is nil");

	Arg a = text("from the host");
	check(set_slot(lobby, "fromHost", &a), "set-slot text");
	eval_text("fromHost", "from the host");
	eval_text("fromHost type", "Sequence");

	a = text("h\xC3\xA9llo");
	check(set_slot(lobby, "accented", &a), "set-slot non-ASCII text");
	eval_number("accented size", 5);   // characters, as for a literal
	eval_text("accented", "h\xC3\xA9llo");

	a.tag = IOLANGUAGE_IO_VM_ARG_NIL;
	check(set_slot(lobby, "nothing", &a), "set-slot nil");
	a.tag = IOLANGUAGE_IO_VM_ARG_BOOLEAN;
	a.val.boolean = true;
	check(set_slot(lobby, "flag", &a), "set-slot boolean");
	eval_text("if(flag and nothing isNil, \"yes\", \"no\")", "yes");

	// get-slot does not activate: a method comes back as a handle
	Value m;
	eval("double := method(x, x * 2); nil", &v);
	get_slot(lobby, "double", &m);
	check(m.tag == IOLANGUAGE_IO_VM_VALUE_OBJ, "get-slot of a method is a handle");
	if (m.tag == IOLANGUAGE_IO_VM_VALUE_OBJ) iolanguage_io_vm_object_drop_own(m.val.obj);
}

static void messages(Own lobby) {
	Value v;
	eval("Dog := Object clone do(name ::= nil; speak := method(name .. \" says woof\")); nil", &v);
	Own dog = eval_object("Dog clone");

	Arg args[2];
	args[0] = text("Rex");
	int ok = perform(dog, "setName", args, 1, &v);
	check(ok && v.tag == IOLANGUAGE_IO_VM_VALUE_OBJ, "perform with an argument returns self as a handle");
	if (ok && v.tag == IOLANGUAGE_IO_VM_VALUE_OBJ) {
		check(iolanguage_io_vm_method_object_is_same(iolanguage_io_vm_borrow_object(v.val.obj),
			iolanguage_io_vm_borrow_object(dog)), "is-same: two handles, one object");
		iolanguage_io_vm_object_drop_own(v.val.obj);
	}
	ok = perform(dog, "speak", NULL, 0, &v);
	check(ok && is_text(&v, "Rex says woof"), "perform with no arguments");
	if (ok) iolanguage_io_vm_value_free(&v);

	check(!perform(dog, "noSuchMethod", NULL, 0, &v) && error_has("does not respond"), "perform: an exception is an error");
	check(!iolanguage_io_vm_method_object_is_same(iolanguage_io_vm_borrow_object(dog),
		iolanguage_io_vm_borrow_object(lobby)), "is-same: different objects");

	// Lists and Maps come back as handles
	Own list = eval_object("list(10, 20, 30)");
	check(perform(list, "size", NULL, 0, &v) && is_number(&v, 3), "List size through a handle");
	args[0] = number(1);
	check(perform(list, "at", args, 1, &v) && is_number(&v, 20), "List at through a handle");
	iolanguage_io_vm_object_drop_own(list);

	Own map = eval_object("Map clone atPut(\"a\", 1)");
	args[0] = text("b");
	args[1] = number(2);
	check(perform(map, "atPut", args, 2, &v), "Map atPut through a handle");
	if (!have_error && v.tag == IOLANGUAGE_IO_VM_VALUE_OBJ) iolanguage_io_vm_object_drop_own(v.val.obj);
	args[0] = text("b");
	check(perform(map, "at", args, 1, &v) && is_number(&v, 2), "Map at through a handle");
	iolanguage_io_vm_object_drop_own(map);

	// A block is run by performing "call"
	Own block = eval_object("block(x, x * 2)");
	args[0] = number(21);
	check(perform(block, "call", args, 1, &v) && is_number(&v, 42), "block call");
	iolanguage_io_vm_object_drop_own(block);

	// An object passed as an argument is borrowed: still usable afterwards
	Arg a = object(dog);
	check(set_slot(lobby, "pet", &a), "set-slot with an object");
	check(set_slot(lobby, "pet", &a), "and again with the same handle");
	args[0] = object(dog);
	args[1] = object(dog);
	Own held = eval_object("list()");
	check(perform(held, "append", args, 2, &v), "perform with the handle twice in a list");
	if (!have_error && v.tag == IOLANGUAGE_IO_VM_VALUE_OBJ) iolanguage_io_vm_object_drop_own(v.val.obj);
	iolanguage_io_vm_object_drop_own(held);
	ok = perform(dog, "speak", NULL, 0, &v);
	check(ok && is_text(&v, "Rex says woof"), "the handle still works");
	if (ok) iolanguage_io_vm_value_free(&v);
	eval_text("pet name", "Rex");

	Value pet;
	get_slot(lobby, "pet", &pet);
	check(pet.tag == IOLANGUAGE_IO_VM_VALUE_OBJ && iolanguage_io_vm_method_object_is_same(
		iolanguage_io_vm_borrow_object(pet.val.obj), iolanguage_io_vm_borrow_object(dog)), "the slot holds the same object");
	if (pet.tag == IOLANGUAGE_IO_VM_VALUE_OBJ) iolanguage_io_vm_object_drop_own(pet.val.obj);

	iolanguage_io_vm_object_drop_own(dog);
}

static void values_in(Own lobby) {
	Value v;
	Arg a;

	a = big("-123456789012345678901234567890");
	check(set_slot(lobby, "big", &a), "set-slot big-int");
	eval_text("big type", "BigInt");
	int ok = eval("big", &v);
	check(ok && is_big(&v, "-123456789012345678901234567890"), "big-int round trip");
	if (ok) iolanguage_io_vm_value_free(&v);

	// A bad argument is an error, and changes nothing
	a = number(5);
	set_slot(lobby, "n", &a);
	a = big("12x");
	check(!set_slot(lobby, "n", &a) && error_has("big-int"), "a bad big-int is an error");
	a = big("");
	check(!set_slot(lobby, "n", &a), "so is an empty one");
	get_slot(lobby, "n", &v);
	check(is_number(&v, 5), "and the slot keeps its old value");
	Arg args[2];
	args[0] = number(1);
	args[1] = big("--1");
	Own list = eval_object("probe := list()");
	check(!perform(list, "append", args, 2, &v), "perform with a bad argument is an error");
	iolanguage_io_vm_object_drop_own(list);
	eval_number("probe size", 0);   // the message was not sent

	double items[2] = {1.5, 2.5};
	a.tag = IOLANGUAGE_IO_VM_ARG_NUMBERS;
	a.val.numbers.items = IOLANGUAGE_IO_VM_ITEM_TYPE_FLOAT64;
	a.val.numbers.data.ptr = (uint8_t *)items;
	a.val.numbers.data.len = sizeof(items);
	check(set_slot(lobby, "vec", &a), "set-slot numbers");
	eval_number("vec size", 2);
	eval_number("vec at(1)", 2.5);
	eval_text("vec itemType", "float64");
	a.val.numbers.data.len = sizeof(items) - 1;
	check(!set_slot(lobby, "vec", &a) && error_has("multiple"), "numbers with a ragged length is an error");

	uint8_t raw[3] = {0xFF, 0x00, 0x41};
	a.tag = IOLANGUAGE_IO_VM_ARG_BYTES;
	a.val.bytes.ptr = raw;
	a.val.bytes.len = 3;
	check(set_slot(lobby, "raw", &a), "set-slot bytes");
	eval_number("raw size", 3);
	get_slot(lobby, "raw", &v);
	check(v.tag == IOLANGUAGE_IO_VM_VALUE_BYTES && v.val.bytes.len == 3
		&& memcmp(v.val.bytes.ptr, raw, 3) == 0, "bytes round trip");
	iolanguage_io_vm_value_free(&v);
}

// Two handles to an object nothing else refers to: drop one, collect,
// and the other must still work.
static void collection(void) {
	Value v;
	Own first = eval_object("Object clone do(tag := 99)");
	check(perform(first, "thisContext", NULL, 0, &v) && v.tag == IOLANGUAGE_IO_VM_VALUE_OBJ, "second handle");
	Own second = v.val.obj;
	iolanguage_io_vm_object_drop_own(first);
	eval("2000 repeat(Object clone); Collector collect; Collector collect; nil", &v);
	check(perform(second, "tag", NULL, 0, &v) && is_number(&v, 99), "survives collection through the other handle");
	eval("2000 repeat(list(1, 2, 3) map(x, x asString)); Collector collect; nil", &v);
	check(perform(second, "tag", NULL, 0, &v) && is_number(&v, 99), "and again");
	iolanguage_io_vm_object_drop_own(second);
	eval_number("Collector collect; 1", 1);
}

// System exit ends the VM, not the host: this call and later ones fail.
static void exited(void) {
	Value v;
	Own lobby = iolanguage_io_vm_lobby();
	eval_number("before := 1", 1);
	check(!eval("System exit(3)", &v) && error_has("exited (System exit, code 3)"), "the call that exits is an error");
	check(!eval("1 + 1", &v) && error_has("exited"), "later evals are errors");
	check(!perform(lobby, "before", NULL, 0, &v) && error_has("exited"), "later performs are errors");
	Arg a = number(2);
	check(!set_slot(lobby, "before", &a) && error_has("exited"), "later set-slots are errors");
	iolanguage_io_vm_object_drop_own(lobby);
}

// What Io prints reaches the host before the call returns, so it stays in
// order with the caller's own output. Run with standard output piped: libc
// buffers fully then, and unflushed output from Io would be lost.
static void output(void) {
	Value v;
	Own lobby = iolanguage_io_vm_lobby();
	eval("\"io 1\" println; nil", &v);
	printf("guest 2\n");
	fflush(stdout);
	eval("\"io 3\" print; nil", &v);
	printf(" guest 4\n");
	fflush(stdout);
	eval("say := method(\"io 5\" println; nil)", &v);
	iolanguage_io_vm_value_free(&v);
	perform(lobby, "say", NULL, 0, &v);
	printf("guest 6\n");
	fflush(stdout);
	iolanguage_io_vm_object_drop_own(lobby);
}

int main(int argc, char **argv) {
	if (argc > 1 && strcmp(argv[1], "output") == 0) {
		output();
		clear_error();
		return 0;
	}
	if (argc > 1 && strcmp(argv[1], "exit") == 0) {
		exited();
	} else {
		Own lobby = iolanguage_io_vm_lobby();
		values_out();
		errors();
		state_and_slots(lobby);
		messages(lobby);
		values_in(lobby);
		collection();
		iolanguage_io_vm_object_drop_own(lobby);
	}
	clear_error();
	if (failures) {
		printf("embed: %d of %d checks FAILED\n", failures, checks);
		return 1;
	}
	printf("embed: %d checks passed\n", checks);
	return 0;
}
