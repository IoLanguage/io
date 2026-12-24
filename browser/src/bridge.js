// The `js` import module: calls from Io into JS, plus the handle table they share.

import { deserialize, TYPE_ERROR, ioProxyInfo, noteIoPromise, forgetIoPromise } from "./serialize.js";
import { IoError } from "./proxy.js";

// JS holds real object references; WASM only sees integer handles.
export class HandleTable {
	constructor() {
		this.map = new Map();
		this.next = 1;
	}

	register(obj) {
		if (obj == null) return 0;
		const h = this.next++;
		this.map.set(h, obj);
		return h;
	}

	get(h) {
		return this.map.get(h) || null;
	}

	release(h) {
		this.map.delete(h);
	}

	clear() {
		this.map.clear();
	}
}

// The arguments Io wrote to the bridge buffer for a call into JS
function readArgs(vm, argc) {
	const { buf } = vm.bridgeBuf();
	const args = [];
	let offset = 0;
	for (let i = 0; i < argc; i++) {
		const r = deserialize(vm, buf, offset);
		args.push(r.value);
		offset = r.offset;
	}
	return args;
}

// Leave an error in the bridge buffer for Io to raise: the C side looks for
// TYPE_ERROR there. Returns -1, the status of a failed call.
function writeError(vm, error) {
	const message = error instanceof Error ? error.message : String(error);
	const w = vm.writer();
	try {
		w.u8(TYPE_ERROR);
		w.text(message);
		w.i32(0);   // no handle
		vm.toBridge(w);
	} catch (e) {
		// Not even room for the message
		const { buf } = vm.bridgeBuf();
		if (buf.length >= 9) buf.set([TYPE_ERROR, 0, 0, 0, 0, 0, 0, 0, 0]);
	} finally {
		vm.recycle(w);
	}
	return -1;
}

