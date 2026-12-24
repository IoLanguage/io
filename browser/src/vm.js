// class Io — one VM instance: owns its wasm instance, memory, handle table and
// pending-eval state, so several can run on one page (or in Node).

import { createWasi } from "./wasi.js";
import { HandleTable, createJsImports } from "./bridge.js";
import { makeIoProxy, ioSend } from "./proxy.js";
import { Writer, encode, ioProxyInfo, forgetIoPromise } from "./serialize.js";

const DEFAULT_WASM = new URL("../io_browser.wasm", import.meta.url);
// What this module and io_browser.wasm must agree on (IO_BROWSER_ABI in
// io_browser.c): the wasm's exports and imports and the bridge's wire format.
const ABI_VERSION = 3;
const BACKGROUND_BUSY_MS = 1000;   // busy this long before onBackgroundBusy listeners hear of it
const BACKGROUND_CHECK_MS = 250;

export class Io {
	// Io.load({ wasm }) — wasm may be a URL (string or URL object), a Response,
	// bytes (ArrayBuffer or typed array), or a compiled WebAssembly.Module.
	// Defaults to io_browser.wasm next to this package's src/ folder.
	// timeSlice: the longest Io code runs before the page (or Node's event
	// loop) gets a turn, in milliseconds. Without it, code runs until it
	// waits or finishes, and interrupt() can only stop an eval that is waiting.
	static async load({ wasm = DEFAULT_WASM, timeSlice = 0 } = {}) {
		const vm = new Io();
		const imports = { wasi_snapshot_preview1: createWasi(vm), js: createJsImports(vm) };
		vm.wasm = guardTraps(vm, await instantiate(wasm, imports));

		// Reactor model: call _initialize to run static constructors
		if (vm.wasm.exports._initialize) vm.wasm.exports._initialize();
		const abi = typeof vm.wasm.exports.io_abi_version === "function" ? vm.wasm.exports.io_abi_version() : 1;
		if (abi !== ABI_VERSION) {
			vm.wasm = null;
			throw new Error(`this Io wasm build doesn't match the JS module (its interface is version ${abi}, the module's is ${ABI_VERSION}): use the io_browser.wasm that came with the module`);
		}
		vm.wasm.exports.io_init();
		if (timeSlice > 0) vm.wasm.exports.io_set_time_slice_ms(timeSlice);
		return vm;
	}

	constructor() {
		this.wasm = null;
		this.handles = new HandleTable();
		this.stdout = "";           // fd_write output not yet returned by an eval
		this.awaiting = null;       // settles the eval that is still running (status 2)
		this.evalPending = false;   // an eval returned status 2 and hasn't finished
		this.evalDepth = 0;         // >0 while Io code is running
		this.wakeTimer = null;      // timer for the next scheduler tick
		this.wakeAt = 0;            // when that timer fires (ms since the epoch)
		this.outputSeen = 0;        // bytes of the C output buffer already delivered
		this.outputListeners = new Set();
		this.evalListener = null;   // onOutput of the eval in progress
		this.evalSeen = 0;          // bytes of its output already given to it
		this.busyListeners = new Set();
		this.busyReported = false;  // what onBackgroundBusy listeners were last told
		this.busyTimer = null;
		this.exitListeners = new Set();
		this.exitReported = false;  // onExit listeners have been told
		// JS Promises that stand for Io Futures which haven't settled, by
		// the Promise's handle: { promise, resolve, reject, ioHandle, asked }.
		// asked: asyncCall returned it, so its caller is expecting an answer.
		this.futures = new Map();
		this.futureEntries = new WeakMap();   // the same, by Promise
		this.scheduler = null;      // proxy for Io's Scheduler, once call() needs it
		this.stoppedError = null;   // why the VM stopped, if it trapped
		this.spareWriter = null;    // a Writer to reuse
		this.queue = Promise.resolve();
		// Releases Io objects whose JS proxies were collected. Checks this.wasm
		// so it never calls into a disposed VM.
		this.proxyRegistry = typeof FinalizationRegistry !== "undefined"
			? new FinalizationRegistry((handle) => {
				if (this.wasm && this.wasm.exports.io_release) this.wasm.exports.io_release(handle);
			})
			: null;
	}

