# Compiling Io to WebAssembly at run time

**Status (2026-12-24): notes for later. Nothing is built or scheduled.**

This serves Direction goal 9, "Performance, eventually". It covers one of the two routes on the site's [Performance page](../../../docs/Technical%20Notes/Future%20Work/Performance/_index.md), the optimized WASM VM. Direction's open question 5, which route and when, is Steve's and is not settled here.

Written by Claude. Steve agreed on 2026-12-24 that bytecode is not the first step. The rest is Claude's proposal unless it says otherwise.

## Summary

1. Measure where time goes in real programs.
2. Make the message tree faster: shared layouts, and messages that remember more.
3. Then compile hot methods to WebAssembly, using what the messages remember, and return to the interpreter when an assumption fails.

- **The message tree stays the only definition of what code means.** Compiled code is a cache of it.
- **It can be done now in browsers and Node**, through JavaScript. No new WebAssembly feature is needed.
- **It can't be done under the plain `wasmtime` command**, so the interpreter must always be complete on its own.
- **The proposal to watch is JIT Interface (`func.new`)**, which would let the VM make a function from bytes in its own memory. It is at phase 1, and only a research engine has it.

## Why not bytecode first

Bytecode pays off where a compiler can settle things ahead of time. Io leaves nearly all of them open while the program runs, so most instructions would be "send this message", doing what the eval loop does now. The gain would be in walking the tree, probably a smaller cost than slot lookup and creating locals, Calls and Numbers. That is a judgement, and step 1 tests it.

Bytecode may still be useful as the compiler's input. It is not a goal of its own. What the compiler does need is a description of the primitives: see "Inlining and the primitives".

## What compiled code must keep

Direction: a convenience must not change the meaning of a correct program. These were run on the current VM:

| Program | Result | So compiled code must |
|---|---|---|
| Change the first message of `method(1 + 2)` from 1 to 10 after it has run | 3, then 12 | notice a changed message tree |
| Replace `if` in `Locals`, or assign `if` as a local, then run `if(true, 1, 2)` | the replacement runs, even in a method that ran before the change | check that `if` is still the built-in one |
| Replace `if` in the object itself, or in `Object` | a bare `if` is still the built-in one, since `Locals` has its own copy and is searched first; `self if` uses the replacement | look names up in the interpreter's order |
| `peek(foo bar)`, where `peek` is `method(call message argAt(0) name)` | `foo`; the argument is never evaluated | keep arguments as messages where the callee may read them |
| `setSlot("y", 5)` in a method, then list the slots of its locals | `call`, `self`, `updateSlot`, `x`, `y` | make a real locals object whenever one can be seen |
| Evaluate `call message name` from a message passed to another method | the calling method's name | supply `call` even when the method's own text doesn't mention it |

It must also keep what the eval loop provides:

- **Suspension.** A coroutine can switch inside any send. Compiled code either writes its state back to a heap frame first or doesn't cover that region.
- **The host's turn.** The loop calls `hostPollCallback` at intervals. A compiled loop must too, or it can't be interrupted.
- **The collector.** It finds references through frames and objects, not in WebAssembly locals. Compiled code has to keep live references in a frame at every point where the collector can run, and use the write barrier.
- **Errors.** Check `errorRaised` after every call that can set it, and leave the frames as the interpreter would.

## Order of work

Each step is worth having if the next never happens.

1. **Measure.** Profile several real programs, not only `bench/micro.io`. Split the time between sends, lookup, object creation, argument evaluation, collection and walking the tree.
2. **Improve the tree**, in the order the measurement gives. The Performance page describes the candidates: tagged numbers, shared layouts, caches with more than one entry, Calls made only when used, fused messages. Layouts matter most to a compiler, because "check the layout, read position 3" is what it would emit.
3. **Find the ceiling by hand.** Write the WebAssembly for two or three hot methods, one numeric and one mostly sends, with the guards and frame writes above, and compare them with the interpreter. This takes no compiler, and it decides whether to build one. If the send-heavy method barely gains, stop here.
4. **A simple compiler.** One method at a time, built-in operations inline behind guards, everything else a call into the VM. When a guard fails, write the frame and continue in the interpreter.
5. **Specialise** from recorded types, and join hot methods into larger modules.

## Inlining and the primitives

Steve's question (2026-12-24): to inline as Self did, wouldn't the primitive methods need some bytecode representation of what they do? Yes, in the sense that the compiler must know what a primitive does. The answer below is Claude's and not agreed.

**Methods written in Io already have a representation:** their message trees. The compiler can inline those, given a guard that the same method is still found. Primitives are the gap. To the compiler a C function is a closed box: it can call one but not see into it.

It matters because the useful part is so small. `Number +` in C fetches and checks an argument, checks for an error, adds, and makes a Number. Only the add is the operation. In `a + b + c`, a compiler that can see inside keeps the first sum as a plain number and never makes the object between. One that can't must make it and pass it on.

