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
	 * method sends a message.
	 */
	readonly lobby: any;

	/**
	 * Send a message to the Io object behind a handle. If the Io code waits,
	 * this returns null and the code finishes later.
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

	/** Stop the VM. A pending eval resolves with status -1. */
	dispose(): void;
}