	get memory() {
		return this.wasm.exports.memory;
	}

	// --- Public API ---

	// Evaluate Io source. Resolves to { status, output } once the code has
	// finished, including code that waits (on JS Promises, `wait`, actor
	// futures). Other Io coroutines keep running meanwhile. status is 0 on
	// success, 1 on an Io error, -1 if the VM couldn't run it. Evals run one
	// at a time, in call order.
	// onOutput, if given, receives the eval's output as it is produced: what
	// it prints while it runs, piece by piece, then the rest when it ends (the
	// "==> value" line or the error). The pieces add up to result.output.
	eval(code, { onOutput = null } = {}) {
		const run = () => new Promise((resolve) => {
			this.evalListener = onOutput;
			this.evalSeen = 0;
			const result = this.evalNow(code);
			if (result.status === 2) this.awaiting = resolve;
			else resolve(result);
		});
		return (this.queue = this.queue.then(run, run));
	}

	// The Lobby as a JS proxy: io.lobby.foo = bar sets a slot, io.lobby.foo(1)
	// sends a message.
	get lobby() {
		if (!this.wasm) throw this.notLoaded();
		return this.proxy(this.wasm.exports.io_get_lobby_handle());
	}

	send(handle, messageName, ...args) {
		return ioSend(this, handle, messageName, ...args);
	}

	// Send a message to an Io object and return a Promise for the answer:
	//   await io.asyncCall(io.lobby, "greet", "world")
	// The Io code may wait (on `wait`, a JS Promise, an actor future), which
	// code called as io.lobby.greet("world") may not. The Promise resolves
	// with what the code returns once it has finished, and rejects with an
	// IoError if it raises.
	//
	// It is an actor send: in Io, `target futureSend(greet("world"))`. The
	// message joins the target's queue and runs on the target's own
	// coroutine, so calls to one Io object run one after the other, in the
	// order they were made, and calls to different objects overlap. To have
	// two calls overlap, send them to two objects (a clone for each request).
	//
	// Always returns a Promise, at once. If the call can't be made (the
	// target is not an Io object of this VM, the VM has exited or been
	// disposed) the Promise rejects; asyncCall does not throw.
	// What a call prints goes to onOutput listeners (or into the output of an
	// eval running at the time).
	asyncCall(target, messageName, ...args) {
		try {
			if (!this.wasm) throw this.notLoaded();
			const info = ioProxyInfo(target);
			if (!info || info.vm !== this) {
				throw new TypeError("io.asyncCall: the target must be an Io object of this VM, such as io.lobby");
			}
			if (!this.scheduler) this.scheduler = this.lobby.getSlot("Scheduler");

			// Scheduler hostAsyncCall answers the Io Future for the message,
			// which arrives here as a Promise (js_new_promise)
			const promise = ioSend(this, this.scheduler.__ioHandle, "hostAsyncCall", target, String(messageName), args);
			const entry = this.futureEntries.get(promise);
			if (entry) entry.asked = true;
			// The message is queued. Run Io now, so that it starts (and, if
			// it doesn't wait, finishes) without waiting for a timer.
			if (this.evalDepth === 0) this.pump();
			return Promise.resolve(promise);
		} catch (e) {
			return Promise.reject(e);
		}
	}

	// promise.cancel() and promise.timeout(ms), for a Promise that stands for
	// an Io Future: the one asyncCall returns, or one Io handed to JS. Sends
	// the Io Future `cancel`, or `timeout(seconds)`.
	//
	// cancel() ends that call and nothing else. A call that has not started
	// never runs, and the Promise rejects at once. In one that is running, Io
	// raises a `Future Cancelled` exception at the point where the code is
	// waiting, so its own handlers run, and the Promise rejects when the code
	// has ended, whatever it then returned. Code that never waits runs to its
	// end, and its result is dropped. The target then takes its next call.
	//
	// timeout(ms) does the same if the Promise has not settled ms from now,
	// with a `Future Timeout` (a kind of `Future Cancelled`).
	//
	// The Promise rejects with an IoError; error.ioError is the exception.
	// Both return the Promise, and do nothing once it has settled.
	cancelFuture(promise, ms) {
		if (ms !== undefined && !(typeof ms === "number" && ms >= 0)) {
			throw new TypeError("timeout(ms): ms must be a number of milliseconds, 0 or more");
		}
		const entry = this.futureEntries.get(promise);
		if (!entry || entry.settled || !this.wasm) return promise;
		if (!this.scheduler) this.scheduler = this.lobby.getSlot("Scheduler");
		if (ms === undefined) ioSend(this, this.scheduler.__ioHandle, "hostCancel", promise);
		else ioSend(this, this.scheduler.__ioHandle, "hostCancel", promise, ms / 1000);
		// Run Io now, so that the code is told without waiting for a timer
		if (this.evalDepth === 0) this.pump();
		return promise;
	}

