# Io as a component: calling Io from other languages

**Status (2026-11-28):** proposed, not started. Nothing here is built.
Prompted by
[discussion #559](https://github.com/IoLanguage/io/discussions/559).

The interface below has been checked against the tools (2026-11-28,
`wit-bindgen` 0.63.0, `wasm-tools` 1.263.0, the repo's wasi-sdk, wasmtime
42.0.1), with a stub in place of the VM. See "Checked so far". The Io VM
itself has not been built against it.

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
package iolanguage:io@0.1.0;

interface vm {
  resource object {
    /// Send a message: `obj name(args...)`.
    perform: func(name: string, args: list<arg>) -> result<value, error>;
    get-slot: func(name: string) -> value;
    set-slot: func(name: string, v: arg) -> result<_, error>;
    /// Two handles to one Io object are different handles.
    is-same: func(other: borrow<object>) -> bool;
  }

  enum item-type { uint8, uint16, uint32, int8, int16, int32, float32, float64 }

  /// A Vector: its items as little-endian bytes.
  record vector { items: item-type, data: list<u8> }

  /// A value coming out of Io. The caller owns any handle in it.
  variant value {
    nil,
    boolean(bool),
    number(f64),
    text(string),
    bytes(list<u8>),
    big-int(string),        // decimal digits
    numbers(vector),
    obj(object),
  }

  /// A value going into Io. Handles are borrowed: the caller keeps them.
  variant arg {
    nil,
    boolean(bool),
    number(f64),
    text(string),
    bytes(list<u8>),
    big-int(string),
    numbers(vector),
    obj(borrow<object>),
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

**Why two variants.** A bare `object` in WIT is an owned handle, so a `value`
passed as an argument would give the caller's handle away: after
`set-slot("x", obj)` the caller could no longer use `obj`. Arguments therefore
borrow. Results cannot (a borrowed handle cannot be returned), so they own.

**Changing a variant or enum is a breaking change.** A host built against one
set of cases does not match a component with another. So the cases are meant
to be complete from the first release: `item-type` lists every Vector item
type the JS bridge supports, and the package carries a version.

### Conversion rules

The same types and semantics as the JS bridge where they apply.

| Io | Crosses as | Note |
|----|-----------|------|
| nil, true, false | copy | |
| Number | copy, `f64` | Integers above 2^53 lose precision, as in JS |
| Sequence holding text | copy, `string` | |
| Sequence holding other bytes | copy, `list<u8>` | WIT strings must be valid Unicode, so the choice follows the Sequence's encoding |
| BigInt | copy, decimal string | Same as the bridge's wire format |
| Vector | copy, `vector` | Item type plus raw bytes |
| List, Map | `object` handle | See "Containers" |
| anything else | `object` handle | Blocks and methods included; `perform("call", ...)` runs a block |
| Exception | `error` in the `result` | Better than the JS side: a real result type |

**A bad argument is an error, and changes nothing.** Every incoming `arg` is
converted and checked before the call or assignment happens. The known case:
`big-int` takes any string, and `IoBigInt_newFromCString` silently ignores
parse errors, so the embed code must validate the digits itself (or use the
checked path the Io-level `BigInt from` uses). Test: a failed `set-slot`
leaves the slot's old value in place.

### Containers

The JS bridge deep-copies Lists and Maps. WIT has no recursive types, so a
deep copy cannot be declared directly.

**First version: handles only.** A List or Map comes back as an `object`, and
the caller sends it `at`, `size`, `keys` and so on through `perform`. Nothing
new to design, and it is consistent with "everything that isn't plain data is
a handle". It is chatty for large structures, and there is no way to pass a
native list in other than building one with `perform` (or `eval`).

**Later: an explicit copy**, if callers want it. A flat tree, in which
containers refer to their children by index:

```wit
variant node {
  leaf(value),
  list-of(list<u32>),
  map-of(list<tuple<string, u32>>),
}
record tree { nodes: list<node>, root: u32 }
```

with `to-tree` on `object` and a `from-tree` constructor (which needs a `node`
whose leaf is an `arg`). Things to define before building it: a node table can
also express cycles, shared children and out-of-range indices, so `from-tree`
must say what it does with each, and `to-tree` must say what it does with a
List that contains itself. Each caller language wants a small helper to turn a
tree into native lists and dicts; ship them for Python and JS with it.

A JSON string was the third option. It is simple, but it loses handles, bytes
and BigInt inside containers.

### What does not carry over from the JS bridge

- **References to the caller's objects.** The bridge lets Io hold a handle to
  any JS object. A component can hold handles only to resource types declared
  in its WIT, so there is no general reference to a foreign object.
- **Callbacks.** An Io block passed to JS becomes a callable function because
  JS is dynamic. A component caller cannot pass a function in. Calling back
  into the host needs a declared import that every host must then implement;
  leave it out of the first version, perhaps offer it later as a second world
  that adds the import. Nothing in the first world should get in the way of
  that.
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
- The Io handle table from `browser/io_js_bridge.c` (`ioHandles`) is the
  model for `object` resources, with two things the embed target must do
  itself:
  - **Install the collector hook.** The table is marked only because
    `IoJSObject_proto` sets `IoJSBridge_markIoHandlesFunc`. A build without
    the JS bridge never runs that, and held objects would be collected.
  - **Release in the resource destructor.** Dropping a handle clears its
    table entry and nothing else; two handles to one object are two entries.
  - Acceptance test: take two handles to an object nothing else refers to,
    drop one, force a collection, send a message through the other.
- Tests, both in CI:
  - A host script. `wasmtime-py` is the lightest way to drive a component;
    a JS run through `jco` would cover a second language.
  - A small guest component that imports `iolanguage:io/vm` and calls
    `eval`, composed with the Io component. The host script proves
    embedding; this proves the component-to-component call that discussion
    #559 asked about.
- Ship `io_embed.wasm` (name open) and the `.wit` file with releases.

### Sandboxing

The embed component keeps the standard WASI imports (the C library needs
clocks, randomness and stdio regardless). A host that wants Io confined
grants nothing: no preopened directories, no sockets. Document that. A second
build with the imports stubbed out is not planned unless a host turns up that
cannot instantiate a component with WASI imports at all.

### Waiting

Under WASI 0.2 an exported function returns synchronously. An `eval` that
waits (`wait(1)`, actors) blocks inside the call until it finishes, the way
the command-line VM does (`Scheduler idleUntilNextTimer`). Coroutines left
running in the background make progress only during later calls; whether to
export a `tick` for hosts that want to drive them is open. Real async is the
WASI 0.3 work, blocked on the toolchain
([../../WASI_ASYNC_PLAN.md](../../WASI_ASYNC_PLAN.md)).

### Instance lifetime and `System exit`

State persists between calls on one instance, but some hosts make a fresh
instance per call. Document it, and recommend a long-lived instance for
anything beyond one-shot evaluation. A host that wants a clean VM makes a new
instance; no `reset` export.

`System exit` needs a defined result. It sets `IoState.shouldExit`, which is
never cleared, and the eval loop unwinds at once while it is set. So after
`System exit(3)`, a later `eval("1 + 1")` on the same instance would do
nothing. Proposed: the call that exits returns an `error` saying so (with the
code), and so does every later call on that instance. It must not end the
host process. Test it in the first milestone.

The browser build has this problem today: in Node,
`await io.eval("System exit(3)")` never settles (observed 2026-11-28 on the
`2026.11.23` wasm). That is a bug to fix separately.

### Checked so far

Done on 2026-11-28 with a stub implementation (no Io VM) of the interface
above:

- The WIT parses and `wit-bindgen c` generates bindings, including the
  resource whose methods use variants that contain the resource. One fix was
  needed: `u8`, `f64` and the like are keywords and cannot be enum case
  names, hence `uint8` ... `float64` (which are also Io's own names for
  Vector item types). The deferred tree types (`node`, `tree`, an `arg-node`
  for `from-tree`) parse and generate too.
- A stub compiled with the repo's wasi-sdk (`--target=wasm32-wasip2
  -mexec-model=reactor`, linked with the generated `embed.c` and
  `embed_component_type.o`) is a component that exports
  `iolanguage:io/vm@0.1.0`.
- A host can call it: `wasmtime run --invoke 'eval("hello")' stub.wasm`
  prints `ok(text("hello"))`, and an error comes back as
  `err({message: ..., stack: ...})`. The wasmtime 42 command line cannot
  print a resource handle (`lobby()` panics in its output code), so anything
  involving `object` needs a real host (`wasmtime-py`) or a guest.
- A second component, written in C, that imports the interface was composed
  with the stub and run. Across the component boundary: `eval` values and
  errors arrive; an object passed as a borrowed argument (twice directly,
  twice inside a list) is still usable afterwards; `is-same` distinguishes
  two objects; a bad `big-int` comes back as an error; and dropping the
  handles runs the destructor on the other side.
- `wasm-tools compose` did the composition but says it is deprecated in
  favour of `wac`. Use `wac` for the CI test.

The tools are not in the repo. For this check they were downloaded into the
gitignored `build/tools/`; the stub and guest sources are in
`build/component-spike/` on the machine that ran it and are not committed.

### Steps

1. ~~Run the WIT through `wit-bindgen` and `wasm-tools`.~~ Done; see above.
2. Minimal world: `eval` returning `result<string, error>`. Proves the build
   target and a Python host end to end. Includes the `System exit` test.
3. `value` and `arg` with the copied cases, and argument validation.
4. `object` handles with `perform`, `get-slot`, `set-slot`, `is-same`,
   `lobby`; the collector hook and destructor, with the acceptance test.
5. The composed guest test, host tests in CI, release artifact, a page in the
   docs with a Python example.
6. Later, if wanted: `to-tree` / `from-tree` and the caller helpers; a second
   world with a callback import.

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
- A `tick` export for background coroutines?
- Should `get-slot` on a missing slot return nil (as Io's `getSlot` does) or
  an error?
- The name of the artifact and of the package.

Settled since the first draft (2026-11-28): arguments borrow handles and
results own them; Lists and Maps are handles in the first version; all eight
Vector item types from the start; sandboxing is the host's job, with one
build.
