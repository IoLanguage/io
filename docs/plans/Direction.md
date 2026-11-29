# Io Direction

Why Io is being worked on, where it is headed, and how decisions get made.
This file should change rarely.

It is the top of three levels. Each level works out the one above it in
more detail, and where two disagree the higher one decides.

1. **Direction** (this file): principles, goals, what is not a goal.
2. **[Roadmap.md](Roadmap.md)**, beneath it: what is built, what is next,
   what was recently done.
3. **Subplans and design docs** in [`agents/`](../../agents/), beneath the
   roadmap: how one piece of it works or will be built.

> **Draft, 2026-11-29.** Written by Claude from what the repo and the site
> already say and from decisions Steve made during November 2026. Each item
> says where it comes from. Items marked **inferred** are a reading of the
> work, not something Steve has said, and need his confirmation or
> correction. The open questions at the end are his to answer.

## Principles

What Io holds to. Goals and plans are judged against these, and they are
listed first because everything below follows from them.

They come in layers. A lower layer serves the one above it and never
changes it.

### Layer 1: the language

The question at this layer: what would the ideal programming language be,
from Steve's perspective? Nothing about implementation, hosts or speed
belongs here. *(Steve, 2026-11-29.)*

**The aim: expressiveness.** Picture every possible program as a point in
a space, where the distance between two programs is how much code has to
change to turn one into the other. A language's primitives set those
distances. Io's aim is to choose primitives that put the valuable
programs close together. In practice that means:

- a typical program is short;
- adding a feature to a program is a small change;
- turning one useful program into a related one is a small change.

Expressiveness is one measure of the ideal language, not the only one.
*(Steve, 2026-11-29, reworded. The Guide's "Perspective" gives Io's
purpose as refocusing attention on expressiveness.)*

**What follows from the aim.** These are consequences of it, not aims of
their own. They are in Io because they shorten the distances.

1. **Dynamic and open at runtime.** All values are objects, all code is
   message trees, and slots, methods, inheritance and code itself can be
   inspected and changed while the program runs. A program that can
   examine and change itself can gain a powerful feature with very little
   code: introspection does the work that would otherwise be written out
   case by case. *(Steve, 2026-11-29; Guide "Goals": highly dynamic and
   introspective.)*
2. **Simplicity through unification.** A few primitives stand in for
   features most languages keep separate: messages for operators, calls,
   assignment and variable access; prototypes for objects, classes,
   namespaces and locals; scopable blocks for functions, methods and
   closures. Every distinction a language draws is something two programs
   can differ by, so fewer and more general primitives leave less to
   rewrite. The simplicity that matters is in the concepts. *(Site home
   page; Guide "Goals". That it serves expressiveness is inferred.)*
3. **Concurrency without ceremony.** Coroutines, actors and futures, so
   any method can wait. Code that waits and code that doesn't are written
   the same way, so making something asynchronous does not mean rewriting
   its callers. *(Guide "Goals"; FAQ. That it serves expressiveness is
   inferred.)*

### Layer 2: the implementation

How the language's concepts are projected onto real machines. It is
judged by how well it serves layer 1, and it may not change layer 1 to
make its own job easier.

1. **Performance belongs here.** Speed comes from the implementation
   doing more work, not from the language giving up expressiveness.
   *(Steve, 2026-11-29.)*
2. **Code size is not the measure.** A small implementation follows
   naturally from simple concepts, but it is not a rule. A layer such as
   a JIT may add a lot of code in order to map the simple concepts onto
   the hardware efficiently. *(Steve, 2026-11-29.)*
3. **Embeddable.** The VM is easy to put inside something else and to
   extend from the host. *(Guide "Goals": easily embedded and extended.)*
4. **Practical.** Fast enough today, and under a BSD license that
   restricts nobody. It is not trying to compete on ecosystem size.
   *(Guide "Goals"; FAQ.)*

### The work

How choices are made while building it.

- **Don't break what running code expects.** A convenience must not change
  the meaning of a correct program. Example: background code that never
  waits is reported, and stopping it is left to an explicit call, because
  a long loop the user wants running looks the same as a runaway one.
  *(Steve, 2026-11-23.)*
- **Build for a real use.** Work with no user waiting for it is designed,
  written down and parked: rich JS objects, the rest of the component
  interface, a sort that can wait. *(Inferred from the roadmap's parked
  list.)*
- **Say what is untested.** Release notes and READMEs name what is new and
  lightly tested instead of implying otherwise. *(Steve, 2026-11-28, on
  the embed component.)*
- **Measure.** Benchmarks are recorded for each commit on master, and a
  change that could cost speed is compared before and after. *(Inferred
  from `bench/` and the notes in the roadmap.)*
