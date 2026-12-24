// Node tests for the Io module — no browser needed.
// Usage: make check-browser-node   (or node --test browser/test/vm.test.mjs)

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { EventEmitter } from "node:events";
import { Io, IoError } from "../src/index.js";

const io = await Io.load();
globalThis.later = (v) => new Promise((resolve) => setTimeout(() => resolve(v), 20));

test("eval returns the result", async () => {
	assert.deepEqual(await io.eval("list(1, 2, 3) map(x, x * x) sum"), { status: 0, output: "==> 14\n" });
});

test("eval returns printed output", async () => {
	assert.deepEqual(await io.eval('"hi" println'), { status: 0, output: "hi\n" });
});

test("an Io exception gives status 1", async () => {
	const { status, output } = await io.eval("1 foo");
	assert.equal(status, 1);
	assert.match(output, /does not respond to 'foo'/);
});

test("a syntax error gives status 1 and the VM carries on", async () => {
	for (const src of ["x := (", "foo(1, ", '"abc', "a(b(c"]) {
		const { status, output } = await io.eval(src);
		assert.equal(status, 1, src);
		assert.match(output, /compile error/, src);
	}
	assert.equal((await io.eval("list(1, 2, 3) map(x, x * x) sum")).output, "==> 14\n");
});

test("an uncaught error prints the calls that led to it", async () => {
	const src = "btInner := method(r := 1 + nil; r)\nbtOuter := method(r := btInner; r)\nbtOuter";
	const { status, output } = await io.eval(src);
	assert.equal(status, 1);
	assert.match(output, /Number \+ .* 1\n\s+Object btInner .* 2\n\s+Object btOuter .* 3\n/);
	assert.doesNotMatch(output, /nothing on stack|hostEval/);
});

