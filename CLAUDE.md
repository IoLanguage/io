# Io Language VM

## What is this?

The Io programming language — a dynamic prototype-based language built on message passing, targeting WASM/WASI.

## Build

Requires [wasi-sdk](https://github.com/WebAssembly/wasi-sdk) and [wasmtime](https://wasmtime.dev/).

```bash
make            # build build/bin/io_static (WASM binary)
make test       # build build/bin/test_iterative_eval
make check      # run both test suites with wasmtime
make check-sweep # call every primitive with bad arguments (libs/iovm/tests/sweep)
make check-collector # stores that skip the write barrier; the Io suite in collector check mode (part of make check)
make check-variants  # the builds switched off by default still compile: non-incremental collector, callcc, allocation tracking (part of make check)
make check-leaks     # the Io suite on a VM that tracks allocations: nothing may be left once it is freed (part of make check)
make check-callcc    # the C tests, the Io suite and libs/iovm/tests/callcc on a VM built with callcc, in collector check mode (part of make check)
make component  # build build/bin/io_component.wasm (WASI 0.2 component, wasm32-wasip2)
make check-component # run the Io test suite against the component
make embed      # build build/bin/io_embed.wasm (the VM as a component other languages call)
make check-embed # test it from a guest component (needs wac)
make clean      # remove build artifacts
make regenerate # regenerate IoVMInit.c from .io files
make browser    # build browser/io_browser.wasm (the VM for browsers and Node)
make check-browser-node # test the JS module in Node
make check-browser      # that, plus browser/test.html in headless Chromium
```

The build looks for wasi-sdk in `deps/wasi-sdk` (untracked), then `~/wasi-sdk`. Set `WASI_SDK` if it is somewhere else:
```bash
make WASI_SDK=/opt/wasi-sdk
```

## Test

```bash
# Run a one-liner
wasmtime build/bin/io_static -e '"hello" println'

# Run a file
wasmtime --dir=. build/bin/io_static path/to/script.io

# C test suite (iterative evaluator)
wasmtime build/bin/test_iterative_eval

# Io test suite
wasmtime --dir=. --dir=/tmp build/bin/io_static libs/iovm/tests/correctness/run.io
IO_TEST_VERBOSE=1 wasmtime --dir=. --dir=/tmp build/bin/io_static libs/iovm/tests/correctness/run.io
```

## Project Structure

```
libs/iovm/source/     — Core VM implementation (C)
libs/iovm/io/         — Io standard library (.io files, compiled to C via io2c)
libs/iovm/tests/      — C test files
tools/source/main.c   — REPL / CLI entry point
browser/              — Browser and Node build: io_browser.c, the JS module (src/), REPL, npm package
embed/                — The VM as a component with a typed interface (wit/io.wit), its tests, a Python wrapper
docs/plans/           — Direction.md (principles, goals) and Roadmap.md (status, what is next); start here
agents/               — Subplans and design docs
```

### Key Source Files

| File | Purpose |
|------|---------|
| `IoState_iterative.c` | Iterative eval loop with frame state machine |
| `IoState_eval.c` | Entry points (`IoState_doCString_`, `IoState_on_doCString_withLabel_`) |
| `IoMessage.c` | `IoMessage_locals_performOn_` — runs a message from C; hands it to the eval loop |
| `IoBlock.c` | Block and method objects; activation is done by the eval loop as a frame |
| `IoObject_flow.c` | Control flow primitives: `if`, `while`, `for`, `loop`, `break`, `continue`, `return` |
| `IoCoroutine.c` | Coroutine implementation (frame-based, no C stack switching) |
| `IoContinuation.c` | First-class continuations (`callcc`, capture, invoke) |
| `IoEvalFrame.h/c` | Frame structure and state machine enums |
| `IoState_inline.h` | Inline helpers, arg pre-evaluation |
| `IoState.h` | VM state structure |

## Branches and plans

`master` is the only maintained branch: the stackless evaluator (heap-allocated frames instead of C stack recursion) targeting WASM. It gives portable coroutines, first-class continuations (`callcc`, in test builds only: `make check-callcc`; deployed builds leave it out), and no setjmp/longjmp, ucontext or fibers. The `native` branch is unmaintained; `stackless`, `continuations` and `wasm` are history.

The plans are in three levels:
- `docs/plans/Direction.md` — principles, goals, what is not a goal. Changes rarely.
- `docs/plans/Roadmap.md` — status of each phase, recommended next steps, recently done. Update it when work lands.
- Subplans and design docs in `agents/`:
  - `wasm/subplans/Async.md` — the browser scheduler, awaiting JS Promises, time slices and interrupt
  - `wasm/Bridge.md`, `wasm/JS_Module_Refactor.md` — the Io/JS bridge and the JS module
  - `stackless/Eval_Loop_Design.md`, `stackless/Continuations.md` — the eval loop and continuations
  - `wasm/subplans/Component.md` — Io as a component other languages can call (`embed/`): what is built, what is deferred
  - `wasm/subplans/Compilation.md` — compiling Io to WebAssembly at run time: notes for later, and which WASM features would help
  - `WASI_ASYNC_PLAN.md` — WASI 0.3 (blocked on the toolchain)

Each level takes its direction from the levels above it. When writing or updating a plan, read every level above it first, from the top down:
- Before changing the Roadmap (choosing what is next, parking or reordering work), read `Direction.md`, and make sure the change follows its principles, serves its goals and doesn't pursue something it lists as not a goal.
- Before writing or changing a subplan or design doc, read `Direction.md`, then the Roadmap, and make sure the change fits both.
- If a lower level disagrees with a higher one, the higher one decides: fix the lower document. If the work shows the higher one is wrong or silent, say so and ask; don't settle it in the lower document. `Direction.md` is Steve's to set, so propose changes to it and don't make them unasked.

## Important Conventions

### IoVMInit.c regeneration
When `.io` files in `libs/iovm/io/` are modified, the generated `libs/iovm/source/IoVMInit.c` must be regenerated:
```bash
make regenerate
make
```

### Evaluator
- **Iterative** (`IoState_iterative.c`): Frame state machine. Used for all evaluation including control flow, continuations, coroutine switching.
- `IoMessage_locals_performOn_` redirects to the iterative eval loop when `currentFrame` is set. A bootstrap-only recursive fallback exists for VM initialization (before the first eval loop starts).

### Special forms
CFunctions whose arguments must NOT be pre-evaluated (e.g. `if`, `while`, `for`, `method`, `block`, `foreach`, `Map at`/`atIfAbsentPut`) are tagged with `isLazyArgs` in `IoState_markLazyArgsCFunctions_` (`IoState.c`). The eval loop checks the flag on the resolved CFunction at every activation. Any CFunction that evaluates an argument conditionally must be added to that list.

### Error handling
- C-level: `IoState_error_` sets `state->errorRaised = 1`. Eval loop unwinds frames.
- Io-level: `Exception raise` calls `rawSignalException` which also sets `errorRaised`.
- Helper functions return early on error (no longjmp). Eval loop handles all unwinding.
- A primitive must do the same: after fetching a typed argument (`IoMessage_locals_numberArgAt_` and the like), check `IOSTATE->errorRaised` and return before using the value or changing anything. The helper returns a harmless value of the requested type on a mismatch, never the wrong object, but the primitive must not act on it. Setters fetch into a local first; primitives with several arguments check all of them before the first side effect. `make check-sweep` catches a primitive that doesn't.

### Storing object references (the write barrier)
The collector marks incrementally, a little at a time while the program runs. Storing a reference to an object into another object's data must tell it: `IOSET(holder, DATA(holder)->field, value)`, or `IOREF(holder, value)` for a store into a list, hash or array the holder owns. Slot stores (`IoObject_setSlot_to_`, `IoObject_slots_at_put_`) do it already. The exceptions are frames and the running coroutine, which the collector rescans, and objects filled in bulk right after they are made or taken from a pool, which are regrayed with `Collector_regrayIfMarking_` once filled. A store that needs no barrier for another reason says why in a `// no barrier:` comment. `tools/check_stores.py` finds stores that do neither; `Collector setChecking(true)` (or `IO_COLLECTOR_CHECK=1`) reports at run time any object the collector would have freed while still referred to.

### Allocating memory
Allocate C memory with `io_malloc`, `io_calloc` and `io_realloc`, and free it with `io_free`. They never return NULL: when memory runs out they print "Io: out of memory" and stop the VM (in WebAssembly a write through NULL would corrupt memory, not crash). `make check-leaks` builds the VM with `IO_CHECK_ALLOC`, runs the Io suite, and fails if anything is still allocated after the VM is freed. What a type's clone, mark and free functions may do is in `IoTag.h`.

### Debug compile flags
- `DEBUG_EVAL_LOOP` — verbose iterative eval loop tracing
- `DEBUG_CORO_EVAL` — coroutine operation tracing

## Architecture (General)

Every Io object is a `CollectorMarker` (`typedef struct CollectorMarker IoObject`). The marker's `object` field points to `IoObjectData` containing: a `tag` (vtable), `slots` (PHash cuckoo hash table), `protos` array, and a data union for primitive values.

All operations are message sends. The parser produces message chains, then `IoMessage_opShuffle.c` rewrites them by operator precedence. Assignment operators: `:=` → `setSlot`, `=` → `updateSlot`, `::=` → `newSlot`.

Standard library files in `libs/iovm/io/` are loaded in the explicit order listed in the `Makefile` `IO_FILES` variable: bootstrap files (`List_bootstrap.io`, `Object_bootstrap.io`, `OperatorTable.io`, `Object.io`, `List.io`, `Exception.io`) first, then alphabetical core, then `CLI.io`, `Importer.io` last.

## Code Style

- **Indentation**: Tabs in both C and Io code
- **C naming**: `IoObjectName_methodName` (e.g., `IoList_append_`)
- **C method macro**: `IO_METHOD(CLASS, NAME)` expands to `IoObject *CLASS_NAME(CLASS *self, IoObject *locals, IoMessage *m)`
- **Io naming**: camelCase for methods, PascalCase for objects