	// The old name of asyncCall, kept for code written before it. One
	// difference from what it did then: two calls to the same Io object no
	// longer run at the same time (see asyncCall).
	call(target, messageName, ...args) {
		return this.asyncCall(target, messageName, ...args);
	}

	// Stop the eval in progress: it fails with an "interrupted" Io error,
	// which `try` can't catch. Returns false if no eval is running. Code that
	// never waits can only be stopped if the VM was loaded with a timeSlice,
	// since otherwise no JS runs until it finishes.
	interrupt() {
		if (!this.wasm || !this.wasm.exports.io_interrupt()) return false;
		this.wakeSoon(0);
		return true;
	}

	// The code Io gave to `System exit`, or null if it hasn't called it.
	// Exit ends the VM: the eval in progress fails with an error saying so,
	// and so does every later eval or call into Io. Load a new VM to go on.
	get exitCode() {
		const x = this.wasm && this.wasm.exports;
		return x && x.io_has_exited && x.io_has_exited() ? x.io_exit_code() : null;
	}

	// listener(code) once, when Io code calls `System exit`; at once if it
	// already has. Returns a function that unsubscribes.
	onExit(listener) {
		const code = this.exitCode;
		if (code !== null && this.exitReported) {
			queueMicrotask(() => listener(code));
			return () => {};
		}
		this.exitListeners.add(listener);
		return () => this.exitListeners.delete(listener);
	}

	// How long background code (coroutines other than the eval) has been
	// running without waiting, in milliseconds; 0 if it isn't. Only measured
	// when the VM was loaded with a timeSlice. Code that waits or yields
	// between bursts of work doesn't count, however often it runs.
	get backgroundBusy() {
		return this.wasm ? this.wasm.exports.io_background_busy_ms() : 0;
	}

	// Stop the background coroutine that is running without waiting: it ends
	// with an "interrupted" Io error, reported through onOutput (or in the
	// output of an eval running at the time). Returns false,
	// and does nothing, if backgroundBusy is 0. Coroutines that wait (on
	// `wait`, a Promise, an actor message) are never stopped by this, and
	// nothing is ever stopped unless this is called.
	interruptBackground() {
		if (!this.wasm || !this.wasm.exports.io_interrupt_background()) return false;
		this.wakeSoon(0);
		return true;
	}

	// listener(true) once background code has been busy for a second,
	// listener(false) when it no longer is. Returns a function that
	// unsubscribes.
	onBackgroundBusy(listener) {
		this.busyListeners.add(listener);
		return () => this.busyListeners.delete(listener);
	}

	// Output printed outside an eval, by Io callbacks run from event handlers,
	// timers and so on. Returns a function that unsubscribes.
	onOutput(listener) {
		this.outputListeners.add(listener);
		return () => this.outputListeners.delete(listener);
	}

	dispose(reason = new Error("Io VM disposed")) {
		if (!this.wasm) return;
		this.wasm = null;
		clearTimeout(this.wakeTimer);
		this.wakeTimer = null;
		clearTimeout(this.busyTimer);
		this.busyTimer = null;
		this.evalPending = false;
		this.handles.clear();
		this.outputListeners.clear();
		this.busyListeners.clear();
		this.exitListeners.clear();
		this.scheduler = null;
		this.failCalls(reason);
		if (this.awaiting) {
			const resolve = this.awaiting;
			this.awaiting = null;
			resolve({ status: -1, output: reason.message });
		}
	}