**This needs a representation for the compiler, not a bytecode the interpreter runs.** The two are separate choices, and the case against bytecode as the interpreter's format still stands.

Ways to provide it:

1. **Describe the few that matter.** The compiler has its own version of a few dozen: arithmetic, comparison, `if` and the loops, slot access, `List at`. The rest stay calls. This is the usual start. The cost is two definitions that must agree, so each needs a test that runs both and compares them.
2. **Define them once in a small typed language**, from which both the C function and the compiler's version are generated. The two can't disagree. It is worth it when the first way has grown too large to keep in step.
3. **Reuse the compiled C.** The VM is itself WebAssembly, so each primitive's code already exists in a portable form that could be copied into a generated module. But it includes the argument fetching, the checks and the making of the result, which are what inlining should remove.
4. **Write more of the library in Io**, over fewer and smaller primitives, as Self did. Those methods are then inlined like any others, and it suits the aim of few primitives. But it slows the interpreter, so it should follow the compiler, one method at a time.

Suggested: 1 for the first compiler, then 2 if it grows, and 4 where it pays.

**A step that is useful before any compiler:** state facts about each primitive in a table beside its function.

- the arguments it takes and their types
- whether it evaluates them itself
- whether it can raise, make objects, change slots or run Io code

The compiler needs these even for primitives it only calls: one that can't run Io code can't suspend or redefine anything, so guards checked before it still hold after. Without a compiler they could replace the separate list of functions with lazy arguments in `IoState.c`, and move argument checks out of the function bodies, where forgetting one is a bug that `make check-sweep` exists to catch.

## How it works today

The VM writes a module's bytes into its memory. JavaScript compiles them, giving the new module the VM's own memory and function table, and puts the new function in a table slot. The VM calls it with `call_indirect`.

Tried on 2026-12-24 with a hand-made module:

- In Node 22, a generated module read the first module's memory and was called through a shared table. Compiling and starting such a tiny module took about 22 µs.
- Chromium 156 compiled modules up to 7.9 MB on the main thread and refused 9 MB. The limit has been 8 MB since Chrome 115; before that it was 4 KB, which the Performance page still gave. Firefox and Safari have no special limit. So a worker isn't required.

What it means for this repo:

- `io_browser.wasm` exports its memory but not its function table. It would need `--export-table` and `--growable-table`.
- A page that already allows WebAssembly with `wasm-unsafe-eval` should need no further permission, provided the JavaScript side doesn't use `eval` or `new Function`. That is a reading of the rules, not tested.
- Each module costs memory. The v86 emulator reports a practical limit of a few thousand, so one module per method doesn't scale and hot methods have to be grouped.
- `wasmtime` has no switch that lets a program compile code. A program embedding it could offer a function for this. The command-line build and the component in `embed/` stay interpreted.

## WebAssembly features, as of 2026-12-24

Collected from the proposals repository, engine sources and release notes, then checked a second time. "Phase" is the standard's own scale: 1 is an idea being explored, 5 is finished. Check again before relying on any of it.

### Making code at run time

