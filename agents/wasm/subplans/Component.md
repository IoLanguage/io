# Io as a component: calling Io from other languages

**Status (2026-11-28):** proposed, not started. Nothing here is built, and the
WIT below is a sketch that has not been run through `wit-bindgen` or
`wasm-tools`. Prompted by
[discussion #559](https://github.com/IoLanguage/io/discussions/559).

**Goal**: a program written in another language (Python, Rust, Go, JS, C#)
loads Io as a WebAssembly component and uses it through a typed interface:
evaluate code, send messages to Io objects, get values and errors back.

## Where things are today

`make component` builds `build/bin/io_component.wasm`, a WASI 0.2 *command*
component. It imports the standard WASI interfaces (`wasi:cli`,
`wasi:filesystem`, `wasi:clocks`, `wasi:io`, `wasi:sockets`) and exports only
`wasi:cli/run`. A host can run the REPL or a script, and that is all: there is
no Io-specific WIT, so Io code can neither be called by another component nor
call one.

The browser build does have a two-way bridge, but to JavaScript, not to
components ([../Bridge.md](../Bridge.md)).

## What the component model does and doesn't do for us

- **It marshals declared types.** For a function declared in WIT, each side
  gets generated glue (`wit-bindgen` for C on ours) that passes strings,
  lists, records, variants and results. No wire format to design, unlike
  `browser/src/serialize.js`.
- **It has object handles.** A WIT *resource* is an opaque handle with
  methods, owned by one component and held by another, and released when the
  holder drops it. This is the JS bridge's "Io object by reference", with the
  lifetime handled for us.
- **It is statically typed, with no "any".** A dynamic value has to be
  declared as a variant we define.
- **It has no recursive types.** "A list of values, each of which may be a
  list" cannot be declared directly.
- **Imports and exports are fixed at build time.** There is no "look up a
  function by name and call it" across components.

The last point splits the work into an easy direction and a hard one.

## Part 1: Io exported to other components

One dynamic entry point plus value conversion on the Io side, following the
JS bridge's rule: plain data is copied, everything else is a handle.

### Interface sketch

```wit
package iolanguage:io;

interface vm {
  resource object {
    /// Send a message: `obj name(args...)`.
    perform: func(name: string, args: list<value>) -> result<value, error>;
    get-slot: func(name: string) -> value;
    set-slot: func(name: string, v: value);
    /// Two handles to one Io object are different handles.
    is-same: func(other: borrow<object>) -> bool;
    /// Deep copy of a List or Map (see "Containers").
    to-tree: func() -> result<tree, error>;
  }

  variant value {
    nil,
    boolean(bool),
    number(f64),
    text(string),
    bytes(list<u8>),
    big-int(string),        // decimal digits
    floats(list<f64>),      // Vector; other item types to be decided
    obj(object),
  }

  record error {
    message: string,
    stack: string,
  }

  eval: func(code: string) -> result<value, error>;
  lobby: func() -> object;
}

world embed {
  export vm;
}
```

### Conversion rules

The same types and semantics as the JS bridge where they apply.

| Io | Crosses as | Note |
|----|-----------|------|
| nil, true, false | copy | |
| Number | copy, `f64` | Integers above 2^53 lose precision, as in JS |
| Sequence holding text | copy, `string` | |
| Sequence holding other bytes | copy, `list<u8>` | WIT strings must be valid Unicode, so the choice follows the Sequence's encoding |
| BigInt | copy, decimal string | Same as the bridge's wire format |
| Vector | copy, typed numeric list | Which item types get their own case is open |
| List, Map | see "Containers" | |
| anything else | `object` handle | Blocks and methods included; `perform("call", ...)` runs a block |
| Exception | `error` in the `result` | Better than the JS side: a real result type |

### Containers

The JS bridge deep-copies Lists and Maps. With no recursive types, the choices
are:

1. **Flat tree** (recommended). A table of nodes in which containers refer to
   their children by index:

   ```wit
   variant node {
     leaf(value),
     list-of(list<u32>),
     map-of(list<tuple<string, u32>>),
   }
   record tree { nodes: list<node>, root: u32 }
   ```

   Keeps deep-copy semantics. The cost is that each caller language wants a
   few lines of helper to turn a `tree` into native lists and dicts.
2. **Handles only.** A List comes back as an `object` and the caller sends it
   `at`, `size` and so on. Nothing new to design, but chatty.
3. **JSON string.** Simple and universal, but loses handles, bytes and BigInt
   inside containers.

Open: whether `eval` and `perform` return a List as a handle (caller asks for
`to-tree` when it wants a copy, as sketched) or copy by default as the bridge
does. Passing containers *into* Io needs a `from-tree` constructor either way.

### What does not carry over from the JS bridge

- **References to the caller's objects.** The bridge lets Io hold a handle to
  any JS object. A component can hold handles only to resource types declared
  in its WIT, so there is no general reference to a foreign object.
- **Callbacks.** An Io block passed to JS becomes a callable function because
  JS is dynamic. A component caller cannot pass a function in. Calling back
  into the host needs a declared import that every host must then implement;
  leave it out of the first version, perhaps offer it later as a second world.
- **Promises and Futures.** No async under WASI 0.2. See "Waiting".
- **`undefined`.** JS only. Everything else maps to nil.

### Build

- A third target beside the command component and the browser module: a
  library-style component with no `main`, compiled for `wasm32-wasip2`. The
  browser build is already shaped this way (`io_init`, `io_eval_input` in
  `browser/io_browser.c`), so the entry points have a model.
- `wit-bindgen c` generates the glue from the WIT; a new C file implements the
  exports with the conversions above. The generated code is checked in or
  built in CI; `wit-bindgen` and `wasm-tools` become build dependencies for
  this target only.
- The Io handle table from `browser/io_js_bridge.c` (`ioHandles`, kept alive
  for the collector) is the thing to reuse for `object` resources.
- Tests: a host-side suite. `wasmtime-py` is the lightest way to drive a
  component from a script in CI; a JS run through `jco` would cover a second
  language.
- Ship `io_embed.wasm` (name open) and the `.wit` file with releases.

### Waiting

Under WASI 0.2 an exported function returns synchronously. An `eval` that
waits (`wait(1)`, actors) blocks inside the call until it finishes, the way
the command-line VM does (`Scheduler idleUntilNextTimer`). Coroutines left
running in the background make progress only during later calls; whether to
export a `tick` for hosts that want to drive them is open. Real async is the
WASI 0.3 work, blocked on the toolchain
([../../WASI_ASYNC_PLAN.md](../../WASI_ASYNC_PLAN.md)).

Also to settle: instance lifetime. State persists between calls on one
instance, but some hosts make a fresh instance per call. Document it; nothing
to build.

### Steps

1. Install `wit-bindgen` and `wasm-tools`; check that the WIT sketch is
   accepted, in particular a resource whose methods use a variant that
   contains the resource.
2. Minimal world: `eval` returning `result<string, error>`. Proves the build
   target and a Python host end to end.
3. `value` with the copied cases, then `object` handles with `perform`,
   `get-slot`, `set-slot`, `lobby`.
4. Containers (`tree`, `to-tree`, `from-tree`).
5. Host tests in CI, release artifact, a page in the docs with a Python
   example.

## Part 2: Io calling other components

Not possible dynamically, for the build-time reason above. Two routes:

- **Generated bindings per interface.** A tool takes a WIT file and builds a
  custom Io component that includes the VM plus glue for that interface, as
  `componentize-py` does for Python. This is the standard answer, and it is
  the route back to an addon ecosystem (libraries written in Rust, Go or C
  without linking them into the VM). It is a project of its own: a binding
  generator that emits C glue and Io protos, and a build step users run.
- **A generic host import.** Import one function such as
  `call(target: string, name: string, args: list<value>)` and let the host do
  the dispatch. This is how the JS bridge works. It only works with hosts
  written to cooperate, so it is not real component interop.

No plan for Part 2 yet. Part 1's `value` type and conversions would be reused
by either route, which is one more reason to do Part 1 first.

## Use cases this is for

- **Embedded scripting**: a host program loads Io as a sandboxed scripting
  engine through a typed interface, instead of running it as a command and
  reading stdout.
- **Plugins written in Io**: a host defines a plugin interface; an Io program
  implements it. (Needs a fixed, host-defined world, so it sits between
  Part 1 and Part 2.)
- **Serverless handlers**: platforms that run components exporting
  `wasi:http/incoming-handler`.
- **Libraries from other languages** (Part 2).

## Open questions

- Is there a concrete use, and in which direction? This decides whether
  Part 1 alone is worth building.
- Containers: copy by default, or handle by default?
- Which Vector item types get their own `value` case?
- Should the embed world keep the full WASI imports (files, sockets), or
  offer a variant with none so that a host can sandbox it completely?
- A `tick` export for background coroutines?