	// The VM trapped (WebAssembly's "unreachable", a bad memory access):
	// it was stopped part-way through something, so nothing in it can be
	// trusted again. It is disposed, and every later use throws the error
	// saying why. The C side stops this way when it runs out of memory, and
	// prints "Io: out of memory ..." first; that line is the message.
	stopped(trap) {
		if (this.stoppedError) return this.stoppedError;
		const said = this.stdout.match(/^Io: .*$/gm);
		this.stoppedError = new Error(
			`the Io VM stopped: ${said ? said[said.length - 1].slice(4) : trap.message}`,
			{ cause: trap });
		this.dispose(this.stoppedError);
		return this.stoppedError;
	}

	// The error for a call into a VM that can't take one
	notLoaded() {
		return this.stoppedError || new Error("Io VM not loaded");
	}

	// --- Lower level ---

	// Run code now. Returns { status, output }; status 2 means the eval is
	// waiting on something (a JS Promise, `wait`, another coroutine) and
	// this.awaiting will be called with the final result. eval() wraps this;
	// test.html uses it directly.
	evalNow(code) {
		if (!this.wasm) {
			if (this.stoppedError) return { status: -1, output: this.stoppedError.message };
			throw this.notLoaded();
		}
		if (this.evalPending) {
			return { status: -1, output: "Error: the previous eval is still running" };
		}

		// Write code into the C-side input buffer, which grows to fit it
		const encoded = new TextEncoder().encode(code);
		const inputBufPtr = encoded.length < 0x7fffffff ? this.wasm.exports.io_reserve_input(encoded.length) : 0;

		if (!inputBufPtr) {
			return { status: -1, output: "Error: not enough memory in the Io VM for " + encoded.length + " bytes of code" };
		}

		const bytes = new Uint8Array(this.memory.buffer);
		bytes.set(encoded, inputBufPtr);
		bytes[inputBufPtr + encoded.length] = 0; // null-terminate

		if (this.evalDepth > 0) {
			// Called from JS that Io called: runs to completion inside that
			// call. Its output is what it adds to the buffer of the eval or
			// tick it is running in.
			const before = this.wasm.exports.io_get_output_len();
			const status = this.run(() => this.wasm.exports.io_eval_input());
			const len = this.wasm.exports.io_get_output_len() - before;
			return { status, output: len > 0 ? this.readString(this.wasm.exports.io_get_output() + before, len) : "" };
		}

		// The eval clears the C output buffer; deliver what's in it first
		this.flushCallbackOutput();
		this.outputSeen = 0;
		this.stdout = "";
		let status;
		try {
			status = this.run(() => this.wasm.exports.io_eval_input());
		} catch (e) {
			if (e === this.stoppedError) return { status: -1, output: e.message };
			throw e;
		}
		if (status === 2) {
			this.evalPending = true;
			this.streamEvalOutput();
			this.schedule();
			return { status, output: "" };
		}
		const result = { status, output: this.takeEvalOutput() };
		this.schedule();
		this.checkExit();
		return result;
	}

	// Run the Io scheduler for one time slice: resumes coroutines that are
	// ready (timers expired, Promises settled, actors with messages), then
	// arranges the next tick. Called from timers and when a Promise settles.
	pump() {
		if (!this.wasm || this.evalDepth > 0) return;
		let status;
		try {
			status = this.run(() => this.wasm.exports.io_tick());
		} catch (e) {
			// Stopping told the eval and the calls that were waiting
			if (e === this.stoppedError) return;
			throw e;
		}
		if (this.evalPending && status !== 2) {
			this.evalPending = false;
			const result = { status, output: this.takeEvalOutput() };
			const resolve = this.awaiting;
			this.awaiting = null;
			if (resolve) resolve(result);
		} else if (this.evalPending) {
			this.streamEvalOutput();
		} else {
			this.flushCallbackOutput();
		}
		this.schedule();
		this.checkBackground();
		this.checkExit();
	}

	// Once Io has called `System exit`: nothing more will run, so calls still
	// waiting for an answer fail, and onExit listeners are told. Looked at
	// after every entry into Io, since any of them may be the one that exits.
	checkExit() {
		if (this.exitReported || this.evalDepth > 0) return;
		const code = this.exitCode;
		if (code === null) return;
		this.exitReported = true;
		this.failCalls(new Error(`the Io VM has exited (System exit, code ${code})`));
		const listeners = [...this.exitListeners];
		this.exitListeners.clear();
		for (const listener of listeners) listener(code);
	}