test("an exception that ends a coroutine nothing is waiting on is printed, once", async () => {
	const pause = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
	const count = (text, re) => (text.match(re) || []).length;
	const vm = await Io.load();
	let printed = "";
	vm.onOutput((text) => (printed += text));

	// In a coroutine the eval started: with the eval's output, and the eval carries on
	const first = await vm.eval('c := coroDo(Exception raise("in coroDo")); "carried on" println');
	assert.equal(first.status, 0);
	assert.equal(count(first.output, /Exception: in coroDo/g), 1);
	assert.match(first.output, /carried on/);
	assert.equal((await vm.eval("c exception error")).output, "==> in coroDo\n");

	// After the eval has returned
	await vm.eval('coroDoLater(wait(0.02); Exception raise("later"))');
	await pause(100);
	assert.equal(count(printed, /Exception: later/g), 1);
	printed = "";

	// Not when something receives it: try, or a coroutine whose handleException is nil
	const quiet = await vm.eval('try(Exception raise("a")); q := coroFor(Exception raise("b")); q handleException := nil; q run; q exception error');
	assert.deepEqual(quiet, { status: 0, output: "==> b\n" });

	// handleException is ordinary code, so it can wait
	const own = await vm.eval('h := coroFor(Exception raise("mine")); h handleException := method(e, wait(0.01); writeln("handled ", e error)); h run; nil');
	assert.deepEqual(own, { status: 0, output: "handled mine\n" });

	// A method JS calls: the exception is thrown in JS, and not printed as well
	await vm.eval('boom := method(Exception raise("to JS")); slowBoom := method(wait(0.02); Exception raise("too late for JS")); nil');
	assert.throws(() => vm.lobby.boom(), /to JS/);
	assert.equal(printed, "");
	// One that waits first: as a plain call the wait is the error, and as
	// an asyncCall the Promise rejects. Neither is printed as well.
	assert.throws(() => vm.lobby.slowBoom(), /can't wait/);
	await assert.rejects(vm.asyncCall(vm.lobby, "slowBoom"), /too late for JS/);
	await pause(100);
	assert.equal(printed, "");
	vm.dispose();
});

test("state persists between evals", async () => {
	await io.eval("counter := 41");
	assert.equal((await io.eval("counter + 1")).output, "==> 42\n");
});

test("lobby slots can be set from JS", async () => {
	io.lobby.greeting = "hello from JS";
	assert.equal((await io.eval("greeting")).output, "==> hello from JS\n");
});

test("messages can be sent from JS", async () => {
	await io.eval("double := method(x, x * 2)");
	assert.equal(io.lobby.double(21), 42);
});

test("Io reaches JS globals", async () => {
	assert.equal((await io.eval("JS Math sqrt(16)")).output, "==> 4\n");
});

test("eval settles after awaiting a JS Promise", async () => {
	assert.deepEqual(await io.eval("JS later(42) await + 1"), { status: 0, output: "==> 43\n" });
	assert.equal((await io.eval('try(JS get("Promise") reject("boom") await) error containsSeq("boom")')).output, "==> true\n");
});

test("evals run in order while one awaits", async () => {
	const first = io.eval("JS later(1) await");
	const second = io.eval("2");
	assert.equal((await first).output, "==> 1\n");
	assert.equal((await second).output, "==> 2\n");
});

test("callback output goes to onOutput, once", async () => {
	await io.eval('"earlier" println');
	const seen = [];
	const off = io.onOutput((text) => seen.push(text));
	await io.eval('JS setTimeout(block("tick" println), 10)');
	await new Promise((resolve) => setTimeout(resolve, 50));
	off();
	assert.deepEqual(seen, ["tick\n"]);
});

// --- Scheduler: Io coroutines inside the JS event loop ---

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

test("wait parks the eval without blocking JS", async () => {
	let ticks = 0;
	const interval = setInterval(() => ticks++, 10);
	const started = Date.now();
	assert.deepEqual(await io.eval('wait(0.15); "waited"'), { status: 0, output: "==> waited\n" });
	clearInterval(interval);
	assert.ok(Date.now() - started >= 140);
	assert.ok(ticks >= 5, `JS timers ran ${ticks} times during the wait`);
});

test("actor messages run and their futures resolve", async () => {
	await io.eval("Counter := Object clone do(n := 0; add := method(x, n = n + x; n))");
	assert.equal((await io.eval("f := Counter futureSend(add(5)); f + 1")).output, "==> 6\n");
	assert.equal((await io.eval("Counter futureSend(add(1)) asString size")).output, "==> 1\n");
});

test("an actor can wait and await while its caller waits on it", async () => {
	await io.eval("Slow := Object clone do(twice := method(n, wait(0.02); JS later(n) await * 2))");
	assert.equal((await io.eval("a := Slow futureSend(twice(5)); b := Slow futureSend(twice(6)); (a + 1) + (b + 1)")).output, "==> 24\n");
});

test("a background coroutine wakes on its timer with no eval running", async () => {
	const seen = [];
	const off = io.onOutput((text) => seen.push(text));
	assert.equal((await io.eval('coroDoLater(wait(0.03); "woke" println); "started"')).output, "==> started\n");
	await sleep(80);
	off();
	assert.deepEqual(seen, ["woke\n"]);
});

test("coroutines await different Promises at the same time", async () => {
	const result = await io.eval(
		"coroDoLater(Lobby slowOne := JS later(1) await); coroDoLater(Lobby fastOne := JS later(2) await); wait(0.06); list(slowOne, fastOne)");
	assert.equal(result.output, "==> list(1, 2)\n");
});

test("a yielding loop shares time with the eval that started it", async () => {
	const result = await io.eval(
		"Lobby spins := 0; Lobby stop := false; coroDoLater(while(stop not, spins = spins + 1; yield)); wait(0.05); stop = true; spins > 10");
	assert.equal(result.output, "==> true\n");
});

test("a message chain sent to a pending Promise applies once", async () => {
	globalThis.laterWords = () => new Promise((resolve) => setTimeout(() => resolve("hello big world"), 5));
	assert.equal((await io.eval('JS laterWords split(" ") size')).output, "==> 3\n");
});

test("code that JS calls and waits for may not wait: the wait is an Io exception", async () => {
	const vm = await Io.load();
	let printed = "";
	vm.onOutput((text) => (printed += text));
	await vm.eval(`
		Lobby slowDone := false
		slowSet := method(wait(0.03); Lobby slowDone := true; 9)
		caught := method(e := try(wait(0.03)); if(e, "caught: " .. e error, "waited"))
		viaTry := method(try(yield) error)
		viaFuture := method(JS later(1) await)
		viaActor := method(f := Object clone futureSend(type); f size)
		blk := block(wait(0.01); 1)
		nil`);

	// It used to return null at the wait and carry on later
	assert.throws(() => vm.lobby.slowSet(), (e) => {
		assert.equal(e.name, "IoError");
		assert.match(e.message, /^can't wait or switch coroutines here: JS called this code and needs its result when the call returns\. Call it with io\.asyncCall, or have it return a Future/);
		// where in the Io code
		assert.match(e.backtrace, /Object wait/);
		assert.match(e.backtrace, /slowSet/);
		return true;
	});
	await sleep(60);
	assert.equal((await vm.eval("slowDone")).output, "==> false\n");

	// Io code can catch it, and carry on without waiting
	assert.match(vm.lobby.caught(), /^caught: can't wait/);
	// Every kind of wait: a yield (here in a try), a JS Promise, an actor's result
	assert.match(vm.lobby.viaTry(), /^can't wait/);
	assert.throws(() => vm.lobby.viaFuture(), /can't wait/);
	assert.throws(() => vm.lobby.viaActor(), /can't wait/);
	// An Io block called as a JS function is under the same rule
	assert.throws(() => vm.lobby.getSlot("blk")(), /can't wait/);

	// The VM is as it was: the same code can wait when called with asyncCall
	assert.equal(await vm.asyncCall(vm.lobby, "slowSet"), 9);
	assert.equal((await vm.eval("slowDone")).output, "==> true\n");
	assert.equal(await vm.asyncCall(vm.lobby, "caught"), "waited");
	assert.equal(await vm.asyncCall(vm.lobby, "viaFuture"), 1);
	assert.equal(await vm.asyncCall(vm.lobby, "viaActor"), 6);
	assert.equal(printed, "");
	vm.dispose();
});

test("a handler that needs to wait queues the work, or returns a Future", async () => {
	const vm = await Io.load();
	let printed = "";
	vm.onOutput((text) => (printed += text));
	await vm.eval(`
		// An object with call: JS calls it like a function, and it queues
		// the work on itself
		Handler := Object clone
		Handler seen := list()
		Handler clicked := method(event, wait(0.02); seen append(event); nil)
		Handler call := method(event, self asyncSend(clicked(event)); nil)

		// A block that returns a Future: JS gets a Promise
		Worker := Object clone
		Worker slow := method(x, wait(0.02); x * 2)
		viaBlock := block(x, Worker futureSend(slow(x)))
		nil`);

	const emitter = new EventEmitter();
	emitter.on("click", vm.lobby.getSlot("Handler"));
	emitter.emit("click", "a");
	emitter.emit("click", "b");
	await sleep(120);
	assert.equal((await vm.eval("Handler seen")).output, '==> list("a", "b")\n');

	const promise = vm.lobby.getSlot("viaBlock")(21);
	assert.ok(promise instanceof Promise);
	assert.equal(await promise, 42);

	// From a timer, as a JS callback
	await vm.eval('JS setTimeout(block(Handler call("timer")), 5); nil');
	await sleep(80);
	assert.equal((await vm.eval("Handler seen last")).output, "==> timer\n");
	assert.equal(printed, "");
	vm.dispose();
});

test("an error in a background coroutine goes to onOutput", async () => {
	const seen = [];
	const off = io.onOutput((text) => seen.push(text));
	await io.eval("coroDoLater(1 nope); nil");
	await sleep(20);
	off();
	assert.match(seen.join(""), /does not respond to 'nope'/);
});

test("waiting inside a synchronous JS callback is an error, not a hang", async () => {
	globalThis.mapThree = (f) => [1, 2, 3].map(f);
	assert.equal((await io.eval("JS mapThree(block(x, x * 2))")).output, "==> list(2, 4, 6)\n");
	const { status, output } = await io.eval("JS mapThree(block(x, wait(0.01); x))");
	assert.equal(status, 1);
	assert.match(output, /can't wait or switch coroutines here/);
	assert.equal((await io.eval('wait(0.01); "fine"')).output, "==> fine\n");
});

test("an Io closure handed to JS keeps its variables", async () => {
	globalThis.keep = (f) => { globalThis.kept = f; };
	await io.eval("Lobby makeAdder := method(x, block(y, x + y)); JS keep(makeAdder(5)); nil");
	// Method calls reuse recycled locals objects; the block's scope must not be one
	await io.eval("churn := method(a, b, a); 20 repeat(churn(1, 2)); nil");
	assert.equal(globalThis.kept(3), 8);
});

test("settled Promises give back their handles", async () => {
	// More Promises than the Io-side handle table starts with (1024 slots)
	for (let i = 0; i < 1300; i++) {
		const { output } = await io.eval('JS get("Promise") resolve(' + i + ") await");
		if (output !== `==> ${i}\n`) assert.fail(`await ${i} gave ${JSON.stringify(output)}`);
	}
	const before = io.handles.map.size;
	await io.eval("Collector collect");
	assert.ok(io.handles.map.size < before, "collected Futures release their JS Promise handles");
});

test("code run by evalArgAt, perform, do, lexicalDo, interpolate, init, repeat and Sequence foreach can wait", async () => {
	// Each of these used to run its code in a nested C eval loop, where a
	// coroutine switch raises "can't wait or switch coroutines here".
	const cases = [
		["list(1, 2, 3) map(x, wait(0.001); x * 2)", "list(2, 4, 6)"],
		['m := Map clone atPut("a", 1); m select(k, v, wait(0.001); true) size', "1"],
		["f := method(call evalArgAt(0)); f(wait(0.001); 3)", "3"],
		['B := Object clone do(m := method(a, wait(0.001); a)); B perform("m", 6)', "6"],
		['B performWithArgList("m", list(9))', "9"],
		["A := Object clone do(init := method(wait(0.001); self v := 7; 99)); A clone v", "7"],
		["o := Object clone; (o do(wait(0.001); x := 12)) x", "12"],
		["n := 0; Object clone do(a := 1) foreachSlot(k, v, wait(0.001); n = n + 1); n", "1"],
		["w := Object clone do(work := method(wait(0.001); 21)); list(1, 2) map(x, w futureSend(work) + x)", "list(22, 23)"],
		["n := 0; 3 repeat(wait(0.001); n = n + 1); n", "3"],
		["n := 0; 3 repeat(i, wait(0.001); n = n + i); n", "3"],
		["list(1, 5, 7, 2) select(v, wait(0.001); v > 3)", "list(5, 7)"],
		["list(1, 5, 7, 2) selectInPlace(i, v, wait(0.001); i > 1)", "list(7, 2)"],
		['r := list(); "abc" foreach(i, c, wait(0.001); r append(c)); r', "list(97, 98, 99)"],
		["o := Object clone; k := 4; (o lexicalDo(wait(0.001); x := k * 2)) x", "8"],
		["o protos size", "1"],
		['"a #{wait(0.001); 1} b #{wait(0.001); 2}" interpolate', "a 1 b 2"],
		['s := "n=#{wait(0.001); 5}" asMutable; s interpolateInPlace; s', "n=5"],
		['list("ccc", "a", "bb") sortInPlace(wait(0.001); size)', 'list("a", "bb", "ccc")'],
		// list(...) was an Io method that evaluated its arguments in a nested eval
		["list(wait(0.001); 1, w futureSend(work) + 1, 3)", "list(1, 22, 3)"],
		["list(list(wait(0.001); 4), 5)", "list(list(4), 5)"],
	];
	for (const [code, expected] of cases) {
		const { output } = await io.eval(code);
		assert.equal(output, `==> ${expected}\n`, code);
	}
});

test("the Io-side handle table grows past its first 1024 slots", async () => {
	// 3000 Promises pending at once, each holding an Io-side handle until it settles
	globalThis.laterIndex = (i) => new Promise((resolve) => setTimeout(() => resolve(i), 5));
	const { output } = await io.eval(
		"futures := list(); 3000 repeat(i, futures append(JS laterIndex(i))); sum := 0; futures foreach(f, sum = sum + f await); sum");
	assert.equal(output, `==> ${(2999 * 3000) / 2}\n`);
	// and 3000 Io objects held by JS at once
	const held = [];
	globalThis.hold = (o) => { held.push(o); };
	await io.eval("3000 repeat(i, o := Object clone; o index := i; JS hold(o)); nil");
	assert.equal(held.length, 3000);
	assert.equal(held[0].index(), 0);
	assert.equal(held[2999].index(), 2999);
	held.length = 0;
});

test("a Promise can be used again after a collection", async () => {
	const result = await io.eval(
		"p := JS later(7); p then(block(v, Lobby thenA := v)); Collector collect; p then(block(v, Lobby thenB := v)); wait(0.06); list(thenA, thenB)");
	assert.equal(result.output, "==> list(7, 7)\n");
});

test("ticks, evals and JS calls leave nothing behind", async () => {
	const coroutines = async () => Number((await io.eval(
		'Collector collect; n := 0; Collector allObjects foreach(o, if(getSlot("o") type == "Coroutine", n = n + 1)); n')).output.slice(4));
	await io.eval("Lobby twice := method(x, x * 2)");
	const lobby = io.lobby;
	const start = await coroutines();
	for (let i = 0; i < 2000; i++) io.pump();
	for (let i = 0; i < 500; i++) await io.eval("1 + 1");
	for (let i = 0; i < 2000; i++) lobby.twice(i);
	const end = await coroutines();
	assert.ok(end - start < 20, `coroutine objects grew from ${start} to ${end}`);
});

test("an eval nothing can wake fails instead of hanging", async () => {
	const { status, output } = await io.eval('Coroutine currentCoroutine pause; "never"');
	assert.equal(status, 1);
	assert.match(output, /nothing left to resume/);
	assert.equal((await io.eval("1 + 1")).output, "==> 2\n");
});

// Run code, interrupt it after ms, and return the eval's result.
async function stopAfter(vm, code, ms = 30) {
	const pending = vm.eval(code);
	let interrupted;
	setTimeout(() => (interrupted = vm.interrupt()), ms);
	const result = await pending;
	assert.equal(interrupted, true, code);
	return result;
}

test("interrupt stops an eval that is waiting", async () => {
	globalThis.never = new Promise(() => {});
	for (const code of ["wait(60)", "JS never await", 'e := try(wait(60)); "caught" println', 'loop(try(JS never await))']) {
		const { status, output } = await stopAfter(io, code);
		assert.equal(status, 1, code);
		assert.match(output, /Exception: interrupted/, code);
		assert.doesNotMatch(output, /caught/, code);
	}
	assert.equal(io.interrupt(), false);
	assert.equal((await io.eval("1 + 1")).output, "==> 2\n");
	// The interrupted evals left nothing behind that looks like pending work
	const { output } = await io.eval('Coroutine currentCoroutine pause; "never"');
	assert.match(output, /nothing left to resume/);
});

test("with a time slice, long-running code gives JS a turn and can be interrupted", async () => {
	const vm = await Io.load({ timeSlice: 10 });
	for (const code of ["loop(nil)", "i := 0; loop(i = i + 1)", "for(j, 1, 1e12, nil)", "while(true, list(1, 2, 3) map(x, x * 2))",
		"loop(try(loop(nil)))", "f := method(f); f"]) {
		const { status, output } = await stopAfter(vm, code);
		assert.equal(status, 1, code);
		assert.match(output, /Exception: interrupted/, code);
	}
	assert.equal((await vm.eval("i > 1000")).output, "==> true\n");

	// Code that is sliced gives the same results as code that isn't
	let turns = 0;
	const counting = setInterval(() => turns++, 1);
	assert.equal((await vm.eval("n := 0; for(k, 1, 600000, n = n + k); n")).output, "==> 180000300000\n");
	assert.equal((await vm.eval("c := 0; for(k, 1, 30000000, nil); k")).output, "==> 30000000\n");
	assert.equal((await vm.eval("c := 0; 30000000 repeat(nil); 200000 repeat(c = c + 1); c")).output, "==> 200000\n");
	assert.equal((await vm.eval("e := try(n := 0; for(k, 1, 300000, n = n + 1)); list(e, n)")).output, "==> list(nil, 300000)\n");
	assert.equal((await vm.eval('a := coroDoLater(x := 0; 300000 repeat(x = x + 1)); y := 0; 300000 repeat(y = y + 1); yield; y')).output, "==> 300000\n");
	clearInterval(counting);
	assert.ok(turns > 3, `JS got ${turns} turns`);

	// A JS call into Io still runs to completion: JS is waiting for its result
	await vm.eval("count := method(n := 0; 600000 repeat(n = n + 1); n)");
	assert.equal(vm.lobby.count(), 600000);
	vm.dispose();
});

const EXITED = (code) => new RegExp(`the Io VM has exited \\(System exit, code ${code}\\)`);

test("System exit ends the VM: that eval and later ones fail, none hang", async () => {
	const vm = await Io.load();
	assert.equal(vm.exitCode, null);
	await vm.eval("answer := method(42)");

	const first = await vm.eval('"before" println; System exit(3); "after" println');
	assert.equal(first.status, 1);
	assert.match(first.output, /^before\n/);
	assert.doesNotMatch(first.output, /after/);
	assert.match(first.output, EXITED(3));
	assert.equal(vm.exitCode, 3);

	const later = await vm.eval("1 + 1");
	assert.equal(later.status, -1);
	assert.match(later.output, EXITED(3));
	assert.doesNotMatch(later.output, /==> 2/);
	assert.throws(() => vm.lobby.answer(), /the Io VM has exited/);
	vm.dispose();
	assert.equal(vm.exitCode, null);
});

test("System exit in a background coroutine ends an eval that is waiting", async () => {
	const vm = await Io.load();
	const started = Date.now();
	const { status, output } = await vm.eval('coroDoLater(wait(0.05); System exit(7)); wait(30); "finished"');
	assert.equal(status, 1);
	assert.match(output, EXITED(7));
	assert.ok(Date.now() - started < 5000, "the eval did not wait out its 30 seconds");
	assert.equal(vm.exitCode, 7);
	vm.dispose();
});

test("System exit from a JS call into Io ends an eval that is waiting", async () => {
	const vm = await Io.load();
	await vm.eval("quit := method(System exit(2))");
	const pending = vm.eval('wait(30); "finished"');
	await new Promise((resolve) => setTimeout(resolve, 20));
	vm.lobby.quit();
	const { status, output } = await pending;
	assert.equal(status, 1);
	assert.match(output, EXITED(2));
	assert.equal(vm.exitCode, 2);
	vm.dispose();
});

test("background code that never waits is reported, and stopped only when asked", async (t) => {
	const vm = await Io.load({ timeSlice: 10 });
	// If an assertion fails, the loops below would keep Node running
	t.after(() => vm.dispose());
	const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
	const num = async (name) => Number((await vm.eval(name)).output.replace("==> ", ""));
	let printed = "";
	vm.onOutput((text) => (printed += text));
	const reports = [];
	vm.onBackgroundBusy((busy) => reports.push(busy));

	// Background code that waits or yields is not busy, however long it runs
	await vm.eval("ticks := 0; coroDoLater(loop(wait(0.005); ticks = ticks + 1))");
	await vm.eval("spins := 0; coroDoLater(loop(yield; spins = spins + 1))");
	await vm.eval("bursts := 0; coroDoLater(loop(2000 repeat(nil); bursts = bursts + 1; wait(0.002)))");
	await sleep(200);
	assert.equal(vm.backgroundBusy, 0);
	assert.equal(vm.interruptBackground(), false);
	// A long eval isn't background code
	assert.equal((await vm.eval("n := 0; 600000 repeat(n = n + 1); n")).output, "==> 600000\n");
	assert.equal(vm.backgroundBusy, 0);
	assert.deepEqual(reports, []);

	// One that never waits is, and is left running until JS says otherwise
	await vm.eval("hog := 0; caught := 0; coroDoLater(loop(try(loop(hog = hog + 1)); caught = caught + 1))");
	await sleep(1300);
	assert.ok(vm.backgroundBusy >= 1000, `busy for ${vm.backgroundBusy} ms`);
	assert.deepEqual(reports, [true]);
	assert.ok(await num("hog") > 1000);
	assert.equal(printed, "");

	// interrupt() is for the eval, and leaves the background code alone
	const { output } = await stopAfter(vm, "loop(nil)");
	assert.match(output, /Exception: interrupted/);
	const before = await num("hog");
	await sleep(50);
	assert.ok(await num("hog") > before);

	// interruptBackground() stops it, through its try, and nothing else:
	// not the eval in progress, not the coroutines that wait or yield
	const pending = vm.eval('m := 0; 3000000 repeat(m = m + 1); "eval done"');
	assert.equal(vm.interruptBackground(), true);
	// Its error lands in the output of the eval running at the time (as
	// anything background code prints during an eval does)
	const done = await pending;
	assert.equal(done.status, 0);
	assert.match(done.output, /Exception: interrupted/);
	assert.equal(await num("m"), 3000000);
	assert.equal(printed, "");
	await sleep(50);
	const [hog, ticks, spins, bursts] = [await num("hog"), await num("ticks"), await num("spins"), await num("bursts")];
	await sleep(600);
	assert.equal(await num("hog"), hog);
	assert.equal(await num("caught"), 0);
	assert.ok(await num("ticks") > ticks);
	assert.ok(await num("spins") > spins);
	assert.ok(await num("bursts") > bursts);
	assert.equal(vm.backgroundBusy, 0);
	assert.deepEqual(reports, [true, false]);
	assert.equal(vm.interruptBackground(), false);
	vm.dispose();
});

test("a time slice never ends partway through a wait, an actor send or an await", async (t) => {
	// Io code counts on nothing else running between two waits. A time
	// slice parks a coroutine anywhere, except in the VM's own bookkeeping
	// for coroutines, Futures and actors (Block setNoSlice). With a slice
	// this short, every check the VM makes (one each 1024 steps) parks
	// whatever is running, and the padding moves that point through every
	// step of the code after it. Cut partway, a wait slept for good or
	// raised from inside the timer list, an actor slept with a message in
	// its queue, and a proxy never became its result.
	//
	// Each worker is an object of its own, so its method's locals are its
	// own, and what they share is changed with one message (List append):
	// code that is not marked can be parked between any two messages.
	globalThis.soon = (v) => new Promise((resolve) => setTimeout(() => resolve(v), 1));
	globalThis.already = (v) => Promise.resolve(v);
	const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
	const scenario = async (name, setup, doneExpr, expected) => {
		const vm = await Io.load({ timeSlice: 0.0001 });
		t.after(() => vm.dispose());
		let printed = "";
		vm.onOutput((text) => (printed += text));
		assert.deepEqual(await vm.eval(setup), { status: 0, output: "" }, name);
		let got = "";
		for (const start = Date.now(); Date.now() - start < 10000; await sleep(10)) {
			got = (await vm.eval(doneExpr)).output;
			if (got === expected) break;
		}
		assert.equal(printed, "", name);
		assert.equal(got, expected, name);
		vm.dispose();
	};

	await scenario("timers", `
		done := list()
		W := Object clone do(
			run := method(
				for(j, 1, 150, ((pad + j * 7) % 1024) repeat(nil); wait(0.0005))
				done append(pad)
			)
		)
		for(i, 0, 11, w := W clone; w pad := i * 97 + 3; w coroDoLater(run))
		nil`, "done size", "==> 12\n");

	await scenario("actors", `
		A := Object clone do(seen := list(); note := method(k, seen append(k); k))
		B := Object clone do(echo := method(v, v))
		done := list()
		W := Object clone do(
			run := method(
				mine := 0
				30 repeat(
					pad repeat(nil)
					x := A futureSend(note(1))
					pad repeat(nil)
					y := B futureSend(echo(2))
					mine = mine + (y + 0) + (x + 0)
				)
				done append(mine)
			)
		)
		for(i, 0, 9, w := W clone; w pad := i * 131 + 7; w coroDoLater(run))
		nil`, "list(done size, done sum, A seen size)", "==> list(10, 900, 300)\n");

	await scenario("await", `
		done := list()
		W := Object clone do(
			run := method(
				mine := 0
				for(j, 1, 60,
					((pad + j * 7) % 1024) repeat(nil)
					mine = mine + (JS soon(1) await)
					((pad + j * 13) % 1024) repeat(nil)
					mine = mine + (JS already(1) await)
				)
				done append(mine)
			)
		)
		for(i, 0, 9, w := W clone; w pad := i * 113 + 5; w coroDoLater(run))
		nil`, "list(done size, done sum)", "==> list(10, 1200)\n");

	await scenario("yield, coroDo and wait", `
		done := list(); inner := list()
		W := Object clone do(
			run := method(
				for(j, 1, 80,
					((pad + j * 7) % 1024) repeat(nil); yield
					coroDo(inner append(1))
					((pad + j * 13) % 1024) repeat(nil); wait(0.0005)
				)
				done append(pad)
			)
		)
		for(i, 0, 9, w := W clone; w pad := i * 89 + 11; w coroDoLater(run))
		nil`, "list(done size, inner size)", "==> list(10, 800)\n");
});

test("Io can end a coroutine's wait on a JS Promise", async (t) => {
	const vm = await Io.load();
	t.after(() => vm.dispose());
	globalThis.never = () => new Promise(() => {});
	let printed = "";
	vm.onOutput((text) => (printed += text));
	await vm.eval(`
		W := Object clone do(
			log := list()
			p := JS never
			run := method(
				e := try(self getSlot("p") await)
				log append(if(e, e error, "no exception"))
				wait(0.01)
				log append("carried on")
			)
		)
		c := W coroDoLater(run)
		nil`);
	// Parked on the Promise, which will never settle. (The yield lets the
	// coroutine get that far: asked for waiters before then, the Promise's
	// stand-in in Io would wait for a value to send the message on to.)
	assert.equal((await vm.eval('yield; list(W log size, Scheduler hostAwaiters size, W getSlot("p") waiters size)')).output, "==> list(0, 1, 1)\n");
	// The exception is raised at the await. The coroutine catches it and
	// carries on, and nothing is left saying it still waits on the Promise.
	await vm.eval('c endWaitWith(Exception clone setError("stop awaiting")); nil');
	await new Promise((resolve) => setTimeout(resolve, 50));
	assert.equal((await vm.eval('list(W log, Scheduler hostAwaiters size, W getSlot("p") waiters size, c waitingFuture isNil, c isFinished)')).output,
		'==> list(list("stop awaiting", "carried on"), 0, 0, true, true)\n');
	assert.equal(printed, "");
});

test("cancel() on the Promise from asyncCall ends that call and nothing else", async (t) => {
	const vm = await Io.load();
	t.after(() => vm.dispose());
	const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
	globalThis.never = () => new Promise(() => {});
	let printed = "";
	vm.onOutput((text) => (printed += text));
	await vm.eval(`
		Svc := Object clone do(
			log := list()
			slow := method(n, log append("start " .. n); wait(10); log append("end " .. n); n)
			quick := method(n, log append("quick " .. n); n)
			stubborn := method(
				e := try(JS never await)
				log append("caught " .. e type)
				"returned anyway"
			)
		)
		nil`);
	const Svc = vm.lobby.Svc();
	const log = async () => (await vm.eval("Svc log")).output;
	const cancelled = (name) => (e) => {
		assert.equal(e.name, "IoError");
		assert.equal(e.message, `Future cancelled: '${name}' was cancelled before it finished.`);
		assert.equal(e.ioError.type(), "Cancelled");
		return true;
	};

	// A call that is running, parked on a timer. Io raises the exception at
	// the wait, and the Promise rejects when the code has ended.
	const running = vm.asyncCall(Svc, "slow", 1);
	const next = vm.asyncCall(Svc, "quick", 2);
	await sleep(20);
	assert.equal(await log(), '==> list("start 1")\n');
	assert.equal(running.cancel(), running);
	await assert.rejects(running, cancelled("slow"));
	// The object takes its next call
	assert.equal(await next, 2);
	assert.equal(await log(), '==> list("start 1", "quick 2")\n');

	// A call that has not started never runs, and rejects at once
	await vm.eval("Svc log removeAll; nil");
	const first = vm.asyncCall(Svc, "slow", 3);
	const queued = vm.asyncCall(Svc, "quick", 4);
	const last = vm.asyncCall(Svc, "quick", 5);
	queued.cancel();
	await assert.rejects(queued, cancelled("quick"));
	first.cancel();
	await assert.rejects(first, cancelled("slow"));
	assert.equal(await last, 5);
	assert.equal(await log(), '==> list("start 3", "quick 5")\n');

	// Code that catches the exception and returns has still been cancelled.
	// Here it was waiting on a JS Promise.
	await vm.eval("Svc log removeAll; nil");
	const stubborn = vm.asyncCall(Svc, "stubborn");
	await sleep(20);
	stubborn.cancel();
	await assert.rejects(stubborn, cancelled("stubborn"));
	assert.equal(await log(), '==> list("caught Cancelled")\n');

	// Once settled, cancel does nothing
	const done = vm.asyncCall(Svc, "quick", 6);
	assert.equal(await done, 6);
	assert.equal(done.cancel(), done);
	assert.equal(await done, 6);
	assert.equal(stubborn.cancel(), stubborn);

	// A Promise for a Future that Io handed over (futureSend's proxy) has
	// cancel too
	await vm.eval("startSlow := method(Svc futureSend(slow(7))); nil");
	const handed = vm.lobby.startSlow();
	assert.ok(handed instanceof Promise);
	await sleep(20);
	handed.cancel();
	await assert.rejects(handed, cancelled("slow"));

	assert.equal(printed, "");
	assert.equal((await vm.eval("list(Scheduler timers size, Scheduler hostAwaiters size)")).output, "==> list(0, 0)\n");
});

test("timeout(ms) on the Promise from asyncCall cancels it when the time is up", async (t) => {
	const vm = await Io.load();
	t.after(() => vm.dispose());
	let printed = "";
	vm.onOutput((text) => (printed += text));
	await vm.eval(`
		Svc := Object clone do(
			log := list()
			slow := method(e := try(wait(10)); log append(if(e, e type, "no exception")); if(e, e pass); 1)
			quick := method(n, n)
		)
		nil`);
	const Svc = vm.lobby.Svc();

	const slow = vm.asyncCall(Svc, "slow");
	assert.equal(slow.timeout(30), slow);
	const started = Date.now();
	await assert.rejects(slow, (e) => {
		assert.equal(e.name, "IoError");
		assert.equal(e.message, "Future timeout: 'slow' did not finish within 0.03 seconds.");
		// A timeout is a cancel
		assert.equal(e.ioError.type(), "Timeout");
		assert.equal(e.ioError.isKindOf(vm.lobby.Future().Cancelled()), true);
		return true;
	});
	assert.ok(Date.now() - started < 2000);
	// The Io code was told, where it waited
	assert.equal((await vm.eval("Svc log")).output, '==> list("Timeout")\n');

	// One that finishes in time resolves, and its timer does not outlive it
	const quick = vm.asyncCall(Svc, "quick", 5).timeout(60000);
	assert.equal(await quick, 5);
	assert.equal((await vm.eval("Scheduler timers size")).output, "==> 0\n");

	// The time counts the wait in the object's queue
	const holder = vm.asyncCall(Svc, "slow");
	const behind = vm.asyncCall(Svc, "quick", 6).timeout(20);
	await assert.rejects(behind, { message: "Future timeout: 'quick' did not finish within 0.02 seconds." });
	holder.cancel();
	await assert.rejects(holder, /Future cancelled/);

	assert.throws(() => vm.asyncCall(Svc, "quick", 7).timeout(-1), TypeError);
	assert.throws(() => vm.asyncCall(Svc, "quick", 8).timeout("soon"), TypeError);
	assert.equal(printed, "");
});

test("Io can cancel or time out its wait on a JS Promise", async (t) => {
	const vm = await Io.load();
	t.after(() => vm.dispose());
	const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
	globalThis.never = () => new Promise(() => {});
	globalThis.gate = () => new Promise((resolve) => (globalThis.openGate = resolve));
	let printed = "";
	vm.onOutput((text) => (printed += text));

	// A timeout: the exception is raised at the await
	assert.equal((await vm.eval('e := try(JS never timeout(0.03) await); list(e type, e error)')).output,
		'==> list("Timeout", "Future timeout: the JS Promise did not finish within 0.03 seconds.")\n');
	// In time: the value, and no timer left behind
	assert.equal((await vm.eval("JS later(5) timeout(60) await")).output, "==> 5\n");
	await sleep(20);
	assert.equal((await vm.eval("Scheduler timers size")).output, "==> 0\n");

	// A cancel from another coroutine: every coroutine in await gets it
	await vm.eval(`
		W := Object clone do(
			got := list()
			p := JS gate
			run := method(e := try(self getSlot("p") await); got append(if(e, e type, "no exception")))
		)
		W coroDoLater(run); W coroDoLater(run)
		nil`);
	assert.equal((await vm.eval('yield; W getSlot("p") cancel; yield; yield; list(W got, W getSlot("p") state)')).output,
		'==> list(list("Cancelled", "Cancelled"), "rejected")\n');
	// The JS work was not told and carries on. Its result is not used: the
	// Future stays cancelled, and a later await raises the same exception.
	globalThis.openGate("late");
	await sleep(20);
	assert.equal((await vm.eval('e := try(W getSlot("p") await); list(e type, W getSlot("p") state, Scheduler hostAwaiters size)')).output,
		'==> list("Cancelled", "rejected", 0)\n');
	assert.equal(printed, "");
});

test("the comparison block of a sort can wait", async (t) => {
	const vm = await Io.load({ timeSlice: 10 });
	t.after(() => vm.dispose());
	// On JS Promises, from an eval
	assert.equal((await vm.eval("list(3, 1, 2) sortBy(block(a, b, (JS later(a) await) < (JS later(b) await)))")).output, "==> list(1, 2, 3)\n");
	// From a call, with a wait, and in place
	await vm.eval(`
		Shelf := Object clone do(
			items := list(5, 3, 9, 1, 4)
			tidy := method(items sortInPlaceBy(block(a, b, wait(0.001); a > b)); items)
		)
		nil`);
	assert.deepEqual(await vm.asyncCall(vm.lobby.Shelf(), "tidy"), [9, 5, 4, 3, 1]);
	// A plain call from JS still may not wait, in a sort's block as anywhere
	await vm.eval('lazySort := method(list(2, 1) sortBy(block(a, b, wait(0.001); a < b)))');
	assert.throws(() => vm.lobby.lazySort(), /can't wait or switch coroutines here/);
	// A long sort gives JS a turn like any other long-running code
	let turns = 0;
	const timer = setInterval(() => turns++, 5);
	const big = await vm.eval("l := list(); 20000 repeat(i, l append((i * 7919) % 20011)); s := l sortBy(block(a, b, a < b)); list(s first, s last, s size)");
	clearInterval(timer);
	assert.equal(big.output, "==> list(0, 20010, 20000)\n");
	assert.ok(turns >= 1, `JS had ${turns} turns during the sort`);
});

test("eval's onOutput receives output as it is printed", async () => {
	const collect = async (vm, code) => {
		const pieces = [];
		const result = await vm.eval(code, { onOutput: (text) => pieces.push(text) });
		assert.equal(pieces.join(""), result.output, code);
		return { pieces, ...result };
	};
	assert.deepEqual((await collect(io, "1 + 1")).pieces, ["==> 2\n"]);
	assert.deepEqual((await collect(io, '"a" println; "b" println')).pieces, ["a\nb\n"]);
	assert.deepEqual((await collect(io, "nil")).pieces, []);

	// An eval that waits delivers what it printed before each wait
	const waited = await collect(io, '"one" println; wait(0.03); "two" println; wait(0.03); "é three" println');
	assert.deepEqual(waited.pieces, ["one\n", "two\n", "é three\n"]);

	// The error arrives as the last piece
	const failed = await collect(io, '"before" println; wait(0.02); 1 foo');
	assert.equal(failed.status, 1);
	assert.equal(failed.pieces[0], "before\n");
	assert.match(failed.pieces.at(-1), /does not respond to 'foo'/);

	// A sliced eval that never waits delivers output while it runs
	const vm = await Io.load({ timeSlice: 5 });
	let early = 0;
	const pending = vm.eval('200 repeat(i, i println; n := 0; 2000 repeat(n = n + 1))', { onOutput: () => early++ });
	const { status, output } = await pending;
	assert.equal(status, 0);
	assert.equal(output.split("\n").length, 201);
	assert.ok(early > 2, `output came in ${early} pieces`);
	vm.dispose();

	// The next eval without onOutput is unaffected
	assert.deepEqual(await io.eval('"x" println'), { status: 0, output: "x\n" });
});

test("VMs are independent", async () => {
	const other = await Io.load({ wasm: await readFile(new URL("../io_browser.wasm", import.meta.url)) });
	await other.eval("onlyHere := 1");
	assert.equal((await io.eval("onlyHere")).status, 1);
	assert.equal((await other.eval("onlyHere")).output, "==> 1\n");
	other.dispose();
});

test("dispose settles a pending await", async () => {
	const vm = await Io.load();
	const pending = vm.eval("JS later(1) await");
	await new Promise((resolve) => setTimeout(resolve, 0));
	vm.dispose();
	assert.deepEqual(await pending, { status: -1, output: "Io VM disposed" });
	await assert.rejects(vm.eval("1"), /not loaded/);
});

// --- The bridge: sizes, text, errors ---

test("values of any size cross the bridge, both ways", async () => {
	const vm = await Io.load();
	await vm.eval('big := "x" repeated(200000); echo := method(v, v); sizeOf := method(v, v size)');
	// out of Io: this read as null while the bridge buffer was 64 KiB
	const big = vm.lobby.getSlot("big");
	assert.equal(typeof big, "string");
	assert.equal(big.length, 200000);
	// into Io: this threw a bare RangeError
	assert.equal(vm.lobby.sizeOf("y".repeat(300000)), 300000);
	const numbers = Array.from({ length: 50000 }, (_, i) => i);
	assert.deepEqual(vm.lobby.echo(numbers), numbers);
	const bytes = new Uint8Array(3 * 1024 * 1024).fill(7);
	assert.equal(vm.lobby.sizeOf(bytes), bytes.length);
	// the buffer a large value needed is given back at the next value
	assert.equal(vm.lobby.echo("small"), "small");
	assert.ok(vm.wasm.exports.io_get_bridge_buf_size() <= 1024 * 1024);
	// and source code is not limited to 64 KiB either
	assert.deepEqual(await vm.eval(`long := "${"a".repeat(70000)}"; long size`), { status: 0, output: "==> 70000\n" });
	vm.dispose();
});

test("text with characters outside ASCII crosses as text", async () => {
	const vm = await Io.load();
	await vm.eval('lit := "héllo 世界"; face := "😀 ok"; keyed := Map clone atPut("clé", 1); echo := method(v, v)');
	// Io holds such literals wide (UCS-2 or UCS-4); their raw bytes used to be sent
	assert.equal(vm.lobby.getSlot("lit"), "héllo 世界");
	assert.equal(vm.lobby.getSlot("face"), "😀 ok");
	assert.deepEqual([...vm.lobby.getSlot("keyed").keys()], ["clé"]);
	// a string from JS is the same Io value as the literal
	vm.lobby.fromJs = "héllo 世界";
	assert.equal((await vm.eval('list(fromJs == lit, fromJs size, fromJs encoding)')).output, '==> list(true, 8, "ucs4")\n');
	vm.lobby.plain = "plain";
	assert.equal((await vm.eval('list(plain == "plain", plain encoding)')).output, '==> list(true, "ascii")\n');
	// including a zero character, where the VM's own converters stop
	for (const s of ["", "a", "é", "日本語", "😀", "mixed é 日 😀 end", "é".repeat(5000), "a\u0000b", "é\u0000b", "日\u0000😀"]) {
		assert.equal(vm.lobby.echo(s), s);
	}
	// and size counts characters on both sides
	assert.equal((await vm.eval('list("é" size, "日本語" size, "😀" size)')).output, "==> list(1, 3, 1)\n");
	await vm.eval("sizeOf := method(v, v size)");
	assert.deepEqual(["é", "日本語", "😀", "é\u0000b"].map((s) => vm.lobby.sizeOf(s)), [1, 3, 1, 3]);
	// in an error message, a slot name and a method name too
	await vm.eval('fail := method(Exception raise("échec 日本")); naïve := 7; thé := method(x, x .. "!")');
	assert.throws(() => vm.lobby.fail(), { message: "échec 日本" });
	assert.equal(vm.lobby.getSlot("naïve"), 7);
	assert.equal(vm.lobby["thé"]("ça"), "ça!");
	assert.equal((await vm.eval('JS get("String") call("é") .. "!"')).output, "==> é!\n");
	globalThis.rejected = () => Promise.reject(new Error("échec 日本"));
	assert.equal((await vm.eval("e := try(JS rejected await); e error")).output, "==> Future rejected: échec 日本\n");
	delete globalThis.rejected;
	// and as the result an eval shows, which was the string's raw bytes
	assert.equal((await vm.eval('"héllo 世界"')).output, "==> héllo 世界\n");
	assert.equal((await vm.eval('list("é", "世")')).output, '==> list("é", "世")\n');
	vm.dispose();
});

test("an Io object handed back to Io is that object", async () => {
	const vm = await Io.load();
	await vm.eval('Thing := Object clone do(name := "thing"); same := method(x, getSlot("x") == Thing); keep := nil');
	const thing = vm.lobby.getSlot("Thing");
	assert.equal(vm.lobby.same(thing), true);
	vm.lobby.keep = thing;
	assert.equal((await vm.eval("keep == Thing")).output, "==> true\n");
	assert.deepEqual((await vm.eval("list(keep) first name")).output, "==> thing\n");
	// inside a container as well
	await vm.eval('firstIs := method(l, l first == Thing)');
	assert.equal(vm.lobby.firstIs([thing, 1]), true);
	// a proxy is not a thenable, so a Promise can resolve to one
	assert.equal(thing.then, undefined);
	assert.equal((await Promise.resolve(thing)).name(), "thing");
	// one from another VM is an opaque JS object there
	const other = await Io.load();
	await other.eval('kind := method(x, getSlot("x") type)');
	assert.equal(other.lobby.kind(thing), "JSObject");
	other.dispose();
	vm.dispose();
});

test("a JS call's result survives the VM's memory growing during the call", async () => {
	const vm = await Io.load();
	await vm.eval("grow := method(self held := Sequence clone setSize(40 * 1024 * 1024); nil)");
	globalThis.growThenAnswer = (answer) => { vm.lobby.grow(); return answer; };
	const before = vm.memory.buffer.byteLength;
	assert.equal((await vm.eval('JS growThenAnswer("after")')).output, "==> after\n");
	assert.ok(vm.memory.buffer.byteLength > before);
	await vm.eval("grow := method(self held2 := Sequence clone setSize(90 * 1024 * 1024); nil)");
	assert.equal((await vm.eval("JS growThenAnswer(true)")).output, "==> true\n");
	delete globalThis.growThenAnswer;
	vm.dispose();
});

test("an Io exception reaches JS as an IoError with its backtrace", async () => {
	const vm = await Io.load();
	await vm.eval('inner := method(Exception raise("boom")); outer := method(r := inner; r)');
	let caught;
	try { vm.lobby.outer(); } catch (e) { caught = e; }
	assert.ok(caught instanceof IoError);
	assert.ok(caught instanceof Error);
	assert.equal(caught.name, "IoError");
	assert.equal(caught.message, "boom");
	assert.equal(caught.ioError.error(), "boom");
	// what an eval prints for the same failure
	assert.match(caught.backtrace, /Exception: boom\n\s+---------\n(.*\n)*\s+Object inner .*\n\s+Object outer /);
	assert.doesNotMatch(caught.backtrace, /hostCall|hostEval/);

	// a message of any length: 100,000 characters used to overrun the buffer
	await vm.eval('longFail := method(Exception raise("e" repeated(100000)))');
	assert.throws(() => vm.lobby.longFail(), (e) => e instanceof IoError && e.message.length === 100000);
	assert.equal((await vm.eval("1 + 1")).output, "==> 2\n");

	// a result that can't be sent is an error, where it used to read as null
	await vm.eval("cyc := method(l := list(1); l append(l); l)");
	assert.throws(() => vm.lobby.cyc(), /result can't be sent to JS: cyclic structure/);
	// and so is an argument, with nothing left registered
	const loop = [{}];
	loop.push(loop);
	const held = vm.handles.map.size;
	assert.throws(() => vm.lobby.cyc(loop), /cyclic structure/);
	assert.equal(vm.handles.map.size, held);
	vm.dispose();
});

test("a JS error reaches Io with its message, from every kind of call", async () => {
	const vm = await Io.load();
	globalThis.thrower = {
		get bad() { throw new Error("getter said no"); },
		set locked(v) { throw new Error("setter said no"); },
		fail() { throw new TypeError("method said no"); },
	};
	globalThis.failingFunction = () => { throw new Error("function said no"); };
	const error = async (code) => (await vm.eval(`e := try(${code}); e error`)).output;
	assert.equal(await error("JS thrower fail"), "==> JS error: method said no\n");
	assert.equal(await error('JS thrower get("bad")'), "==> JS error: getter said no\n");
	assert.equal(await error('JS thrower set("locked", 1)'), "==> JS error: setter said no\n");
	assert.equal(await error('JS get("failingFunction") call(1)'), "==> JS error: function said no\n");
	assert.equal(await error('jsfunction("this is not JS")') === "==> nil\n", false);
	assert.match(await error("JS thrower nothing(1)"), /nothing is not a function/);
	// more arguments than a call can carry is an error, not a call with some dropped
	globalThis.countArgs = (...a) => a.length;
	const many = (n) => Array.from({ length: n }, (_, i) => i).join(", ");
	assert.equal((await vm.eval(`JS countArgs(${many(32)})`)).output, "==> 32\n");
	assert.match(await error(`JS countArgs(${many(33)})`), /33 arguments, and a call into JS takes at most 32/);
	// a message name of any length
	const name = "n".repeat(300);
	await vm.eval(`${name} := 7`);
	assert.equal(vm.send(vm.lobby.__ioHandle, name), 7);
	delete globalThis.thrower;
	delete globalThis.failingFunction;
	delete globalThis.countArgs;
	vm.dispose();
});

test("output printed outside an eval is delivered and not kept", async () => {
	const pause = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
	const vm = await Io.load();
	let printed = "";
	vm.onOutput((text) => (printed += text));
	await vm.eval('say := method(n, writeln("said ", n); n); nil');
	await vm.eval('coroDoLater(100 repeat(i, writeln("line ", i); yield)); nil');
	await pause(200);
	for (let i = 0; i < 50; i++) vm.lobby.say(i);
	const lines = printed.split("\n").filter(Boolean);
	assert.equal(lines.length, 150);
	assert.equal(lines[0], "line 0");
	assert.equal(lines[99], "line 99");
	assert.equal(lines[149], "said 49");
	// The C buffer used to be emptied only when an eval started
	assert.equal(vm.wasm.exports.io_get_output_len(), 0);
	// and evals are unaffected
	assert.deepEqual(await vm.eval('"in eval" println'), { status: 0, output: "in eval\n" });
	vm.dispose();
});

test("a background coroutine's exception is printed once, whenever it ends", async () => {
	const pause = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
	const vm = await Io.load();
	let printed = "";
	vm.onOutput((text) => (printed += text));
	// Raised in the tick that starts it: this used to be printed twice
	await vm.eval('coroDoLater(Exception raise("at once")); nil');
	await pause(50);
	assert.equal((printed.match(/Exception: at once/g) || []).length, 1);
	printed = "";
	// One with its own handleException: only the handler runs
	await vm.eval('c := coroFor(Exception raise("mine")); c handleException := method(e, writeln("handled ", e error)); Scheduler yieldingCoros append(c); nil');
	await pause(50);
	assert.equal(printed, "handled mine\n");
	vm.dispose();
});

// --- io.call ---

test("call resolves with the result, when the Io code has finished", async () => {
	const pause = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
	const vm = await Io.load();
	let printed = "";
	vm.onOutput((text) => (printed += text));
	await vm.eval(`
		add := method(a, b, a + b)
		slow := method(n, wait(0.05); writeln("slow ", n); n * 2)
		viaPromise := method(JS later("settled") await)
		describe := method(m, l, m at("k") .. " " .. l size)
		Counter := Object clone do(n := 0; bump := method(by, n = n + by; n))
		makeCounter := method(Counter clone)
		nil`);
	assert.equal(await vm.call(vm.lobby, "add", 2, 3), 5);
	assert.equal(await vm.call(vm.lobby, "describe", new Map([["k", "v"]]), [1, 2, 3]), "v 3");
	// where vm.lobby.slow(1) would return null at the wait
	assert.equal(await vm.call(vm.lobby, "slow", 1), 2);
	assert.equal(await vm.call(vm.lobby, "viaPromise"), "settled");
	// what it printed was delivered before the result
	assert.equal(printed, "slow 1\n");
	// several at once to one object: an actor runs its messages one after
	// the other, in the order they were sent
	printed = "";
	let start = Date.now();
	assert.deepEqual(await Promise.all([1, 2, 3].map((n) => vm.call(vm.lobby, "slow", n))), [2, 4, 6]);
	assert.ok(Date.now() - start >= 140);
	assert.equal(printed, "slow 1\nslow 2\nslow 3\n");
	// to different objects: they wait together
	await vm.eval("Slow := Object clone; Slow slow := Lobby getSlot(\"slow\"); newSlow := method(Slow clone); nil");
	const three = [vm.lobby.newSlow(), vm.lobby.newSlow(), vm.lobby.newSlow()];
	start = Date.now();
	assert.deepEqual(await Promise.all(three.map((o, i) => vm.call(o, "slow", i + 1))), [2, 4, 6]);
	assert.ok(Date.now() - start < 140);
	// an Io object comes back as a proxy, which can be a target in turn
	const counter = await vm.call(vm.lobby, "makeCounter");
	assert.equal(await vm.call(counter, "bump", 5), 5);
	assert.equal(await vm.call(counter, "bump", 2), 7);
	// alongside an eval that is waiting
	const evaluated = vm.eval('wait(0.05); "eval done"');
	await pause(0);
	assert.equal(await vm.call(vm.lobby, "add", 1, 1), 2);
	assert.equal((await evaluated).output, "==> eval done\n");
	// only an Io object of this VM is a target
	await assert.rejects(vm.call({}, "x"), TypeError);
	await assert.rejects(vm.call("lobby", "x"), TypeError);
	vm.dispose();
});

test("call rejects with an IoError when the Io code raises", async () => {
	const pause = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
	const vm = await Io.load();
	let printed = "";
	vm.onOutput((text) => (printed += text));
	await vm.eval(`
		fail := method(Exception raise("boom"))
		lateFail := method(wait(0.02); fail)
		cyc := method(l := list(1); l append(l); l)
		nil`);
	const rejection = async (promise) => { try { await promise; } catch (e) { return e; } assert.fail("did not reject"); };
	let e = await rejection(vm.call(vm.lobby, "fail"));
	assert.ok(e instanceof IoError);
	assert.equal(e.message, "boom");
	assert.equal(e.ioError.error(), "boom");
	assert.match(e.backtrace, /Exception: boom\n\s+---------\n(.*\n)*\s+Object fail /);
	assert.doesNotMatch(e.backtrace, /hostCall/);
	// after a wait, when vm.lobby.lateFail() could only print it
	e = await rejection(vm.call(vm.lobby, "lateFail"));
	assert.equal(e.message, "boom");
	assert.match(e.backtrace, /Object lateFail /);
	e = await rejection(vm.call(vm.lobby, "noSuchMethod", 1));
	assert.match(e.message, /does not respond to 'noSuchMethod'/);
	e = await rejection(vm.call(vm.lobby, "cyc"));
	assert.match(e.message, /cyclic structure/);
	// an argument that can't be sent
	const loop = [];
	loop.push(loop);
	e = await rejection(vm.call(vm.lobby, "fail", loop));
	assert.match(e.message, /cyclic structure/);
	// JS was told each time, so nothing was printed
	await pause(30);
	assert.equal(printed, "");
	vm.dispose();
});

test("a call started while Io is running begins when that code lets it", async () => {
	const pause = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
	const vm = await Io.load();
	let printed = "";
	vm.onOutput((text) => (printed += text));
	await vm.eval('double := method(n, wait(0.01); n * 2); fail := method(Exception raise("boom")); nil');
	let started;
	globalThis.startCall = (name) => { started = vm.call(vm.lobby, name, 21); return "started"; };
	assert.equal((await vm.eval('JS startCall("double")')).output, "==> started\n");
	assert.equal(await started, 42);
	assert.equal((await vm.eval('JS startCall("fail")')).output, "==> started\n");
	await assert.rejects(started, { name: "IoError", message: "boom" });
	await pause(30);
	assert.equal(printed, "");
	delete globalThis.startCall;
	vm.dispose();
});

test("with a time slice a long call gives JS a turn, and a runaway one can be stopped", async () => {
	const pause = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
	const vm = await Io.load({ timeSlice: 20 });
	await vm.eval("spin := method(n, i := 0; while(i < n, i = i + 1); i); forever := method(loop(nil)); nil");
	let ticks = 0;
	const timer = setInterval(() => ticks++, 5);
	assert.equal(await vm.call(vm.lobby, "spin", 3000000), 3000000);
	clearInterval(timer);
	assert.ok(ticks > 2, `JS timers ran ${ticks} times during the call`);

	const runaway = vm.call(vm.lobby, "forever");
	runaway.catch(() => {});
	await pause(300);
	assert.ok(vm.backgroundBusy > 0);
	assert.equal(vm.interruptBackground(), true);
	await assert.rejects(runaway, { name: "IoError", message: "interrupted" });
	vm.dispose();
});

test("an actor stopped while it runs a message fails that message and goes on to the next", async () => {
	// The object used to keep its ended coroutine: the stopped message's
	// Future never settled, and no later message to the object was run.
	const pause = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
	const vm = await Io.load({ timeSlice: 20 });
	let printed = "";
	vm.onOutput((text) => (printed += text));
	await vm.eval(`
		A := Object clone
		A spin := method(loop(nil))
		A hello := method("hello")
		nil`);
	const A = vm.lobby.A();

	// JS queues a message on A that never returns
	const spinning = vm.asyncCall(A, "spin");
	spinning.catch(() => {});
	await pause(300);
	assert.ok(vm.backgroundBusy > 0);
	assert.equal(vm.interruptBackground(), true);
	await assert.rejects(spinning, { name: "IoError", message: "interrupted" });
	// The waiter was given the error, so it isn't printed as well
	assert.equal(printed, "");
	assert.equal(await vm.asyncCall(A, "hello"), "hello");

	// With nothing waiting on the message, the error is printed
	await vm.eval("A asyncSend(spin); nil");
	await pause(300);
	assert.equal(vm.interruptBackground(), true);
	await pause(100);
	assert.match(printed, /Exception: interrupted/);
	assert.equal(await vm.asyncCall(A, "hello"), "hello");
	vm.dispose();
});

test("System exit is announced, and ends calls that are waiting", async () => {
	const vm = await Io.load();
	const codes = [];
	const unsubscribe = vm.onExit((code) => codes.push("unsubscribed " + code));
	unsubscribe();
	vm.onExit((code) => codes.push(code));
	const waiting = vm.call(vm.lobby, "wait", 5);
	waiting.catch(() => {});
	assert.deepEqual(codes, []);
	await vm.eval("System exit(3)");
	assert.deepEqual(codes, [3]);
	await assert.rejects(waiting, /the Io VM has exited \(System exit, code 3\)/);
	await assert.rejects(vm.call(vm.lobby, "type"), /the Io VM has exited/);
	// a listener added afterwards hears of it too
	const late = await new Promise((resolve) => vm.onExit(resolve));
	assert.equal(late, 3);
	assert.deepEqual(codes, [3]);
	vm.dispose();

	// from a call, and from a background coroutine with nothing else running
	for (const code of ['exitNow := method(System exit(4)); nil', 'exitNow := method(coroDoLater(wait(0.01); System exit(4)); nil); nil']) {
		const other = await Io.load();
		await other.eval(code);
		const exited = new Promise((resolve) => other.onExit(resolve));
		other.call(other.lobby, "exitNow").catch(() => {});
		assert.equal(await exited, 4);
		other.dispose();
	}
});

test("dispose ends calls that are waiting", async () => {
	const vm = await Io.load();
	const lobby = vm.lobby;
	const waiting = vm.call(lobby, "wait", 5);
	vm.dispose();
	await assert.rejects(waiting, /Io VM disposed/);
	await assert.rejects(vm.call(lobby, "type"), /not loaded/);
});

test("a wasm build that doesn't match the module is refused", async () => {
	// The smallest module there is: no io_abi_version, as builds before it had none
	const empty = new Uint8Array([0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00]);
	await assert.rejects(Io.load({ wasm: empty }), /doesn't match the JS module \(its interface is version 1, the module's is 3\)/);
});

test("a wait that is refused leaves the coroutines as they were", async () => {
	const vm = await Io.load();
	globalThis.callNow = (f) => f();

	// The eval catches the refusal and then waits where waiting is allowed
	for (const body of ["wait(0.01)", "yield", "JS later(1) await", "Coroutine currentCoroutine pause"]) {
		const src = `e := try(JS callNow(block(${body}; 1))); wait(0.005); v := JS later(5) await; list(e error containsSeq("can't wait"), v)`;
		assert.deepEqual(await vm.eval(src), { status: 0, output: "==> list(true, 5)\n" }, body);
	}
	// The same from code that a primitive runs from C. (A sort's comparison
	// block was the example here until it became able to wait.)
	assert.deepEqual(await vm.eval("e := try(Date cpuSecondsToRun(wait(0.01))); wait(0.005); list(e isNil, JS later(7) await)"),
		{ status: 0, output: "==> list(false, 7)\n" });

	// A coroutine that was waiting for its turn still gets it
	assert.equal((await vm.eval("Lobby ran := 0; coroDoLater(Lobby ran = 1); try(JS callNow(block(yield))); yield; ran")).output, "==> 1\n");

	// In a call
	await vm.eval("T := Object clone; T both := method(try(JS callNow(block(wait(0.01)))); JS later(6) await)");
	assert.equal(await vm.call(vm.lobby.T(), "both"), 6);
	vm.dispose();
});

test("a wait on a Future that could never end raises instead", async () => {
	const vm = await Io.load();
	await vm.eval(`
		D := Object clone
		D second := method(2)
		D first := method(self futureSend(second) + 1)
		nil`);

	// first runs on D's coroutine and waits for second, which is behind it
	// in D's queue. JS gets the exception, and D goes on to second.
	const D = vm.lobby.D();
	await assert.rejects(vm.asyncCall(D, "first"), (e) => {
		assert.equal(e.name, "IoError");
		assert.match(e.message, /Future deadlock: waiting for the result of 'second'/);
		// The Io exception is a Future Deadlock, which Io code can catch by kind
		assert.equal(e.ioError.type(), "Deadlock");
		return true;
	});
	assert.equal(await vm.asyncCall(D, "second"), 2);

	// A wait that is refused must not be taken for a coroutine parked on
	// the Future: what the wait recorded is taken back.
	globalThis.callNow = (f) => f();
	const refused = await vm.eval(`
		D slow := method(wait(0.01); 5)
		f := D futureSend(slow)
		c := Coroutine currentCoroutine
		JS callNow(block(f + 1))`);
	assert.equal(refused.status, 1);
	assert.match(refused.output, /can't wait or switch coroutines here/);
	assert.deepEqual(await vm.eval("list(c waitingFuture isNil, f _future waitingCoros contains(c), f _future parkedCoros size, f + 1)"),
		{ status: 0, output: "==> list(true, false, 0, 6)\n" });
	delete globalThis.callNow;
	vm.dispose();
});

test("a coroutine that finishes hands control to the run queue, not to the one that started it", async () => {
	const vm = await Io.load();

	// The eval's yield starts the coroutine, which finishes. Control went
	// straight back to the eval with its entry still on the run queue, and
	// that entry resumed it while the try's body was waiting: the try
	// returned nil and the exception was lost.
	assert.deepEqual(await vm.eval('coroDoLater(1); yield; e := try(wait(0.02); Exception raise("after the wait")); e ?error'),
		{ status: 0, output: "==> after the wait\n" });

	// The coroutine finishes while the eval is inside the try
	assert.deepEqual(await vm.eval('c := coroFor(wait(0.02); 1); Scheduler yieldingCoros atInsert(0, c); yield; e := try(wait(0.06); Exception raise("after the wait")); e ?error'),
		{ status: 0, output: "==> after the wait\n" });

	// yield gives every coroutine that is queued a turn
	assert.deepEqual(await vm.eval('s := Sequence clone; a := coroFor(s appendSeq("a")); b := coroFor(s appendSeq("b")); Scheduler yieldingCoros append(a); Scheduler yieldingCoros append(b); yield; s asString'),
		{ status: 0, output: "==> ab\n" });

	// pause is ended by resumeLater, not by another coroutine finishing
	assert.deepEqual(await vm.eval('s := Sequence clone; me := Coroutine currentCoroutine; a := coroFor(s appendSeq("a")); b := coroFor(wait(0.02); s appendSeq("b"); me resumeLater); Scheduler yieldingCoros append(a); Scheduler yieldingCoros append(b); me pause; s asString'),
		{ status: 0, output: "==> ab\n" });

	// In a call from JS
	await vm.eval('T := Object clone; T after := method(coroDoLater(1); yield; e := try(wait(0.02); Exception raise("after the wait")); e ?error)');
	assert.equal(await vm.call(vm.lobby.T(), "after"), "after the wait");
	vm.dispose();
});

test("an Io Future reaches JS as a Promise", async () => {
	const vm = await Io.load();
	let printed = "";
	vm.onOutput((text) => (printed += text));
	globalThis.keep = (v) => { globalThis.kept = v; return v; };
	globalThis.same = (a, b) => a === b;
	await vm.eval(`
		W := Object clone
		W slow := method(x, wait(0.02); x * 2)
		W fails := method(wait(0.01); Exception raise("no good"))
		W thing := method(wait(0.01); W)
		W chain := method(wait(0.01); W clone futureSend(slow(5)))
		W cyc := method(l := list(1); l append(l); l)
		newW := method(W clone)
		pending := method(x, newW futureSend(slow(x)))
		failing := method(newW futureSend(fails))
		raw := method(x, newW actorSend(message(slow(4)), Lobby))
		echo := method(v, getSlot("v"))
		nil`);

	// The proxy futureSend returns, while it has no result
	const p = vm.lobby.pending(4);
	assert.ok(p instanceof Promise);
	assert.equal(await p, 8);
	// The Future itself
	assert.equal(await vm.lobby.raw(), 8);
	// A result that is an Io object arrives as its proxy
	const w = await vm.asyncCall(vm.lobby.newW(), "thing");
	assert.equal(w.type(), "W");
	// A result that is itself a Future is waited for, as JS does with a Promise
	assert.equal(await vm.asyncCall(vm.lobby.newW(), "chain"), 10);

	// One that fails rejects, with what a thrown IoError has
	const failed = vm.lobby.failing();
	assert.ok(failed instanceof Promise);
	await assert.rejects(failed, (e) => {
		assert.equal(e.name, "IoError");
		assert.equal(e.message, "no good");
		assert.equal(e.ioError.error(), "no good");
		assert.match(e.backtrace, /Exception: no good/);
		assert.match(e.backtrace, /fails/);
		return true;
	});
	// The Promise has it, so Io does not print it as well
	assert.equal(printed, "");
	// A result that can't cross the bridge rejects too
	await assert.rejects(vm.asyncCall(vm.lobby.newW(), "cyc"), /bridge error: the result can't be sent to JS/);

	// It is the same Promise each time the Future crosses
	assert.equal((await vm.eval("f := pending(1); list(JS same(f, f), JS keep(f) == f, f + 1)")).output, "==> list(true, true, 3)\n");
	assert.equal(await globalThis.kept, 2);

	// Handed back to Io before it settles, the Promise is the Io object it stands for
	const q = vm.lobby.pending(3);
	assert.equal(vm.lobby.echo(q), q);
	// (the one kept earlier has settled: it is an ordinary Promise now, and
	// arrives as the Io Future for a JS Promise)
	assert.equal((await vm.eval("JS kept isReady")).output, "==> false\n");
	globalThis.kept = q;
	assert.equal((await vm.eval("k := JS kept; list(k type, k + 1, k type)")).output, '==> list("FutureProxy", 7, "Number")\n');

	// One that has settled before it crosses: the Future gives a Promise that
	// settles the same way, and the proxy has become its value
	assert.equal((await vm.eval("g := pending(5); g + 0; Lobby settled := g; Lobby failedFuture := failing; try(failedFuture foo); nil")).status, 0);
	assert.equal(vm.lobby.getSlot("settled"), 10);
	const late = vm.lobby.getSlot("failedFuture");
	assert.ok(late instanceof Promise);
	await assert.rejects(late, { name: "IoError", message: "no good" });

	// A JS Promise that Io was given goes back to JS as that Promise
	const mine = new Promise((resolve) => setTimeout(() => resolve("mine"), 10));
	assert.equal(vm.lobby.echo(mine), mine);
	assert.equal(await vm.asyncCall(vm.lobby, "echo", mine), "mine");

	// Nothing is kept once they have settled
	await sleep(20);
	assert.equal(vm.futures.size, 0);
	assert.equal(printed, "");
	delete globalThis.keep;
	delete globalThis.kept;
	delete globalThis.same;
	vm.dispose();
});

test("asyncCall queues the message on the Io object, and always answers with a Promise", async () => {
	const vm = await Io.load();
	globalThis.loadCount = 0;
	globalThis.loadValue = () => new Promise((resolve) => setTimeout(() => { globalThis.loadCount++; resolve("loaded"); }, 30));
	await vm.eval(`
		Cache := Object clone
		Cache cached := nil
		Cache value := method(if(cached isNil, self cached = JS loadValue await); cached)
		quick := method(7)
		nil`);

	// A method that loads a value once and keeps it. Callers that arrive
	// together wait in the object's queue, so the first one loads and the
	// rest find the value there.
	const cache = vm.lobby.Cache();
	assert.deepEqual(await Promise.all([1, 2, 3, 4, 5].map(() => vm.asyncCall(cache, "value"))), Array(5).fill("loaded"));
	assert.equal(globalThis.loadCount, 1);

	// A Promise even when the method does not wait
	const quick = vm.asyncCall(vm.lobby, "quick");
	assert.ok(quick instanceof Promise);
	assert.equal(await quick, 7);
	// io.call is the old name
	assert.equal(await vm.call(vm.lobby, "quick"), 7);

	// A call that can't be made rejects; it does not throw
	for (const target of [{}, "lobby", null, io.lobby]) {
		const refused = vm.asyncCall(target, "quick");
		assert.ok(refused instanceof Promise);
		await assert.rejects(refused, TypeError);
	}
	// A message the object does not answer is an Io exception
	await assert.rejects(vm.asyncCall(vm.lobby, "noSuchMessage"), { name: "IoError", message: /does not respond to 'noSuchMessage'/ });

	// A Promise that JS never looked at is not an unhandled rejection when
	// the VM is disposed; one that asyncCall returned rejects
	await vm.eval("Slow := Object clone; Slow forever := method(wait(100)); viaFuture := method(Slow clone futureSend(forever)); nil");
	vm.lobby.viaFuture();
	const waiting = vm.asyncCall(vm.lobby.Slow(), "forever");
	vm.dispose();
	await assert.rejects(waiting, /Io VM disposed/);
	const after = vm.asyncCall(cache, "value");
	assert.ok(after instanceof Promise);
	await assert.rejects(after, /Io VM not loaded/);
	await sleep(10);
	delete globalThis.loadCount;
	delete globalThis.loadValue;
});

test("asyncCalls and Futures handed to JS leave nothing behind", async () => {
	const vm = await Io.load();
	const count = async (type) => Number((await vm.eval(
		`Collector collect; n := 0; Collector allObjects foreach(o, if(getSlot("o") type == "${type}", n = n + 1)); n`)).output.slice(4));
	await vm.eval("quick := method(7); W := Object clone; W slow := method(wait(0.001); 1); fails := method(Exception raise(\"no\")); viaFuture := method(W clone futureSend(slow)); nil");
	const lobby = vm.lobby;
	await vm.asyncCall(lobby, "quick");
	const before = { futures: await count("Future"), coroutines: await count("Coroutine"), handles: vm.handles.map.size };

	// More than the Io-side handle table starts with (1024 slots)
	for (let i = 0; i < 1300; i++) await vm.asyncCall(lobby, "quick");
	for (let i = 0; i < 100; i++) await lobby.viaFuture();
	assert.equal(vm.futures.size, 0);

	const after = { futures: await count("Future"), coroutines: await count("Coroutine"), handles: vm.handles.map.size };
	assert.ok(after.futures - before.futures < 20, `Future objects grew from ${before.futures} to ${after.futures}`);
	assert.ok(after.coroutines - before.coroutines < 20, `Coroutine objects grew from ${before.coroutines} to ${after.coroutines}`);
	assert.ok(after.handles - before.handles < 20, `JS handles grew from ${before.handles} to ${after.handles}`);

	// Ones that fail. (Each IoError holds its Io exception, and through it
	// the coroutine that raised, until JS collects the error: so not the
	// coroutine count here.)
	for (let i = 0; i < 100; i++) await vm.asyncCall(lobby, "fails").catch(() => {});
	assert.equal(vm.futures.size, 0);
	const failed = await count("Future");
	assert.ok(failed - after.futures < 20, `Future objects grew from ${after.futures} to ${failed}`);
	vm.dispose();
});

test("an Io block handed to JS can be called with apply and bind", async () => {
	await io.eval("Lobby heard := list(); Lobby hear := block(a, b, heard append(a + b); a + b)");
	const hear = io.lobby.getSlot("hear");
	assert.equal(hear.apply(null, [1, 2]), 3);
	assert.equal(hear.bind(null, 10)(5), 15);
	assert.equal(Reflect.apply(hear, null, [2, 2]), 4);

	// Node's EventEmitter calls its listeners with apply
	const emitter = new EventEmitter();
	emitter.on("sum", hear);
	emitter.emit("sum", 20, 1);
	globalThis.emitter = emitter;
	assert.equal((await io.eval('JS emitter emit("sum", 30, 1)')).status, 0);
	assert.equal((await io.eval("heard")).output, "==> list(3, 15, 4, 21, 31)\n");

	// call is still the Io message: every argument goes to the block
	assert.equal(hear.call(1, 2), 3);
});

test("a VM that traps is stopped: what was waiting is told, later uses fail with the reason", async () => {
	const vm = await Io.load();
	await vm.eval("answer := method(42)");
	const waiting = vm.eval("wait(0.2); 1");
	await later();
	// What the C side prints before it stops when memory runs out
	vm.stdout += "Io: out of memory (24 bytes requested)\n";
	const error = vm.stopped(new WebAssembly.RuntimeError("unreachable"));
	assert.equal(error.message, "the Io VM stopped: out of memory (24 bytes requested)");
	assert.ok(error.cause instanceof WebAssembly.RuntimeError);
	assert.equal(vm.stopped(new WebAssembly.RuntimeError("again")), error);
	assert.deepEqual(await waiting, { status: -1, output: error.message });
	assert.deepEqual(await vm.eval("1 + 1"), { status: -1, output: error.message });
	assert.throws(() => vm.lobby, (e) => e === error);
	await assert.rejects(vm.asyncCall(io.lobby, "answer"), (e) => e === error);
});
