// JS-side proxies for Io objects, and message sends into the VM.

import { deserialize, noteIoProxy } from "./serialize.js";

// An exception raised by Io code that JS called.
//   message   — the exception's error text
//   ioError   — the Io Exception object, as a proxy
//   backtrace — what Io prints for the exception when nothing catches it:
//               its type and message, then the calls that led to it. ""
//               if the VM could not say.
export class IoError extends Error {
	constructor(message, { ioError = null, backtrace = "" } = {}) {
		super(message);
		this.name = "IoError";
		this.ioError = ioError;
		this.backtrace = backtrace;
	}
}

export function makeIoProxy(vm, ioHandle) {
	// Use a function target so the Proxy is callable (enables apply trap).
	// This lets Io blocks be passed as JS callbacks (Promise.then, setTimeout, etc.)
	const fn = function() {};
	fn.__ioHandle = ioHandle;
	const proxy = new Proxy(fn, {
		get(target, prop) {
			if (prop === "__ioHandle") return target.__ioHandle;
			// Not a thenable: a Promise resolved with a proxy (the result
			// of an async function, or of io.call) would otherwise send the
			// Io object `then` and wait on it. To send an Io object the
			// message `then`, use io.send.
			if (prop === "then") return undefined;
			// JS code that is handed a function calls it with `apply` as
			// often as directly (Node's EventEmitter does), so these two
			// mean what they mean for any JS function: the Io object is
			// called, and `this` is not passed on. `call` stays the Io
			// message `call`.
			if (prop === "apply") {
				return (thisArg, args) => ioSend(vm, target.__ioHandle, "call", ...(args == null ? [] : Array.from(args)));
			}
			if (prop === "bind") {
				return (thisArg, ...bound) => (...args) => ioSend(vm, target.__ioHandle, "call", ...bound, ...args);
			}
			if (prop === Symbol.toPrimitive || prop === "valueOf" || prop === "toString") {
				return () => `[IoObject handle=${target.__ioHandle}]`;
			}

			// Return a function that sends a message to the Io object
			return (...args) => ioSend(vm, target.__ioHandle, String(prop), ...args);
		},

		set(target, prop, value) {
			ioSend(vm, target.__ioHandle, "setSlot", String(prop), value);
			return true;
		},

		apply(target, thisArg, args) {
			return ioSend(vm, target.__ioHandle, "call", ...args);
		},
	});

	// So that the proxy, handed back to Io, arrives as the object it stands for
	noteIoProxy(proxy, vm, ioHandle);
	if (vm.proxyRegistry) vm.proxyRegistry.register(proxy, ioHandle);
	return proxy;
}

// Write the arguments and the message name to the bridge buffer and call
// io_send or io_start. Returns the status and what Io left in the buffer.
function send(vm, exportName, ioHandle, messageName, args) {
	if (!vm.wasm) throw new Error("Io VM not loaded");

	// The message name goes in the bridge buffer right after the args, not in
	// the input buffer, which may still hold the source of an eval that is
	// calling back into JS. Io copies the name before it runs anything.
	const w = vm.writer();
	let status;
	try {
		vm.encode(w, args);
		const nameAt = w.length;
		w.raw(new TextEncoder().encode(messageName));
		const ptr = vm.toBridge(w);
		const nameLen = w.length - nameAt;
		// Io is running from here until the call returns
		status = vm.run(() => vm.wasm.exports[exportName](ioHandle, ptr + nameAt, nameLen, args.length));
	} finally {
		vm.recycle(w);
	}

	const reply = deserialize(vm, vm.bridgeBuf().buf, 0);

	// Output printed by callbacks that run outside an eval (event handlers,
	// timers) goes to onOutput listeners.
	vm.flushCallbackOutput();
	if (vm.evalDepth === 0) {
		vm.schedule(); // the send ran a scheduler tick
		vm.checkExit();
	}
	return { status, reply };
}

function sendFailed(vm, { status, reply }, withBacktrace) {
	if (status < 0) return new Error("Io message send failed: no such Io object");
	if (!reply.error) return new Error("Io message send failed");

	const { message, handle } = reply.error;
	if (!handle) return new IoError(message);

	// The proxy holds the exception's handle, and releases it when collected
	const ioError = vm.proxy(handle);
	let backtrace = "";
	if (withBacktrace) {
		try {
			const sent = send(vm, "io_send", handle, "backTraceString", []);
			if (sent.status === 0 && typeof sent.reply.value === "string") backtrace = sent.reply.value;
		} catch (e) {
			// It stays ""
		}
	}
	return new IoError(message, { ioError, backtrace });
}

// Send a message and return what the Io code returns. An Io exception is
// thrown as an IoError.
export function ioSend(vm, ioHandle, messageName, ...args) {
	const sent = send(vm, "io_send", ioHandle, messageName, args);
	if (sent.status !== 0) throw sendFailed(vm, sent, true);
	return sent.reply.value;
}

// Send a message that nothing waits on: it runs as a coroutine of its own
// and JS gets nothing back (see io_start, and Io.call, which uses it).
export function ioStart(vm, ioHandle, messageName, ...args) {
	const sent = send(vm, "io_start", ioHandle, messageName, args);
	if (sent.status !== 0) throw sendFailed(vm, sent, false);
}