	// The VM will run nothing more: every Promise that stands for an Io
	// Future rejects. One that asyncCall returned rejects like any other
	// failed call. The rest were handed to JS along the way (a handler's
	// return value, say) and JS may never have looked at them, so those are
	// marked as handled first: whoever is awaiting one hears of it, and one
	// that nobody holds does not become an unhandled rejection.
	failCalls(error) {
		const pending = [...this.futures.values()];
		this.futures.clear();
		for (const entry of pending) {
			const { promise, reject, asked } = entry;
			entry.settled = true;
			forgetIoPromise(promise);
			if (!asked) promise.catch(() => {});
			reject(error);
		}
	}

	// Tell onBackgroundBusy listeners when background code becomes busy or
	// stops being. Keeps checking while it is, since the last tick of a
	// coroutine that finishes still counts as busy.
	checkBackground() {
		clearTimeout(this.busyTimer);
		this.busyTimer = null;
		if (!this.wasm || this.busyListeners.size === 0) return;
		const ms = this.wasm.exports.io_background_busy_ms();
		const busy = ms >= BACKGROUND_BUSY_MS;
		if (busy !== this.busyReported) {
			this.busyReported = busy;
			for (const listener of this.busyListeners) listener(busy);
		}
		if (ms > 0) this.busyTimer = setTimeout(() => this.checkBackground(), BACKGROUND_CHECK_MS);
	}

	// Set the timer for the next tick, from when Io says it next has work.
	schedule() {
		if (!this.wasm) return;
		clearTimeout(this.wakeTimer);
		this.wakeTimer = null;
		const ms = this.wasm.exports.io_next_wake_ms();
		if (ms >= 0) this.wakeSoon(ms);
	}

	// Make sure a tick happens within ms. JS calls into Io (proxy sends) use
	// this, since they can make coroutines runnable outside a tick.
	wakeSoon(ms = 0) {
		if (!this.wasm) return;
		const at = Date.now() + ms;
		if (this.wakeTimer !== null && this.wakeAt <= at) return;
		clearTimeout(this.wakeTimer);
		this.wakeAt = at;
		this.wakeTimer = setTimeout(() => {
			this.wakeTimer = null;
			this.pump();
		}, ms);
	}

	run(callIntoIo) {
		this.evalDepth++;
		try {
			return callIntoIo();
		} finally {
			this.evalDepth--;
		}
	}

	// Deliver output printed outside an eval to onOutput listeners. While an
	// eval is running, output is kept for its result instead.
	flushCallbackOutput() {
		if (!this.wasm || this.evalDepth > 0 || this.evalPending) return;
		const len = this.wasm.exports.io_get_output_len();
		if (len === 0) return;
		const text = len > this.outputSeen
			? this.readString(this.wasm.exports.io_get_output() + this.outputSeen, len - this.outputSeen)
			: "";
		// Everything in the buffer has been taken now, so empty it. Only an
		// eval does that otherwise, and a VM that is driven by calls and
		// background coroutines may never run one.
		this.wasm.exports.io_clear_output();
		this.outputSeen = this.wasm.exports.io_get_output_len();
		if (text) {
			for (const listener of this.outputListeners) listener(text);
		}
	}

	// Give the eval in progress what it has printed since last time.
	streamEvalOutput() {
		if (!this.evalListener) return;
		const len = this.wasm.exports.io_get_output_len();
		if (len <= this.evalSeen) return;
		const text = this.readString(this.wasm.exports.io_get_output() + this.evalSeen, len - this.evalSeen);
		this.evalSeen = len;
		this.evalListener(text);
	}

