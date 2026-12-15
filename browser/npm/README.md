# @iolanguage/io

The [Io programming language](https://iolanguage.org) VM, compiled to WebAssembly. It runs in browsers and in Node, with no dependencies, and Io code can call JavaScript and await its Promises.

```sh
npm install @iolanguage/io
```

```js
import { Io } from "@iolanguage/io";

const io = await Io.load();

const { status, output } = await io.eval('list(1, 2, 3) map(x, x * x) sum');
// status 0, output "==> 14\n"
```

## Calling between Io and JavaScript

```js
// Put JS values in Io slots, and send Io messages from JS
io.lobby.greeting = "hello from JS";
await io.eval('double := method(x, x * 2)');
io.lobby.double(21);   // 42

// Io reaches JS globals through JS, and can await Promises
await io.eval('JS Math sqrt(16)');                     // "==> 4\n"
await io.eval('JS fetch("/data.json") await json await');

// Send a message. A plain call returns the result; asyncCall returns a
// Promise, and its Io code may wait
await io.eval('double := method(x, x * 2); slowDouble := method(x, wait(0.1); x * 2)');
io.lobby.double(21);                               // 42
await io.asyncCall(io.lobby, "slowDouble", 21);    // 42

// Output printed by Io callbacks run later (timers, event handlers)
io.onOutput(text => console.log(text));
await io.eval('JS setTimeout(block("tick" println), 100)');
```

- `eval` resolves to `{ status, output }`: status 0 on success, 1 on an Io exception, -1 if the VM couldn't run the code. Evals run one at a time, in call order.
- `io.eval(code, { onOutput: text => ... })` also delivers the eval's output as it is produced, for code that runs or waits a long time. The pieces add up to `output`.
- `io.lobby` is a proxy for the Lobby: setting a property sets a slot, calling a method sends a message.
- `io.lobby.name(...)` returns what the Io code returns, and the code may not wait: a wait in it raises an Io exception, which reaches JS as an `IoError` if the Io code doesn't catch it. (In `2026.12.09` and earlier the call returned `null` at the wait.)
- `io.asyncCall(target, name, ...args)` returns a Promise for the result, and the Io code may wait. It is an actor send, `target futureSend(name(args))` in Io: calls to one Io object run one after the other, and calls to different objects overlap. It always returns a Promise and never throws; the Promise rejects with an `IoError` if the code raises. What a call prints goes to `onOutput`. `io.call` is the old name. New and lightly used so far.
- The Promise from `asyncCall` has `cancel()` and `timeout(ms)`. Either ends that one call: Io raises a `Future Cancelled` (or `Future Timeout`) exception where the code is waiting, and the Promise rejects with an `IoError` when the code has ended. A call that has not started never runs.
- An Io Future (what `obj futureSend(msg)` returns) reaches JS as a Promise, as a JS Promise reaches Io as a Future. A method that needs to wait can return one from a plain call.
- An Io exception from a call or a send is thrown as an `IoError` (also exported): `message` is the error text, `backtrace` is what Io prints for it, the error and the calls that led to it, and `ioError` is the Io Exception object.
- Values of any size cross between Io and JS, and source of any size can be given to `eval`. Text with characters outside ASCII crosses intact in both directions.
- Each `Io.load()` makes an independent VM.
- `io.interrupt()` stops the eval in progress with an "interrupted" error.
- `System exit` ends the VM, not the page or the Node process: the eval in progress resolves with status 1, later evals with status -1, and `io.exitCode` gives the code (null while the VM is alive). `io.onExit(code => ...)` is called when it happens, and calls still waiting reject. Call `Io.load()` for a new VM.
- `io.interruptBackground()` stops a background coroutine (one started with `coroDoLater`, or an actor) that is running without ever waiting. Nothing stops such code automatically: `io.backgroundBusy` and `io.onBackgroundBusy(listener)` report it, and coroutines that wait or yield are never reported or stopped. Needs a `timeSlice`.
- `Io.load({ timeSlice: 50 })` makes Io hand control back to JS whenever it has run for 50 ms, so a page stays live during long-running code and `interrupt()` can stop a loop that never waits. Without it, code runs until it waits or finishes, and JS timers and event handlers never run partway through an eval. With it, other Io coroutines can also run between any two messages of Io code that doesn't wait; mark a method with `setNoSlice(true)` to keep it in one piece.
- `io.dispose()` stops a VM.

## Coroutines, actors and waiting

Io never blocks the JS thread. An eval that waits resolves when it finishes, and Io's coroutines and actors keep running between evals, driven by JS timers.

```js
await io.eval('wait(1); "done"');   // resolves after a second
await io.eval('Worker := Object clone do(job := method(n, wait(0.1); n * 2))');
await io.eval('a := Worker futureSend(job(1)); b := Worker futureSend(job(2)); (a + 1) + (b + 1)');   // "==> 8\n"
await io.eval('coroDoLater(loop(wait(1); "tick" println))');   // runs on; output goes to onOutput
```

An Io block that JS calls (an event handler, a timer callback) is a plain call and may not wait; waiting there raises an Io exception. A handler that needs to wait queues the work, `Handler call := method(event, self asyncSend(clicked(event)); nil)`, or returns a Future. The repository's `browser/README.md` has more.

## Loading the wasm

With no argument, `Io.load()` loads the package's `io_browser.wasm` using `new URL("../io_browser.wasm", import.meta.url)`, which Node and bundlers such as Vite and webpack resolve on their own. To serve it from somewhere else, pass a URL, a `Response`, bytes or a compiled `WebAssembly.Module`:

```js
const io = await Io.load({ wasm: "/assets/io_browser.wasm" });
```

The file is also exported as `@iolanguage/io/io_browser.wasm`. Use the one that came with the package: `Io.load()` refuses a build whose interface doesn't match the module's.

## More

- [Io language guide](https://iolanguage.org)
- [Source, and how the JS bridge works](https://github.com/IoLanguage/io/tree/master/browser)
- [io-nodejs](https://github.com/on-the-ground/io-nodejs), a separate project built on this package: a pool of Io VMs in Node worker threads, with a job queue, per-key ordering and deadlines

BSD-3-Clause license.
