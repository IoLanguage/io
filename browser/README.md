# Io Browser REPL

The Io language VM running in the browser via WebAssembly. Type Io expressions, see results immediately. State persists between evaluations — variables, methods, and objects survive across inputs.

## Quick start

```bash
make browser   # build browser/io_browser.wasm (requires wasi-sdk)
make serve     # start local server on http://localhost:8000
```

Open http://localhost:8000 in your browser.

## Try it

```
"hello world" println
1 + 2
x := 42
x * 2
list(1, 2, 3) map(x, x * x)
Dog := Object clone do(name ::= nil; speak := method(name .. " says woof"))
Dog clone setName("Rex") speak
```

## How it works

The VM is compiled as a WASM **reactor module** (`-mexec-model=reactor`) — instead of running `main()` and exiting, it exports functions that JS calls repeatedly:

| Export | Purpose |
|--------|---------|
| `io_init()` | Create and initialize the Io VM (call once) |
| `io_abi_version()` | A number the JS module checks, so a build that doesn't match it is refused |
| `io_reserve_input(size)` | Make room for that much code; returns where to write it |
| `io_eval_input()` | Evaluate the code in the input buffer |
| `io_get_output()` | Pointer to captured output string |
| `io_get_output_len()` | Length of captured output |
| `io_set_time_slice_ms(ms)` | Longest Io runs before returning to JS (0 = until it waits) |
| `io_interrupt()` | Stop the eval in progress |
| `io_background_busy_ms()` | How long background code has run without waiting |
| `io_interrupt_background()` | Stop the background coroutine doing that |
| `io_has_exited()`, `io_exit_code()` | Whether Io has called `System exit`, and with what code |

All Io output (`write`, `writeln`, `println`) is redirected to an in-memory buffer via the VM's `printCallback` mechanism. If an expression produces no printed output but returns a non-nil value, the REPL displays it as `==> <value>`.

The JS side (`src/`) provides a minimal WASI shim — just enough for the VM to run without filesystem or process access — plus the Io↔JS bridge.

## Using Io from JavaScript

`src/index.js` is an ES module that works in browsers and Node, with no DOM dependency:

```js
import { Io } from "./src/index.js";

const io = await Io.load();          // or Io.load({ wasm: urlOrBytesOrModule })

const { status, output } = await io.eval('list(1, 2, 3) map(x, x * x) sum');
// status 0, output "==> 14\n"

io.lobby.fetch = globalThis.fetch;   // put a JS value in an Io slot
await io.eval('JS get("Promise") resolve(42) await');   // settles once the Promise does

io.onOutput(text => console.log(text));   // output from Io callbacks run by timers, events…
io.dispose();
```

- `eval` resolves to `{ status, output }`: status 0 on success, 1 on an Io exception, -1 if the VM couldn't run the code. Evals run one at a time, in call order.
- Io never blocks the JS thread. An eval that waits (`wait(1)`, a JS Promise, an actor future) resolves when it finishes, and Io coroutines and actors keep running between evals, driven by JS timers.
- `io.eval(code, { onOutput })` also delivers the eval's output as it is produced: what it prints while it runs, then the rest when it ends. The pieces add up to `output`. The REPL uses this to show a long eval's output live.
- `io.lobby` is a proxy for the Lobby: setting a property sets a slot, calling a method sends a message.
- `await io.call(io.lobby, "name", ...args)` sends a message and resolves with the result once the Io code has finished, however long it waits; see below.
- An Io exception from a call or a send is thrown as an `IoError`: `message` is the error text, `backtrace` is what Io prints for it (the error and the calls that led to it), and `ioError` is the Io Exception object.
- `io.onExit(code => ...)` is called once if Io code calls `System exit`.
- Each `Io.load()` makes an independent VM, so a page can run several.
- `Io.load({ timeSlice: 50 })` keeps the page live during long-running code, and `io.interrupt()` stops an eval; see below.
- With no argument, `Io.load()` loads `io_browser.wasm` from this folder.

### Values across the bridge

