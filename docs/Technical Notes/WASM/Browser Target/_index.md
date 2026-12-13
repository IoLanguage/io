# Browser Target

Io runs in browsers and in Node.js as a WebAssembly module, `io_browser.wasm`, loaded and driven by a JavaScript module. It is a separate build from the command-line VM (`io_static`, a WASI program run under wasmtime). Both compile the same VM source; the browser build has no `main()` and adds the Io↔JavaScript bridge.

This page describes how the build is put together. For the JavaScript API, with examples, see [`browser/README.md`](https://github.com/IoLanguage/io/blob/master/browser/README.md). The module is on npm as [`@iolanguage/io`](https://www.npmjs.com/package/@iolanguage/io).

## Building

```bash
make browser             # build browser/io_browser.wasm
make serve               # serve the REPL at http://localhost:8000
make check-browser-node  # test the JS module in Node
make check-browser       # that, plus browser/test.html in headless Chromium
```

Requires [wasi-sdk](https://github.com/WebAssembly/wasi-sdk) to compile, [Node.js](https://nodejs.org/) for the tests, and Playwright for the Chromium test.

## Architecture

```
┌────────────────────────────────────────────────┐
│  Browser or Node (JS)                          │
│                                                │
│  browser/src/ (ES module, no DOM dependency)   │
│  ├── vm.js         class Io: load, eval, call  │
│  ├── bridge.js     calls from Io into JS       │
│  ├── proxy.js      JS proxies for Io objects   │
│  ├── serialize.js  values across the bridge    │
│  └── wasi.js       WASI shim                   │
│                                                │
│  ┌──────────────────────────────────────────┐  │
│  │  WebAssembly (io_browser.wasm)           │  │
│  │                                          │  │
│  │  io_browser.c     init, eval, scheduler  │  │
│  │  io_js_bridge.c   JSObject, handles      │  │
│  │  io_future.c      JS Promises in Io      │  │
│  │  iovm/*           the Io VM              │  │
│  └──────────────────────────────────────────┘  │
└────────────────────────────────────────────────┘
```

The module is built with `-mexec-model=reactor`: it doesn't run a `main()` and exit, it exports functions that JS calls again and again. Each `Io.load()` instantiates the module once, so a page can run several independent VMs.

| Export | Purpose |
|--------|---------|
| `io_init()` | Create the Io VM (called once) |
| `io_abi_version()` | A number the JS module checks, so a wasm file from another version is refused |
| `io_reserve_input(size)` | Make room for that much source code; returns where to write it |
| `io_eval_input()` | Evaluate the code in the input buffer |
| `io_get_output()`, `io_get_output_len()` | What Io printed |
| `io_tick()` | Run the coroutines that are ready, for one time slice |
| `io_next_wake_ms()` | When `io_tick` should next be called |
| `io_set_time_slice_ms(ms)` | The longest Io runs before returning to JS |
| `io_interrupt()`, `io_interrupt_background()` | Stop the eval in progress, or a background coroutine that never waits |
| `io_has_exited()`, `io_exit_code()` | Whether Io called `System exit`, and with what code |

The bridge adds exports of its own for sending messages to Io objects and for the buffer values cross in. They are listed in [`agents/wasm/Bridge.md`](https://github.com/IoLanguage/io/blob/master/agents/wasm/Bridge.md).

## Buffers

Source code and bridge values are written into buffers inside the module's memory. Both grow to fit: `io_reserve_input` and the bridge's `io_bridge_reserve` enlarge them on request, so neither the code given to `eval` nor a value crossing the bridge has a size limit. (Both were once fixed at 64 KiB.)

## Scheduling

Io never blocks the JS thread. An eval that waits (on `wait`, a JS Promise, or an actor's future) returns to JS with its coroutines parked. The JS module then asks `io_next_wake_ms()` when the next one is due and sets a timer for `io_tick()`, which runs whatever is ready. A Promise that settles, or a call from JS, also wakes the VM. Coroutines and actors therefore keep running between evals.

With a time slice set, code that never waits is paused when the slice runs out and continued from a timer, so the page stays responsive and `io.interrupt()` can stop it. The design is described in [`agents/wasm/subplans/Async.md`](https://github.com/IoLanguage/io/blob/master/agents/wasm/subplans/Async.md).

## WASI Shim

The module still imports WASI functions, because the VM is compiled against wasi-libc. `src/wasi.js` supplies only what the VM calls:

- **stdout/stderr**: collected as text; Io's own printing goes through the VM's print callback into the output buffer
- **clock**: `performance.now()`
- **random**: the host's `crypto` random source
- **filesystem**: none; opening a path fails
- **proc_exit**: ends that VM, not the page or the Node process

## Files

| File | Purpose |
|------|---------|
| `browser/io_browser.c` | The module's entry points: init, eval, output, the scheduler tick |
| `browser/io_js_bridge.c`, `.h` | The `JS` object and `JSObject` proto, value serialization, handle tables |
| `browser/io_future.c`, `.h` | JS Promises as Io futures |
| `browser/src/` | The JS module (see the diagram above) |
| `browser/npm/` | The `@iolanguage/io` package: `package.json`, README, types |
| `browser/repl/repl.js`, `browser/index.html` | The REPL |
| `browser/test/vm.test.mjs` | Node tests for the module |
| `browser/test.html`, `browser/run_tests.mjs` | The page tests and their headless Chromium runner |