export function createJsImports(vm) {
	return untilStopped(vm, {
		// js_call(handle, namePtr, nameLen, argc) — property get (0 args) or method call (1+ args)
		js_call(handle, namePtr, nameLen, argc) {
			try {
				const obj = vm.handles.get(handle);
				if (obj == null) return writeError(vm, "js_call: invalid handle");

				// Everything Io sent is read before any JS runs: that JS may
				// call back into Io, which reuses the buffer and can move it
				const name = vm.readString(namePtr, nameLen);
				const args = readArgs(vm, argc);
				const prop = obj[name];

				let result;
				if (argc > 0) {
					// Method call: obj.name(args...)
					if (typeof prop !== "function") return writeError(vm, `${name} is not a function`);
					result = prop.apply(obj, args);
				} else {
					// Property get: if function, auto-call with 0 args
					result = typeof prop === "function" ? prop.call(obj) : prop;
				}

				vm.writeBridge([result]);
				return 0;
			} catch (e) {
				return writeError(vm, e);
			}
		},

		// js_get_prop(handle, namePtr, nameLen) — pure property get, never auto-call
		js_get_prop(handle, namePtr, nameLen) {
			try {
				const obj = vm.handles.get(handle);
				if (obj == null) return writeError(vm, "js_get_prop: invalid handle");

				vm.writeBridge([obj[vm.readString(namePtr, nameLen)]]);
				return 0;
			} catch (e) {
				return writeError(vm, e);
			}
		},

		// js_set_prop(handle, namePtr, nameLen) — value already in bridge_buf
		js_set_prop(handle, namePtr, nameLen) {
			try {
				const obj = vm.handles.get(handle);
				if (obj == null) return writeError(vm, "js_set_prop: invalid handle");
				const name = vm.readString(namePtr, nameLen);
				obj[name] = readArgs(vm, 1)[0];
				return 0;
			} catch (e) {
				return writeError(vm, e);
			}
		},

		// js_call_func(handle, argc) — invoke handle as function, args in bridge_buf
		js_call_func(handle, argc) {
			try {
				const fn = vm.handles.get(handle);
				if (typeof fn !== "function") return writeError(vm, "js_call_func: not a function");

				vm.writeBridge([fn(...readArgs(vm, argc))]);
				return 0;
			} catch (e) {
				return writeError(vm, e);
			}
		},

		// js_typeof(handle, buf, sz) — write typeof string to buf, return length
		js_typeof(handle, buf, sz) {
			return vm.writeString(buf, sz, typeof vm.handles.get(handle));
		},

		// js_get_global() — register globalThis, return handle
		js_get_global() {
			return vm.handles.register(globalThis);
		},

		// js_release(h) — release handle
		js_release(h) {
			vm.handles.release(h);
		},

		// js_watch_promise(promiseHandle, futureIoHandle) — wire .then()/.catch() on a Promise
		js_watch_promise(promiseHandle, futureIoHandle) {
			const promise = vm.handles.get(promiseHandle);
			if (!promise || typeof promise.then !== "function") return;

			const settle = (exportName, value) => {
				if (!vm.wasm) return; // disposed while pending
				try {
					vm.writeBridge([value]);
				} catch (e) {
					// The value can't cross (a cycle, say): the coroutines
					// waiting must still hear that the Promise has settled
					exportName = "io_reject_future";
					vm.writeBridge([e.message]);
				}
				vm.wasm.exports[exportName](futureIoHandle);
				// Coroutines awaiting this Promise are runnable again
				vm.pump();
			};
			promise.then(
				(value) => settle("io_resolve_future", value),
				(error) => settle("io_reject_future", error instanceof Error ? error.message : String(error)),
			);
		},

		// js_new_promise(ioHandle) — an Io Future is on its way to JS: make
		// the Promise that stands for it and return its handle. ioHandle is
		// the Io object that is crossing (the Future, or its proxy).
		js_new_promise(ioHandle) {
			let resolve, reject;
			const promise = new Promise((res, rej) => {
				resolve = res;
				reject = rej;
			});
			const handle = vm.handles.register(promise);
			const entry = { promise, resolve, reject, ioHandle, asked: false, settled: false };
			vm.futures.set(handle, entry);
			vm.futureEntries.set(promise, entry);
			// Both are messages to the Io Future (see vm.cancelFuture).
			// They are on this Promise only: what then() returns has neither.
			promise.cancel = () => vm.cancelFuture(promise);
			promise.timeout = (ms) => vm.cancelFuture(promise, ms);
			noteIoPromise(promise, vm, ioHandle);
			return handle;
		},

		// js_settle_promise(promiseHandle, how, argc) — that Future has
		// settled; what it settled with is in the bridge buffer.
		//   how 0: resolved, with one value
		//   how 1: rejected by an Io exception: its message, its backtrace, the exception
		//   how 2: its result can't cross the bridge: the reason
		js_settle_promise(promiseHandle, how, argc) {
			const entry = vm.futures.get(promiseHandle);
			if (!entry) return;
			entry.settled = true;
			vm.futures.delete(promiseHandle);
			forgetIoPromise(entry.promise);

			let args;
			try {
				args = readArgs(vm, argc);
			} catch (e) {
				entry.reject(e);
				return;
			}
			// The Io object was held for the Promise's round trip back to Io
			if (vm.wasm) vm.wasm.exports.io_release(entry.ioHandle);

			if (how === 0) {
				entry.resolve(args[0]);
			} else if (how === 1) {
				const [message, backtrace, ioError] = args;
				entry.reject(new IoError(typeof message === "string" ? message : "Io error", {
					ioError: ioProxyInfo(ioError) ? ioError : null,
					backtrace: typeof backtrace === "string" ? backtrace : "",
				}));
			} else {
				entry.reject(new Error(typeof args[0] === "string" ? args[0] : "bridge error: the result can't be sent to JS"));
			}
		},

		// js_new_function(codePtr, codeLen) — create Function from code string, return handle
		js_new_function(codePtr, codeLen) {
			try {
				return vm.handles.register(new Function(vm.readString(codePtr, codeLen)));
			} catch (e) {
				writeError(vm, e);
				return 0;
			}
		},
	});
}

// Each import, made to throw once the VM has stopped (Io.stopped). A trap in
// a call nested in an import (Io calls JS, which calls back into Io) stops
// the VM, and the frames of the Io code that called out must not run on:
// throwing from the import unwinds them. Without this the import would
// return, with the error made into an Io exception or swallowed by JS.
function untilStopped(vm, imports) {
	for (const [name, fn] of Object.entries(imports)) {
		imports[name] = (...args) => {
			const result = fn(...args);
			if (vm.stoppedError) throw vm.stoppedError;
			return result;
		};
	}
	return imports;
}