- Numbers, strings, booleans, `nil`/`null`, BigInts, Lists and arrays, Maps, and numeric Sequences and typed arrays are copied. Anything else crosses by reference: an Io object reaches JS as a proxy, a JS object reaches Io as a `JSObject`, and either goes back as itself.
- A value can be any size. The buffer values cross in grows to fit, and source given to `eval` is not limited either. (Both were 64 KiB.)
- Text is text on both sides. A JS string arrives as Io holds a literal of the same text, so `size` counts characters and the two compare equal; an Io string with characters outside ASCII reaches JS intact.
- A value that can't be sent is an error on the side that sent it: a List or array that contains itself, one nested more than 64 deep, a JS Symbol, or more than 32 arguments in a call from Io to JS.
- An error thrown by JS reaches Io as an exception whose error is `JS error: ` and the JS message, whether it came from a method, a property get or set, or a function call.
- A proxy answers any property name with a function that sends that message, with three exceptions. `then` is `undefined`, so that a Promise can resolve to a proxy. `apply` and `bind` do what they do for any JS function, because JS code that is handed a callback often calls it that way (Node's `EventEmitter` does): they call the Io object, as `proxy(...)` does, and `this` is not passed on. To send an Io object one of these names as a message, use `io.send(proxy.__ioHandle, "then", ...)`. `call` is not an exception: `proxy.call(a, b)` sends the Io message `call` with both arguments.

### Calling Io and waiting for the answer

```js
await io.eval('slowDouble := method(n, wait(0.1); n * 2)');
const n = await io.call(io.lobby, "slowDouble", 21);   // 42, once the Io code has finished

try {
  await io.call(io.lobby, "noSuchMethod");
} catch (e) {
  e.message;     // "Object does not respond to 'noSuchMethod'"
  e.backtrace;   // what Io prints for the error, as text
}
```

- `io.lobby.slowDouble(21)` is a plain JS call: it returns what the Io code returns, and `null` as soon as the code waits. `io.call` returns a Promise for the result instead, so the code can wait on anything Io can wait on.
- The target is any Io object as a proxy: `io.lobby`, or one an earlier call returned.
- Each call runs as its own coroutine. Several can be in progress at once, alongside an eval, and they take turns wherever they wait. With a `timeSlice`, one that runs a long time is paused like any other code.
- What a call prints goes to `onOutput` listeners, before the Promise settles (or into the output of an eval that is running).
- A call rejects with an `IoError` if the code raises, including an exception after a wait, and if `interruptBackground()` stops it. It rejects with an ordinary `Error` if the VM exits or is disposed first.
- A call whose code pauses with nothing due to wake it stays pending, since a later call may be what wakes it.
- New in this release and lightly used so far. Measured in Node on Apple Silicon: about 29,000 calls a second for a method that adds two numbers, against 62,000 for the plain call.

### Coroutines and waiting

```js
await io.eval('wait(1); "done"');                       // resolves after a second; the page stays live
await io.eval('Worker := Object clone do(job := method(n, wait(0.1); n * 2))');
await io.eval('a := Worker futureSend(job(1)); b := Worker futureSend(job(2)); (a + 1) + (b + 1)');   // actors, "==> 8"
await io.eval('coroDoLater(loop(wait(1); "tick" println))');   // keeps running; output goes to onOutput
```

- A JS call into Io from the event loop (`io.lobby.foo()`, an Io block used as an event handler or timer callback) may wait too. If it does, JS gets `null` straight away and the Io code finishes later.
- Output printed while no eval is running (by background coroutines, and by calls from JS) goes to `onOutput` listeners and is then dropped; the VM doesn't keep it.
- An exception that ends a background coroutine is printed, once (to the eval in progress, or to `onOutput`). The coroutine sends itself `handleException(e)`, whose default prints; give a coroutine its own to do something else, or set it to nil to read `coro exception` yourself. An exception from a JS call into Io is thrown in JS and not printed, unless the Io code had waited, when JS already has `null`.
- Code can't wait where its caller needs the result immediately: an Io block that JS calls synchronously during an Io call (`someArray map(block(...))`), or the comparison block given to `sortBy` or `sortInPlaceBy`, which runs inside the sort itself. Waiting there raises an Io exception, which can be caught like any other; the code can then go on and wait where waiting is allowed. Loops (`for`, `while`, `loop`, `repeat`, `foreach` on a List, Map or Sequence), `map`, `select`, `detect`, `reduce`, `perform`, `do`, `lexicalDo`, `interpolate`, `sortInPlace(expression)`, `call evalArgAt`, the arguments of `list(...)` and an object's `init` can all wait.
- An eval that is paused with nothing due to wake it (no coroutine, timer or Promise) fails with "nothing left to resume".
- `System exit` ends the VM, whichever coroutine calls it. The eval in progress resolves with status 1 and "the Io VM has exited (System exit, code N)", later evals resolve with status -1 and the same message, calls into Io (`io.lobby.foo()`) throw, and background coroutines stop. `io.exitCode` is the code, or null while the VM is alive, and `io.onExit(listener)` calls `listener(code)` when it happens. Calls made with `io.call` that are still waiting reject. Nothing happens to the page or the Node process; call `Io.load()` for a new VM.

### Long-running code and Stop

```js
const io = await Io.load({ timeSlice: 50 });   // milliseconds
const result = io.eval("loop(nil)");
io.interrupt();                                // result resolves: status 1, "Exception: interrupted"
```

- By default, Io code that never waits runs until it finishes, and no JS runs meanwhile: the page is frozen, as it would be by a JS loop.
- With a `timeSlice`, the VM hands control back to JS whenever Io has run that long, and carries on from a timer. The page stays live during a long eval, and other Io coroutines get turns too. The cost is that JS timers and event handlers can now run partway through an eval, where before they ran only when it waited. Loops, method calls and recursion can all be paused this way; a single long-running primitive (sorting a huge list) can't.
- `io.interrupt()` stops the eval in progress with an "interrupted" error and returns true, or returns false if none is running. `try` can't catch it. It stops an eval that is waiting (`wait(60)`, a Promise that never settles) with or without a time slice; stopping one that never waits needs a time slice, since otherwise your JS doesn't get to run.
- It stops only the eval. Coroutines the eval started (`coroDoLater`, actors) keep running.
- Background code that never waits, such as `coroDoLater(loop(nil))`, is sliced too, so the page stays live, and it keeps running: nothing stops it automatically. `io.backgroundBusy` says how many milliseconds it has been going (0 if nothing is), `io.onBackgroundBusy(listener)` calls `listener(true)` once that passes a second and `listener(false)` when it ends, and `io.interruptBackground()` stops the coroutine responsible with an "interrupted" error that `try` can't catch.
- Only a coroutine that uses up time slice after time slice without waiting or yielding counts. One that waits (`wait`, a Promise, an actor waiting for messages) or yields between bursts of work is never reported and never stopped, however long it has been running, and `interruptBackground()` returns false and does nothing when there is no busy coroutine. A coroutine doing a long stretch of real work looks the same as a runaway one, which is why stopping is left to the caller.
- A JS call into Io (`io.lobby.foo()`, an event handler) is never paused by the time slice: JS is waiting for its result.
- The REPL page loads its VM with a 50 ms time slice. Its EVAL button reads STOP while code is running, and Ctrl-C in the input does the same. A separate STOP BACKGROUND CODE button appears only while background code has been busy for a second.

## Built on this

- [io-nodejs](https://github.com/on-the-ground/io-nodejs) (a separate project): a pool of Io VMs in Node worker threads, with a job queue, per-key ordering, deadlines and replacement of stuck workers.

## Tests

```bash
make check-browser-node   # the module in Node (no browser)
make check-browser        # that, plus test.html in headless Chromium via Playwright
```

`make check-browser` installs the `playwright` module if it is missing, and Playwright then wants its own Chromium build. To use a Chromium or Chrome that is already installed, set `IO_CHROMIUM` to its path:

```bash
IO_CHROMIUM=/path/to/chrome make check-browser
```

CI runs both.

## Files

- `io_browser.c` — C entry point with exported functions
- `src/` — the JS module: `vm.js` (class `Io`), `bridge.js` (calls from Io into JS), `proxy.js` (JS proxies for Io objects), `serialize.js` (bridge wire format), `wasi.js`
- `repl/repl.js` — the REPL UI, used by `index.html` and `/repl/`
- `test/vm.test.mjs` — Node tests for the module
- `npm/` — the `@iolanguage/io` package: its `package.json`, README and types. `make npm-package` stages it in `build/npm/` with `src/` and the wasm; `make check-npm-package` packs, installs and smoke-tests it. The Release workflow publishes it on a release tag, by npm trusted publishing (no token).
- `index.html` — UI
- `io_browser.wasm` — built artifact (gitignored; the Pages workflow builds it for deploys)

The site's public Live Interpreter at `/repl/` imports `src/index.js` and
`repl/repl.js` from this folder. The module finds `io_browser.wasm` relative to
its own URL, so keep the wasm next to `src/`.