- **Release small and often.** Versions are dates, and a release follows
  the work it contains by hours or days. *(Inferred from the November
  2026 releases.)*
- **AI changes what is practical.** Work that was too complex for a
  project with few people, such as a JIT, can now be developed with few
  resources. Complexity of implementation is less of a reason to rule
  something out than it used to be. *(Steve, 2026-11-29.)*
- **Keep what works.** The existing incremental collector stays; WASM GC's
  type system is a poor fit for a dynamic prototype-based object model.
  *(Roadmap, "Key Architectural Decisions".)*

## Goals

1. **Keep the language's concepts few and its ideas intact.** The move to
   WebAssembly changes where Io runs, not what Io is. *(Inferred from the
   site and from the migration keeping the language unchanged.)*
2. **One platform: WebAssembly.** One portable binary, with no
   OS-specific code, build matrix, assembly or native addons to maintain.
   The Guide's "multi-platform" goal is now met by the WASM runtimes, not
   by Io's own code. *(The migration plan's strategic paragraph; README
   "Platform"; FAQ.)*
3. **JavaScript hosts come first.** Browsers and Node, through the JS
   module and the npm package, are the primary target, and design choices
   favour them. The WASI command line and the component for other
   languages (`embed/`) are kept working. *(Steve, 2026-11-29. The
   migration plan had named the WASI command line as primary.)*
4. **A good guest in its host.** In a JavaScript host Io never blocks the
   event loop: coroutines, actors and waits run inside it. *(Roadmap
   phase 4; `browser/README.md`.)*
5. **A stackless evaluator as the foundation.** Frames live on the heap,
   which gives first-class continuations, portable coroutines and
   exception unwinding with no `setjmp`/`longjmp`. New evaluator work
   builds on this and does not reintroduce C-stack recursion.
   *(CLAUDE.md; FAQ.)*
6. **Reach the host through bridges, not addons.** What native addons used
   to provide now comes from the host: Io calls JavaScript and JavaScript
   calls Io, the same way everywhere that host runs. *(FAQ; README.)*
7. **A VM that does not crash.** Bad source or bad arguments raise an Io
   exception. They do not trap, exit the process or corrupt memory.
   *(Inferred from the November 2026 work: syntax errors, the primitives
   audit, `make check-sweep`.)*
8. **Earn trust in the new target.** The WASM build and the evaluator
   under it are early access until they have more mileage. *(FAQ "Is Io
   production-ready?"; the goal of getting past that is inferred.)*

9. **Performance, eventually.** A much faster Io is wanted, not just
   tolerated, though it is not the next thing. It is a layer 2 goal: the
   implementation gets faster and the language stays as it is. *(Steve,
   2026-11-29.)*

## Not goals

- **Native builds and other platforms.** The `native` branch is
  unmaintained; issues are tracked only for the WASM build. *(Steve,
  2026-11-22; README.)*
- **Dynamically loaded native addons, and the Eerie package manager.**
  *(README.)*
- **Ecosystem size as a measure of success, or speed bought by giving up
  expressiveness.** *(FAQ; Guide, "Perspective".)*
- **OS threads.** Concurrency is coroutines, actors and futures.
  *(Site home page; that threads stay out is inferred.)*

## Open questions

The repo does not answer these, and the answers would change the roadmap.

1. **What else measures the ideal language?** Expressiveness is one
   measure at layer 1. What are the others? Are unification and
   concurrency there as consequences of expressiveness, as the draft
   assumes, or for reasons of their own? And is there a third layer
   (hosts and platform), or is that part of the implementation?
2. **Who is Io for now?** People adding a scripting language to a
   JavaScript application, people studying language design, hosts in
   other languages through the component, or existing Io users moving from
   the native build?
3. **Ideas or practical use, when they conflict?** The Guide gives Io's
   purpose as exploring expressiveness and also lists "practical" as a
   goal. Which gives way?
4. **What replaces the old addons?** The Guide's goals include
   "comprehensive standard packages in distro", which native addons
   provided (sockets, databases, graphics). Is the answer always "the host
   provides it through a bridge", or should some return as Io libraries?
5. **Which route to a faster Io, and when?** Performance is an eventual
   goal (goal 9). The site's Future Work page describes two routes: a
   pure JavaScript interpreter, or a more optimized WASM VM. Neither is
   chosen, and nothing says what should come before it.
6. **When does "early access" end?** What would have to be true to drop
   that label from the FAQ and the release notes?
7. **What is next?** The roadmap has nothing queued. The parked items are
   all waiting for a use to turn up.
