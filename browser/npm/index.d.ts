// Types for @iolanguage/io.

export interface EvalResult {
	/** 0 on success, 1 on an Io exception, -1 if the VM couldn't run the code. */
	status: number;
	/** Printed output followed by the result ("==> value\n"), or the error message. */
	output: string;
}

export interface EvalOptions {
	/**
	 * Receives the eval's output as it is produced: what it prints while it
	 * runs, then the rest when it ends (the "==> value" line or the error).
	 * The pieces add up to the result's `output`.
	 */
	onOutput?: (text: string) => void;
}

export type WasmSource =
	| string
	| URL
	| Response
	| Promise<Response>
	| ArrayBuffer
	| ArrayBufferView
	| WebAssembly.Module;

export interface LoadOptions {
	/** Where to load the VM from. Defaults to the package's io_browser.wasm. */
	wasm?: WasmSource;
	/**
	 * The longest Io code runs before the page (or Node's event loop) gets a
	 * turn, in milliseconds. By default code runs until it waits or finishes.
	 * With a time slice, JS timers and event handlers can run partway through
	 * a long eval, and `interrupt()` can stop one that never waits.
	 */
	timeSlice?: number;
}

/**
 * An exception raised by Io code that JS called, from a proxy call, `send`
 * or `call`.
 */
export class IoError extends Error {
	name: "IoError";
	/** The Io Exception object, as a proxy; null if the VM gave none. */
	ioError: any;
	/**
	 * What Io prints for the exception when nothing catches it: its type and
	 * message, then the calls that led to it. "" if the VM could not say.
	 */
	backtrace: string;
}

/**
 * A Promise that stands for an Io Future: what `asyncCall` returns, and what
 * an Io Future becomes when Io hands it to JS. `cancel` and `timeout` are on
 * this Promise only; the one `then()` returns has neither.
 */
export interface IoPromise<T> extends Promise<T> {
	/**
	 * End this call and nothing else. A call that has not started never
	 * runs, and the Promise rejects at once. In one that is running, Io
	 * raises a `Future Cancelled` exception where the code is waiting, so
	 * its own handlers run, and the Promise rejects when the code has ended,
	 * whatever it then did. Code that never waits runs to its end and its
	 * result is dropped. Rejects with an `IoError` whose `ioError` is the
	 * exception. Does nothing once the Promise has settled. Returns the
	 * Promise.
	 */
	cancel(): this;
	/**
	 * Cancel, as `cancel()` does, if the Promise has not settled `ms`
	 * milliseconds from now. The exception is a `Future Timeout`, a kind of
	 * `Future Cancelled`. The time counts the wait in the target's queue.
	 * Throws a `TypeError` unless `ms` is a number, 0 or more. Returns the
	 * Promise.
	 */
	timeout(ms: number): this;
}

export class Io {
	/** Load and start a new, independent VM. */
	static load(options?: LoadOptions): Promise<Io>;

	/**
	 * Evaluate Io source. Resolves once the code has finished, including code
	 * that waits (on JS Promises, `wait`, actor futures); Io never blocks the
	 * JS thread. Evals run one at a time, in call order.
	 */
	eval(code: string, options?: EvalOptions): Promise<EvalResult>;

	/**
	 * The Lobby as a JS proxy: setting a property sets a slot, calling a
	 * method sends a message and returns what the Io code returns. The code
	 * may not wait: a wait in it raises an Io exception, which is thrown here
	 * as an `IoError` if the Io code doesn't catch it (use `asyncCall` for
	 * code that waits). A result that is an Io Future, which is what
	 * `obj futureSend(msg)` returns, arrives as a Promise. A proxy's `then`
	 * is undefined, so that a Promise can resolve to one, and its `apply` and
	 * `bind` are a JS function's, so that an Io block works as a callback
	 * wherever JS calls one.
	 */
	readonly lobby: any;

	/**
	 * Send a message to an Io object (a proxy, such as `io.lobby`) and
	 * return a Promise for the answer. The Io code may wait (on `wait`, a JS
	 * Promise, an actor future). Resolves with what it returns once it has
	 * finished. Rejects with an `IoError` if the code raises, and with an
	 * `Error` if the call can't be made or the VM exits or is disposed
	 * first; it never throws.
	 *
	 * It is an actor send, `target futureSend(name(args))` in Io: calls to
	 * one Io object run one after the other, in the order they were made,
	 * and calls to different objects overlap. What a call prints goes to
	 * `onOutput` listeners, or into the output of an eval running at the
	 * time.
	 */
	asyncCall(target: any, messageName: string, ...args: unknown[]): IoPromise<unknown>;

	/**
	 * The old name of `asyncCall`. Two calls to the same Io object no longer
	 * run at the same time, as they did under this name.
	 * @deprecated Use `asyncCall`.
	 */
	call(target: any, messageName: string, ...args: unknown[]): IoPromise<unknown>;

	/**
	 * Send a message to the Io object behind a handle (`proxy.__ioHandle`)
	 * and return what the Io code returns. The code may not wait, as for a
	 * call through a proxy. An Io exception is thrown as an `IoError`.
	 */
	send(handle: number, messageName: string, ...args: unknown[]): unknown;

	/**
	 * Stop the eval in progress: it resolves with status 1 and an
	 * "interrupted" error, which Io's `try` can't catch. Returns false if no
	 * eval is running. Code that never waits can only be stopped if the VM was
	 * loaded with a `timeSlice`.
	 */
	interrupt(): boolean;

	/**
	 * The code Io gave to `System exit`, or null if it hasn't called it. Exit
	 * ends the VM: the eval in progress resolves with status 1 and an error
	 * saying so, later evals resolve with status -1, and calls into Io throw.
	 * Load a new VM to carry on.
	 */
	readonly exitCode: number | null;

	/**
	 * `listener(code)` once, when Io code calls `System exit`; at once if it
	 * already has. Returns a function that unsubscribes.
	 */
	onExit(listener: (code: number) => void): () => void;

	/**
	 * How long background code (coroutines other than the eval) has been
	 * running without waiting, in milliseconds; 0 if it isn't. Needs a
	 * `timeSlice`. Code that waits or yields between bursts of work doesn't
	 * count.
	 */
	readonly backgroundBusy: number;

	/**
	 * Stop the background coroutine that is running without waiting: it ends
	 * with an "interrupted" error, reported through `onOutput` (or in the output
	 * of an eval running at the time). Returns false,
	 * and does nothing, if `backgroundBusy` is 0. Coroutines that wait are
	 * never stopped by this.
	 */
	interruptBackground(): boolean;

	/**
	 * `listener(true)` once background code has been busy for a second,
	 * `listener(false)` when it no longer is. Returns a function that
	 * unsubscribes.
	 */
	onBackgroundBusy(listener: (busy: boolean) => void): () => void;

	/**
	 * Receive output printed outside an eval, by Io callbacks run from timers,
	 * event handlers and so on. Returns a function that unsubscribes.
	 */
	onOutput(listener: (text: string) => void): () => void;

	/** Stop the VM. A pending eval resolves with status -1, and pending calls reject. */
	dispose(): void;
}