| Feature | State | Use to Io |
|---|---|---|
| [JIT Interface](https://github.com/WebAssembly/jit-interface) (`func.new`) | Phase 1. Only in Wizard, a research engine; not found in Chrome, Firefox, Safari or wasmtime | The best fit: one function at a time, no JavaScript, and possibly the command line too. Don't schedule against it |
| Typed function references (`call_ref`) | Finished; on by default in all major browsers and wasmtime 47 | Faster calls to compiled methods. References can't be stored in ordinary memory, so each method keeps a table index |
| Tail calls | Finished; on by default in all major browsers and wasmtime | Chaining compiled methods without growing the native stack |
| Compilation hints | Phase 2, off by default | Little for now |

### Garbage collection

WasmGC is finished and on by default in Chrome 119, Firefox 120, Safari 18.2 and wasmtime 47. It is no help to this VM:

- It manages its own typed structs and arrays, and does not collect objects in ordinary memory, where all of Io's are.
- Clang has no way to create those objects from C, so using it means a new VM.
- Its structs have fixed fields, while Io objects gain and lose slots. It has no weak references, which Io has.
- No established prototype-based language was found to have moved to it.

This agrees with Direction: "Io's own collector stays". It could matter to a different VM, such as the JavaScript route's.

### Memory size

WebAssembly memory can grow but **cannot shrink**, and no proposal to shrink it was found.

- **`memory.discard`** (memory control, phase 1) comes closest. It keeps the size but gives the physical memory of unused 64 KB pages back to the system. No engine ships it; Firefox has it in Nightly behind a setting.
- Until then, memory Io frees can be reused by Io but isn't returned while the VM lives. The [compacting collector](CompactingGC.md) would reduce growth, not give memory back. With `memory.discard` it could, since compaction is what produces whole empty pages.
- **Memory64** is finished, and in Safari since 27.3 (December 2026). It doubles the size of pointers, so it would cost Io memory. Not wanted unless a program needs over 4 GB.
- **Custom page sizes** (phase 3) offers little to a heap of several megabytes.

### Coroutines and compiled code

- **Stack switching** (phase 3) is off by default in Chrome, Firefox and wasmtime, and wasn't found in Safari. It would let compiled code suspend without first writing its state to heap frames, the largest obstacle to compiling code that switches coroutines.
- **JS Promise Integration** (phase 5) is on by default in Chrome 137, Firefox 153, Safari 27 and Node 25. It suspends through the JavaScript event loop, which is too slow for Io's own coroutine switches.

## What others found

All figures are the projects' own and were not reproduced here.

- **[quickjs-wasm-jit](https://github.com/monteslu/quickjs-wasm-jit)** is the closest case: a C interpreter with its own heap that compiles hot functions to WebAssembly. It averaged 3.7 times faster than the same interpreter without it. Numeric loops gained up to 26 times; object-heavy programs 1.5 to 1.9 times. Io programs are mostly the second kind. It relies on layouts and inline caches, which supports doing step 2 first.
- **.NET** has a run-time WebAssembly compiler in its browser build, and is replacing it with an interpreter plus code compiled ahead of time. **CPython** is removing its native JIT, with upkeep among the reasons. The lasting cost is maintenance.
- **[weval](https://github.com/bytecodealliance/weval)** takes another way: it specialises an interpreter for known code ahead of time, giving about 2 times on Lua and JavaScript interpreters. It needs no run-time compiler, so it would work under `wasmtime`, but only for code known at build time, such as Io's standard library. It would probably need the eval loop reshaped.

## Optimizers that use an LLM

To consider when this work starts (Steve, 2026-12-24). An LLM rewrites a hot function, and the rewrite is kept only if it is checked and measures faster. All figures are the authors' own.

- **[Tacit Research, "Optimizing beyond the compiler"](https://tacitresearch.com/blog/proved-faster-machine-code/)** ([post on X](https://x.com/nathanrs/status/2128944454195351967)), December 2026. An agent rewrites Arm64 machine code and proves in Lean that it matches the original. Programs ran 1.33 times as fast on average: unzip 1.61, ICU 1.28, libsignal 1.13. The proofs cover memory and loops. Limits: one function at a time, every call kept in the same order, no jump tables. It doesn't state the cost or whether the code is public.
- **[oqed](https://github.com/IgnacioSearles/oqed)**, public code. Finds a C program's hot functions and replaces them with x86-64 assembly. Gains of 5 to 27% over `clang -O3` on four real projects, none on two. It proves with Z3, not Lean, and not for code that touches memory. It reports that large functions mostly fail.
- **NoCompiler**, by Koukyosyumei: agents optimize compiled binaries, with equivalence proved in Lean 4. Known only from a description Steve passed on; no link found yet.

Read only as abstracts or search summaries:

- [SuperCoder](https://arxiv.org/abs/2505.11480): a model trained to improve `gcc -O3` assembly, 1.46 times faster on average. Checked by tests only, and about 5% of its output failed them.
- [Agentic Verified Optimization of Real-World Software](https://arxiv.org/abs/2610.30188): faster replacements for functions written in Lean, with proofs.
- [Verified Learning for Compiler Optimization](https://arxiv.org/abs/2609.27214): a model proposes LLVM rewrites and Alive2 checks them.
- [Verifying Compiler-Emitted WebAssembly in Lean](https://neurips.cc/virtual/2026/loc/atlanta/171445): not an optimizer, but proofs about compiled WebAssembly are what Io would need, since that is what it ships.

Claude's view of how they could serve Io, not agreed:

- **The original code is the specification.** Proving that a rewrite matches it needs no separate definition of what the code should do.
- **Small hot functions first**, such as slot lookup. The eval loop is a poor target: very large, and full of jumps and calls.
- **Rewrite the C rather than machine code.** Browsers compile our WebAssembly themselves, so instruction-level tuning may be lost, and people can still read C. Start by comparing old and new on random inputs, and add proofs if the gain is worth keeping.
- **Templates for primitives** (see "Inlining and the primitives") have two definitions that must agree. A proof that a template and its guard match the interpreter would settle that.
- It speeds up the work that is left, so it comes after measuring and after the changes that remove work. It is for building the VM, not for use while a program runs.

## When to look again

- `func.new` reaches phase 3, or appears in a browser or wasmtime, even behind a flag.
- Stack switching is on by default in two browsers.
- `memory.discard` ships in a browser.
- Step 1's profile shows that walking the tree is a large share of the time. Then bytecode deserves another look.