	// The finished eval's output. Anything printed after it finished, by
	// other coroutines in the same tick, goes to the listeners.
	takeEvalOutput() {
		const len = this.wasm.exports.io_get_eval_output_len();
		const text = this.stdout + (len > 0 ? this.readString(this.wasm.exports.io_get_output(), len) : "");
		const listener = this.evalListener;
		this.evalListener = null;
		if (listener) {
			const seen = Math.min(this.evalSeen, len);
			const rest = this.stdout + (len > seen ? this.readString(this.wasm.exports.io_get_output() + seen, len - seen) : "");
			if (rest) listener(rest);
		}
		this.stdout = "";
		this.outputSeen = len;
		this.flushCallbackOutput();
		return text;
	}

	proxy(ioHandle) {
		return makeIoProxy(this, ioHandle);
	}

	// The bridge buffer as it is now. It moves when it grows and when the
	// wasm memory does, so take it afresh after anything that runs Io code.
	bridgeBuf() {
		const ptr = this.wasm.exports.io_get_bridge_buf();
		const size = ptr ? this.wasm.exports.io_get_bridge_buf_size() : 0;
		return { ptr, size, buf: new Uint8Array(this.memory.buffer, ptr, size) };
	}

	// A Writer to put values in for the VM; give it back with recycle().
	writer() {
		const w = this.spareWriter || new Writer();
		this.spareWriter = null;
		return w;
	}

	recycle(w) {
		this.spareWriter = w.reset();
	}

	encode(w, values) {
		return encode(this, w, values);
	}

	// Copy what a Writer holds into the bridge buffer, which the VM makes
	// large enough first. Returns the buffer's address.
	toBridge(w) {
		const ptr = w.length < 0x7fffffff ? this.wasm.exports.io_bridge_reserve(w.length) : 0;
		if (!ptr) {
			for (const h of w.handles) this.handles.release(h);
			throw new Error(`bridge error: not enough memory in the Io VM for a value of ${w.length} bytes`);
		}
		new Uint8Array(this.memory.buffer, ptr, w.length).set(w.bytes.subarray(0, w.length));
		return ptr;
	}

	// Put values in the bridge buffer, one after another.
	writeBridge(values) {
		const w = this.writer();
		try {
			this.toBridge(encode(this, w, values));
		} finally {
			this.recycle(w);
		}
	}

	readString(ptr, len) {
		return new TextDecoder().decode(new Uint8Array(this.memory.buffer, ptr, len));
	}

	writeString(bufPtr, maxLen, str) {
		const encoded = new TextEncoder().encode(str);
		const bytes = new Uint8Array(this.memory.buffer);
		const writeLen = Math.min(encoded.length, maxLen - 1);
		bytes.set(encoded.subarray(0, writeLen), bufPtr);
		bytes[bufPtr + writeLen] = 0; // null-terminate
		return writeLen;
	}
}

// The instance, with each exported function wrapped so that a trap in it,
// whichever way JS called in, stops the VM (Io.stopped). Other errors pass
// through as they are: an Io exit, or a JS exception from a callback.
function guardTraps(vm, instance) {
	const exports = {};
	for (const [name, value] of Object.entries(instance.exports)) {
		exports[name] = typeof value !== "function" ? value : (...args) => {
			try {
				return value(...args);
			} catch (e) {
				throw e instanceof WebAssembly.RuntimeError ? vm.stopped(e) : e;
			}
		};
	}
	return { exports };
}

async function instantiate(source, imports) {
	if (source instanceof WebAssembly.Module) {
		return WebAssembly.instantiate(source, imports);
	}
	if (source instanceof ArrayBuffer || ArrayBuffer.isView(source)) {
		return (await WebAssembly.instantiate(source, imports)).instance;
	}

	let response = source;
	if (typeof source === "string" || source instanceof URL) {
		const url = String(source);
		// Node's fetch can't read file: URLs (the default when loaded from disk)
		if (url.startsWith("file:")) {
			const { readFile } = await import("node:fs/promises");
			return (await WebAssembly.instantiate(await readFile(new URL(url)), imports)).instance;
		}
		response = await fetch(url);
	}
	response = await response;
	if (!response.ok) throw new Error(`couldn't load ${response.url}: ${response.status}`);

	try {
		return (await WebAssembly.instantiateStreaming(response.clone(), imports)).instance;
	} catch (e) {
		// Servers that don't send application/wasm
		if (!(e instanceof TypeError)) throw e;
		return (await WebAssembly.instantiate(await response.arrayBuffer(), imports)).instance;
	}
}
