# Io Roadmap

What is built, what is next, and what was recently done. Update this file
when work lands.

It is the middle of three levels. Each level works out the one above it in
more detail, and where two disagree the higher one decides.

- **Above it: [Direction.md](Direction.md).** Principles, goals, what is
  not a goal. Everything in the roadmap should serve it.
- **Below it: the subplans and design docs** in
  [`agents/`](../../agents/), linked from the table below. Each covers how
  one piece of the roadmap works or will be built.

This file began as the WASM migration plan (`agents/wasm/Plan.md` until
2026-11-29), and the migration is finished (Phases 1 to 3). The original
plan follows the status sections. Its "Key Architectural Decisions" still
hold; the phase descriptions after them record what was planned and how it
turned out.

## Status (November 2026)

| Phase | State | Where |
|-------|-------|-------|
| 1. Minimal WASI build | **Done**, with a Makefile and a native `io2c` instead of the CMake toolchain described below | `Makefile`, `build/bin/io_static` |
| 2. File I/O via WASI | **Done**: the correctness suite runs under wasmtime (`make check`) | CI |
| 3. Platform cleanup | **Done**: CMake, `addons/`, `extras/win32vc10/` and the `WIN32`/Symbian code paths are removed (a few comments and `PortableStdint.h` remain) | |
| 4a–4d. Browser REPL, bridge, callbacks | **Done** | [Bridge.md](../../agents/wasm/Bridge.md) |
| 4e. Async: Futures, await, implicit forward | **Done** (steps 1–5) | [Async.md](../../agents/wasm/subplans/Async.md) |
| 4e. Async: Layer 3, Io scheduler in the JS event loop | **Done** as Phase 4i | [Async.md](../../agents/wasm/subplans/Async.md) |
| 4f. BigInt | **Done** | [BigInt.md](../../agents/wasm/subplans/BigInt.md) |
| 4g. Rich JS objects | Deferred until a use case needs it | [Async.md](../../agents/wasm/subplans/Async.md) Step 6 |
| 4h. JS module and npm package | Module **done** (PR #507), shim removed. npm packaging **done** (PR #508). First version `2026.11.16-alpha` published by hand 2026-11-16; later releases publish from the Release workflow by npm trusted publishing (no token) | [JS_Module_Refactor.md](../../agents/wasm/JS_Module_Refactor.md) |
| 4i. Browser scheduler | **Done** (November 2026): coroutines, `@` actors, `wait` and concurrent awaits run inside the JS event loop | [Async.md](../../agents/wasm/subplans/Async.md) "Layer 3 as built" |
| 4j. Time slices and interrupt | **Done** (2026-11-22, PR #548; background stop 2026-11-23, PR #553): `Io.load({ timeSlice })`, `io.interrupt()`, `io.interruptBackground()`, Stop in the REPL | [Async.md](../../agents/wasm/subplans/Async.md) "Time slices and interrupt" |
| 5. Compacting collector | Designed, not started; an optimization | [CompactingGC.md](../../agents/wasm/subplans/CompactingGC.md) |
| 6. Distribution | GitHub Release artifacts **done** (PRs #501, #502); npm in 4h | `.github/workflows/release.yml` |
| 7. WASI 0.2 component / 0.3 async | 0.2 component build **done**; 0.3 **blocked on toolchain** (wasmtime ≥ 46, wasi-sdk 0.3 async for C) | [WASI_ASYNC_PLAN.md](../../agents/WASI_ASYNC_PLAN.md) |
| 7b. Io as a component other languages can call | Part 1 **built** (2026-11-28, discussion #559): `io_embed.wasm` exports `iolanguage:io/vm` (`eval`, object handles, slots), tested from a guest component and from Python. Released in `2026.11.28` as new and relatively untested. Io calling other components: no plan yet | [Component.md](../../agents/wasm/subplans/Component.md), `embed/` |

### Recommended next

Updated 2026-12-24. Everything on master is released as `2026.12.24`.
Open issues: #441 (terminal half only: WASI has no signals)
and #353 (no memory limit for a Sandbox).

The item queued below is built and released, apart from
`io.asyncEval`. The five items listed here on
2026-11-23 are done (see "Recently done").

Queued (designed with Steve from 2026-12-09 to 2026-12-12; building
started 2026-12-13, see "Order of work" at the end of the item):

- **Futures that can fail, and JS-to-Io calls that follow JS's rules.**
  Three requests from the first outside user of the bridge are open (see
  "Bridge follow-ups" under "Recently done"): a call from JS returns
  `null` when the Io method waits, nothing can cancel a call that is
  waiting, and a sort's block can't wait. Steve and Claude went through
  the first two. The sorts were not discussed; on 2026-12-15 Steve asked
  Claude to choose the next step, and Claude chose them (see "The
  comparison block of a sort can wait" under "Recently done"). In what follows,
  "JS-to-Io" is JS code calling Io and "Io-to-JS" is Io code calling JS.

  Decided by Steve:
  - **A synchronous JS-to-Io call follows JS's rules** (2026-12-10: "if
    Io is called synchronously, we should follow JS rules about then
    doing async", with the choice made "explicit in the API"). A plain
    call through a proxy, `io.lobby.foo(1, 2)`, returns the value and
    may not wait. A wait inside it raises an Io exception at that
    point, which Io code can catch with `try`. Uncaught, it ends the
    method and the JS caller gets a thrown `IoError` with the Io
    backtrace. The method no longer runs on after JS has been handed
    `null`.
  - **`io.call` becomes `io.asyncCall`** (2026-12-10: "how about io.call
    -> io.asyncCall"). It is the JS-to-Io form that returns a JS
    Promise and whose Io method may wait.
  - **`io.asyncCall` is an actor send** (2026-12-10: "asyncCall seems
    like it should make an actor call to the receiving object on the Io
    side"). `io.asyncCall(target, "foo", x)` in JS does
    `target futureSend(foo(x))` in Io. The call joins the Io object's actor queue and runs on that
    object's one actor coroutine, and the JS Promise settles when the
    Io Future that `futureSend` made does. Calls to one Io object run one after
    the other; calls to different objects overlap.
    Confirmed 2026-12-12, after Claude suggested asking the bridge's
    one known user how they call it before shipping: "I don't think we
    should make this decision based on what the one existing user
    does. I think we should make it based on what makes the most
    sense in terms of how we can make the most out of IO's concurrency
    patterns. And for that, I would say the actor model is the way to
    go." The JS caller chooses what overlaps by choosing the target;
    the README is to say so beside `asyncCall`, with the Guide's
    idiom of a clone per request.
    Steve's example of what the queue gives (2026-12-12): a method
    that loads a value asynchronously and caches it. In JS, callers
    that arrive together each start the load, and the logic to make
    them wait for the first, with cancel and errors handled, is "a
    bit of a pain to add". Tried that day with five callers at once
    and a 30 ms load: 5 loads when each call has its own coroutine
    (`io.call` now), 1 load through the actor queue, the same total
    time, and the method is the plain
    `if(cached isNil, cached = JS load await); cached`. Notes
    (Claude's): each caller has a Future of its own, so one caller
    cancelling, or the load failing for it, leaves the others queued
    and the next one loads again. The queue holds every message to
    the object, not only that method, so an unrelated call waits
    behind a load; and a caller inside Io gets the queue only by
    using `futureSend`, since a plain send runs the method at once.
  - **Cancelling is a message to Io** (2026-12-09: "shouldn't we have
    JS's cancel of the promise send a message to Io to tell it that
    request was cancelled?"). The JS Promise that `io.asyncCall`
    returns has a `cancel()`. It sends a cancel message across the
    bridge to the Io Future of that call ("sounds good", 2026-12-09).
    With the actor send, that Io Future is the one `futureSend` already makes.
  - **A callback handed to JS need not be a block** (2026-12-10: "do we
    have to use a block? Why not an actor object with a standard
    activation method?", and "doesn't have to be used as an actor (all
    objects are actors in Io)"). This works today: any Io object handed
    to JS arrives as a callable JS proxy, and JS calling it sends the
    Io message `call`. A handler that needs to wait queues the work on
    itself, in plain Io:
    `Handler call := method(event, self asyncSend(clicked(event)); nil)`.
    Tried with Node's `EventEmitter`: two events emitted back to back
    were handled in order, the second starting after the first had
    finished its wait.
  - **An actor Future can hold an error** (2026-12-10: "sounds good -
    please add that to the plan"). Today, and on the `native` branch
    too, a message sent with `futureSend` that raises never settles its
    Future:
    the actor loop hands the exception to `handleActorException`, which
    prints the stack, and whatever waits on the Future waits for good.
    The change, in `libs/iovm/io/Actor.io`, for every host:
    - `Future` gets an error slot and a way to set it (`setError`; the
      name is open), which the actor loop calls when the message
      raises.
    - Waiting coroutines are resumed either way. One that was waiting
      on the result gets the exception raised where it touched the
      Future, so `try` around the use of `obj futureSend(foo)` works as
      it does
      around a plain send.
    - `handleActorException` is still called, so an object can log or
      recover. Its default prints the stack only when nothing can be
      waiting (an `asyncSend`); otherwise the waiter receives the error.
    - A `FutureProxy` whose Future failed has no result to become. It
      stays a proxy and raises the stored exception each time it is
      touched, as a rejected JS Promise rejects for every `await`.
  - **An Io Future that crosses to JS arrives as a JS Promise**
    (2026-12-11: "yes on returning a promise"). It is the mirror of
    what exists: a JS Promise returned to Io arrives as an Io Future
    (`JSFuture`). It applies wherever a value crosses: the return value
    of a JS-to-Io call, and an argument Io passes to a JS function.
    With it, a handler written
    `call := method(event, self futureSend(clicked(event)))` gives its
    JS caller a
    Promise, `io.asyncCall(target, "foo")` is a synchronous call that
    returns `target futureSend(foo)`, and the bridge has one rule, which
    is JS's
    own: a JS-to-Io call may not wait, but it may return a Future.
    Found while trying it (2026-12-10), and told to Steve before his
    yes:
    - Today a pending actor Future reaches JS as a proxy for the Io
      reference. When the Future becomes its result the proxy follows,
      since the handle is to the reference, but JS still holds a proxy
      where a number would have crossed by value. A message JS sends
      it while it is pending waits, so that call returns `null`.
    - A Future that has already resolved is its result, and crosses as
      that value. So a plain call that returns a Future Io stored
      earlier can give JS a value where it expected a Promise. JS's
      `await` accepts both.
    - The bridge must tell a pending Future without sending it a
      message, since any message makes it wait: a raw look at its
      slots from C.
    - A failed Future that JS ignores is an unhandled rejection, which
      ends a Node process by default. Claude's recommendation: follow
      JS and don't hide it; a handler whose result nobody wants uses
      `asyncSend`. Agreed "for now" on 2026-12-13 (below).
    - A Promise handed back to Io should arrive as the Io Future it
      was made from, as an Io object's proxy does.
  - **`io.asyncCall` always returns a JS Promise at once, never a
    value** (2026-12-11). That holds when the Io method finishes
    without waiting, and when the call itself is wrong (not an Io
    object of this VM, the VM gone): the Promise rejects, and
    `asyncCall` does not throw.
  - **A cancel belongs to the caller that made it, and a plain send
    skips the queue** (2026-12-12, on the cached-load example above:
    "that's exactly the behavior we want").
    - A synchronous send does not go through the actor queue: "There
      shouldn't be any expectation of going through the queue if
      you're doing a synchronous call. And we wouldn't want it to, as
      it would make it trivially easy to get stuck in a deadlock
      situation."
    - Cancelling one call ends that call and nothing else: "We also
      don't want an abort to prevent future use of the method. It
      might be that it was aborted because it took too long or
      something changed for that caller that wouldn't apply to other
      ones." The object, its queue and the other callers' Futures are
      untouched, and the next caller runs the method afresh.
  - **Timeouts** (2026-12-12). Steve asked which direction a timeout
    is for, pointed again at strvct's promise (`beginTimeout(ms)`
    starts a timer on the promise; when it runs out the promise
    rejects with its label and the time; settling the promise stops
    the timer), and on the Io coroutine doing the work said: "It
    seems like it should raise an exception that it gets a chance to
    deal with, maybe." Decided ("Yes, that sounds good", 2026-12-12):
    a timeout is a cancel that a timer makes, with an error that says
    it timed out, so it needs no mechanism of its own. It is set by
    whoever holds the Future, in any of three places:
    - JS waiting on Io: on the JS Promise from `io.asyncCall`. The
      cancel goes to the call's Io Future, and the Io coroutine
      running the method gets the exception at its wait point.
    - Io waiting on Io: on the Future from `obj futureSend(foo)`. The
      same, with no JS involved.
    - Io waiting on JS: on the Io Future (`JSFuture`) for a JS
      Promise. The waiting Io coroutine gets the exception at its
      wait. The JS work can't be told, since a JS Promise has no
      cancel, and carries on with its result unused.
    Where strvct differs: its timeout rejects the promise, which tells
    the waiters; in JS there is no running task to tell. In Io there
    is a coroutine, and it is told first. Limits: the exception
    arrives where the Io code waits, so code that never waits runs to
    its end and its result is dropped; and a method that catches the
    exception and returns normally has still been cancelled, so its
    caller gets the timeout error.
  - **`proxy.call(a, b)` stays the Io message `call`** ("ok for now",
    2026-12-09), where a JS function's `call` would take `a` as `this`.

  - **An Io block that JS calls follows the synchronous rule too, and
    a failed Future that JS ignores is left to JS** (2026-12-13, to
    the two questions the bridge step was waiting on: "On 4, let's say
    yes for now. But eventually it would be nice if we supported
    promises somehow.").
    - A block used as an event handler that waits works today (JS gets
      `null`) and will raise. The replacement is an object with `call`
      that queues the work on itself, or a block that returns a Future,
      which JS receives as a Promise.
    - A failed Io Future that reached JS as a Promise and that nothing
      in JS handles is an unhandled rejection, which ends a Node
      process by default. A handler whose result nobody wants uses
      `asyncSend`.
    - "For now", and the wish that follows it, mean this is not the
      last word. Claude's reading of the wish, not confirmed: a block
      that JS calls and that comes to a wait could hand JS a Promise
      at that point and carry on when the wait ends, as a JS `async`
      function does, so that the same block works whether or not it
      waits. Not designed. What it would have to settle: JS code that
      wanted a value at once gets a Promise only on the calls that
      happen to wait.

  Proposed by Claude, not yet agreed:
  - **One protocol for both kinds of Io Future**, the actor `Future` and
    the `JSFuture` (state, label, a way for the holder to fail it, a
    timeout), drawing on the Promise category in strvct that Steve
    pointed to on 2026-12-09 (`Promise_ideal.js`: a promise its holder
    can settle, a label, `beginTimeout`). Where Claude would differ
    from strvct: the npm package does not change the global `Promise`
    (`cancel()` is on the Promise that `io.asyncCall` returns).
  - **What cancel does** (agreed 2026-12-15, and built that day: see
    "Cancel and timeout" under "Recently done"). A call still in the
    actor queue is removed and its JS Promise rejects. A call that is
    running and parked gets an Io exception at its wait point, so its
    own handlers run, and the JS Promise rejects only when the Io code
    has finished unwinding. The actor then takes its next message.
    That a cancel ends one call and nothing else was decided earlier
    (above); the rest was Claude's proposal, put to Steve as three
    points on 2026-12-15: "Those all look good to me."
  - **A wait that would deadlock raises** (built 2026-12-13, released
    `2026.12.15`). The Guide ("Auto Deadlock Detection") says a future checks, before it waits,
    whether the wait would deadlock, by following the connected
    futures, and raises an exception if so. Steve, 2026-12-13: "We did
    have the check for deadlocks", and, asked what became of it, that
    it works "by walking back through the waiting coroutines" and
    should be implemented on the new system.
    - **Where it went.** It was in the C Future (`IoFuture.c`,
      release 2005-10-13) and was not carried over when actors and
      futures were rewritten in Io for release 2005-12-05. No commit
      in the git history (from 2007) has it; the Guide kept the
      section. Tried 2026-12-11 under wasmtime, an actor waiting on
      its own later message ended the program with "Scheduler:
      nothing left to resume".
    - **What is built.** `Future waitOnResult` sends `wouldDeadlock`
      before it parks the coroutine. Only an actor's own coroutine
      settles the Futures in its queue, so the walk starts at the
      coroutine about to wait and collects what would wait with it:
      the coroutine running it with `try`, the Futures queued on its
      actor, the coroutines parked on those, and so on. If the Future
      being asked for is among them, the wait raises "Future
      deadlock: ..." in the waiter. The Future is left pending: the
      wait fails, not the message, so the actor goes on to it once
      the waiting message has ended.
    - **It must not raise for a wait that could end** (the rule for
      the background stop, applied here). Only waits on Io Futures are
      followed. A coroutine on a timer, awaiting a JS Promise, or
      yielding in a loop is counted as not waiting, so a chain through
      JS (an Io method awaits a JS function, which makes another
      `asyncCall` to the same Io object) is not detected; there the
      timeout and cancel are the way out. A coroutine an exception
      took out of its wait is not counted as parked.
    - **Found on the way.** `parentCoroutine` does not mean "is
      waiting for this one to end": the VM sets it on a coroutine
      first switched to from another's `yield` or `pause`. `try` now
      also records `tryCaller`, which does mean that.
    - **Also found: a message could start while the handler for the
      one before it was still waiting** (fixed 2026-12-13, same
      branch). `actorRun` takes an empty queue to mean the actor's
      coroutine is paused between messages, and wakes it. A failed
      message was taken off the queue before `handleActorException`
      was sent, so a message arriving while the handler waited woke
      the coroutine out of the handler and ran first. Seen with the
      handler run inside `try`, as #590 has it; master was not tried.
      The message now stays first in the queue until its handler has
      finished.
    - **Decided.** Claude put two choices to Steve with a
      recommendation for each. Steve, 2026-12-13: "Let's go with your
      recommendations on those decisions".
      - **The exception has a proto of its own,** `Future Deadlock`,
        a clone of `Exception`, so `e catch(Future Deadlock, ...)`
        tells it from other failures. From JS, the `ioError` of the
        rejection is one. The name is Claude's, and is to be looked
        at again with the names for the cancel and timeout
        exceptions.
      - **A circle with a timeout in it still raises at once.** When
        a wait can end by timeout or cancel (step 3), such a circle
        does end, later, with the timeout's exception. The check does
        not look for that: a wait that only a timeout can end is a
        fault in the program, and raising at the wait says where it
        is (the reason is Claude's).
  - The names `cancel`, `setError` and the timeout's are placeholders.
    As built: `Future cancel`, `Future timeout(seconds)`, `Future
    Cancelled`, `Future Timeout`; in JS, `promise.cancel()` and
    `promise.timeout(ms)`.

  Raised by Steve on 2026-12-11, to be discussed (the notes under each
  are Claude's first thoughts, not agreed):
  - **A cancelled status on a Future**: "setting some kind of cancelled
    status on a future (might be one per waiting coroutine or
    something)". Two things could be meant by cancel, and the status
    differs: the work is abandoned, which is a state of the Future that
    every waiter sees; or one coroutine stops waiting, which is a fact
    about that waiter and leaves the Future as it was. For an
    `asyncCall` the JS Promise, the Io Future and the actor message are
    one to one, so the first applies.
  - **`io.asyncEval(code)`, separate from `io.eval(code)`.** Today
    `io.eval` returns a JS Promise, so by the naming above it is the
    async form under the plain name. `asyncEval` can be added as its
    name at once, with `eval` kept working. Making plain `eval`
    synchronous is a second step with a cost: `await io.eval(...)` is
    in every program written so far, and today's eval resolves with a
    record of status and printed output where a synchronous one would
    more naturally return the value. `io.lobby.doString(code)` is a
    synchronous eval today.
  - **What a Future does when its message fails, chosen by whoever made
    the send**: "1) throw on error 2) return the error value as the
    result 3) return some other value on error, such as null. My
    concern is other code that might indirectly be waiting on a future
    e.g. fetch this array of urls". This fits `become`: under 2 and 3
    the Future resolves, to the Exception object or to the given
    value, and the proxy becomes it like any result. Throwing stays
    the default, so that a failure is not silent. The same choice
    should exist on a `JSFuture`.
  - **Messages meant for the Future carry a prefix**, "to make it clear
    that it's a future method, like futureSetErrorBehavior() or
    something". The proxy forwards every message it does not hold a
    slot for, and waits, so what is meant for the Future needs names
    no result would use. What exists today: the proxy's own slots
    start with an underscore (`_future`, which returns the Future
    object behind it, `_become`, `_forward`); `Object` uses the words
    as prefixes (`futureSend`, `futureSetMessage`, `actorRun`,
    `handleActorException`); and the Guide says a future implements
    "two methods" without naming them. A `future` prefix on a small
    fixed set of slots the proxy answers itself reads better than the
    underscore and matches `futureSend`. Two things found while
    checking:
    - With `futureSend` a message for the Future follows the send:
      `obj futureSend(foo(1)) futureSetErrorBehavior(...)`. With the
      `@` form it would not: `obj @foo(1) bar(2)` parses as
      `obj @(foo(1) bar(2))`, so `bar` goes to the actor.
    - Once the proxy has become its result, its own slots are gone. If
      `Object` answers the same `future` messages as an already
      resolved value would, code can send them without knowing
      whether the Future has resolved.

  The `@` and `@@` forms (Steve, 2026-12-11: "I thought I deprecated
  the @ and @@ syntax"). The Guide teaches only `futureSend` and
  `asyncSend`. The code does not follow it: `Actor.io` defines `@` and
  `@@` and makes the two words aliases of them, nothing warns, and the
  Tutorial, both READMEs and the tests use the symbols. This item is
  written with the words. Steve suggested the operator table
  (2026-12-11: "how about changing the operator table for @ and
  @@?"). Tried that day:
  - The level an operator has in the table decides only how it groups
    against other operators. Any operator takes the whole run of
    messages after it, so no level makes `obj @foo(1) bar(2)` send
    `bar` to the Future.
  - Taken out of the table, `@` is an ordinary message name.
    `obj @(foo(1)) bar(2)` then means what
    `obj futureSend(foo(1)) bar(2)` means: the actor runs `foo` and
    the sender sends `bar` to the Future. The old spelling
    `obj @foo(1)` fails, today with "nil does not respond to 'name'",
    which would need to become a message that says what to write.
  - Today `obj @foo(1) bar(2)` hands the whole chain to the actor,
    which runs `bar` as well. Its equivalent in words is
    `obj futureSend(foo(1) bar(2))`.
  - The table can be changed while a program runs, so code that wants
    the operator back can add it.
  Decided (Steve, 2026-12-11: "Ok, I agree with your recommendation"):
  make the words the definitions and move the Tutorial, READMEs and
  tests to them; for one release warn when `@` or `@@` is used as an
  operator; then take both out of the table, with an error for the
  old spelling that says what to write. `?` stays. Removing them
  makes old code fail where it stands; it does not change what any
  line means, which a new grouping rule for `@` would.
  Why they were there, as far as the history shows: the table had
  them at level 0 in the first commit (2007), and that year's Guide
  describes "placing a @ or @@ before the message name". The table
  was the only way to spell a prefix, and level 0 makes it bind
  tightest. Taking the whole chain is what every operator does, not
  something chosen for `@`. The Guide moved to the words on
  2010-04-15 (54721698).

  Found on 2026-12-12 while checking whether this is ready to build
  (Claude's, told to Steve):
  - **An actor whose coroutine is ended never runs again.** Tried: a
    queued message that loops, stopped with `interruptBackground()`.
    Its Future never settled, and a later message to the same object
    was never run, because the object still holds the finished
    coroutine. With `asyncCall` on the Lobby as the usual entry from
    JS, one stopped method would end every later call. The actor must
    notice a finished coroutine and start another, and the message
    that was running must fail with the error that ended it.
  - **A JS Promise that Io received does not go back to JS as itself.**
    Handed back, the Io Future for it arrives in JS as a proxy. It
    should arrive as the original Promise, the mirror of the round
    trip already listed for an Io Future.
  - **Cancel from JS, and JS's own idiom.** A `cancel()` on the Promise
    that `asyncCall` returns is lost on the Promise that `.then`
    returns from it, so the caller has to keep the first. JS code that
    cancels usually holds an `AbortSignal`; one line connects it
    (`signal.addEventListener("abort", () => p.cancel())`), so
    taking a signal directly is a convenience to consider, not a need.
  - **A cancel is not passed on.** A method that is cancelled while it
    waits on another object's Future gets the exception; the other
    object's work carries on unless the method cancels it. JS's
    `AbortSignal` works the same way: it reaches only what it was
    handed to.
  - **Stale wake-ups.** A coroutine taken out of a wait by a cancel
    must also be taken off whatever it was waiting on (a timer, a JS
    Promise's waiters, a Future's waiters), or the later arrival
    resumes it at some other wait. The fault fixed in the bridge
    follow-ups was of this family, so each kind of wait gets a test.
  - **The bridge's wire format changes** (a Future crossing as a
    Promise), so `io_abi_version` goes up.
  - Checked and fine: one Exception can be raised to several waiters
    (`pass` twice gave the same object and message both times).

  What changes for code written against `2026.12.09`, to be named in
  the release notes and told to the author of #582 (the follow-up
  posted there names `io.call` and says several calls can be in
  flight):
  - `io.call` keeps working as an old name for a release or two.
  - Two calls to the same Io object no longer overlap. Measured
    2026-12-10, each call waiting 40 ms on a JS Promise: 43 ms for both
    as `io.call` does it now, 83 ms as actor sends to one object, 42 ms
    as actor sends to two objects. Methods on the Lobby show this most.
  - A plain proxy call whose method waits throws, where it returned
    `null`.
  - If blocks follow the rule (see above), a block used as a handler
    that waits raises, where it waited. `browser/README.md` says it
    may wait, and one test covers it.

  How this sits with Direction (Claude's reading, not agreed): inside
  Io, code that waits and code that doesn't are still written the same
  way; the new limit is at the boundary, where a JS caller that wants a
  value at once is under JS's rule. "Don't break what running code
  expects" is the principle under strain, since two of the changes
  above alter the meaning of code that runs today. The case for them
  is that the present answers are a silent `null` and a wait nobody can
  end, the release is days old, and its one known user asked for both.

  Found on 2026-12-13 while building step 1 (Claude's, told to Steve
  that day; he said yes to fixing it next):
  - **A coroutine that finishes returns to the coroutine that started
    it, wherever that one is.** The starter may be on the run queue
    (it called `yield`) or waiting on something else (a timer, a
    Future). It is resumed in the middle of that wait, and its entry
    on the run queue is left behind, to resume it once more at some
    later wait. Both of these are so on master before step 1:
    - `coroDoLater(1); yield; e := try(wait(0.01); Exception raise("x"))`
      leaves `e` nil. The `try` returns before its body has finished
      and the exception is lost.
    - Two coroutines started with `coroDoLater` that each `yield` a
      few times, followed by `Scheduler waitForCorosToComplete`: it
      never returns.
    It is of the stale wake-up family above, and cancel and timeout
    will depend on waits that end only for their own reason. Step 1
    avoids it in one place (a handler that raises no longer ends the
    actor's coroutine) and does not fix it. The likely fix (Claude's,
    to be worked out while building): `yield` takes its own entry off
    the run queue when it is resumed some other way, and a finished
    coroutine returns to the coroutine that last resumed it. Part of
    it is in the C coroutine code.
    Fixed 2026-12-13; see "A coroutine that finishes no longer wakes
    the one that started it" under "Recently done" for the rule that
    was built.

  Found on 2026-12-13 while merging steps 2 and 4 (Claude's, told to
  Steve that day; he said yes to fixing it on 2026-12-15, and it was
  fixed that day: see "A time slice no longer ends inside the VM's
  coroutine bookkeeping" under "Recently done", which also has what
  else turned up):
  - **A time slice can end partway through the Scheduler's own
    bookkeeping.** With a time slice set (browser and Node only), the
    host parks whichever coroutine has used up the slice, wherever it
    is. `yield` and `pause` are protected from that (`hostNoSlice`);
    a `wait` is not until it reaches its `pause`. A coroutine parked
    inside `Scheduler addTimerAt`, where it walks `timers` to find
    its place, comes back to a list that another coroutine's `wait`
    has changed, and raises "nil does not respond to 'at'" or "index
    out of bounds". The coroutine ends there and the error is
    printed.
    - Seen once in CI (PR #592), as a failure of the Node test
      "background code that never waits is reported, and stopped only
      when asked". On a machine made busy (40 copies of that test at
      once on 18 cores) it failed in 9 of 160 runs on master with
      step 1, 12 of 160 with step 2 added, and 14 of 160 with steps 2
      and 4 and the deadlock check. So those did not bring it; how
      far back it goes was not looked at. With 10 copies at once or
      fewer, no failure in 46 runs.
    - When that test fails its VM is never disposed, and the Node
      process does not exit: the CI job ran until it was cancelled.
    - The likely fix (Claude's, not agreed): the Scheduler methods
      that change `timers` and the run queue get the protection
      `yield` and `pause` have.

  Order of work (Claude's suggestion, put to Steve on 2026-12-12; he
  said to start building that day):
  1. **Built 2026-12-13** (see "Actor Futures that can fail" under
     "Recently done"): the actor Future's error state, the words as
     the definitions with a warning for `@` and `@@`, and an actor
     that outlives its coroutine. Inside Io only, so every host gains
     from it.
  2. **Built 2026-12-13** (see "A coroutine that finishes no longer
     wakes the one that started it" under "Recently done"): the
     scheduler fault above, in a PR of its own (Steve, 2026-12-13: yes
     to doing it next).
  3. **Built 2026-12-15**: ending a parked coroutine's wait with an
     exception (see "A coroutine's wait can be ended with an
     exception" under "Recently done"), then the timeout and cancel on
     both kinds of Future (see "Cancel and timeout" there). The names
     are open.
  4. **Built 2026-12-13** (see "JS-to-Io calls follow JS's rules"
     under "Recently done"): an Io Future crossing to JS as a Promise,
     `asyncCall` as an actor send, the synchronous rule and its error
     text. The two answers it waited on came that day (above). Done
     before step 3, which it does not depend on.
  5. README, `index.d.ts`, `agents/wasm/subplans/Async.md`, release
     notes. The first three were written with each step. Left: the
     release notes entry, at release time, and the Guide, which does
     not yet mention `cancel`, `timeout`, or a Future that fails.

  Also measured, and not part of this item: a JS-to-Io proxy call of a
  method that returns `1` costs about 14 µs and an `io.call` about 19
  µs, where making a coroutine and running the method on it costs
  about 2 µs and an Io-to-Io send 0.04 µs. If call overhead comes to
  matter, the crossing is where the time goes, not the coroutine.

Parked, worth doing only if a real use turns up:

- **A long tail recursion keeps every caller alive.** Found 2026-12-03
  while fixing #568; the analysis is Claude's, and the decision
  (2026-12-16, below) is Steve's. A tail call reuses the frame, so
  depth stays flat, but the
  new Call's `sender` is the old locals, whose `call` slot holds the old
  Call, whose `sender` is the locals before that. Nothing in the chain is
  ever released. Measured: 100,000 tail calls, 0.44 s and 78 MB; a
  million, 28.5 s and 503 MB (the collector marks the whole chain on
  every sweep).
  - An experiment that cleared the old Call's `sender` and `target` at
    each tail call, and trimmed the frame's retain pool, ran the million
    in 1.38 s at a constant 32 MB. Both changes were needed.
  - That version is wrong for Io as it stands. `resend` reads
    `call sender call sender`, so `init := method(resend)` (a tail call)
    would hand the resent method a nil sender. `super`,
    `relayStopStatus` and the deprecation warning read
    `call sender call`. A method that forwards an unevaluated argument in
    tail position (`method(inner(call evalArgAt(0)))`) needs its own
    Call's sender when `inner` evaluates the argument later.
  - A version that would keep those working: release a tail caller only
    two tail calls later (so a method always has its sender and its
    sender's sender), and only when neither it nor the method it called
    mentions `call` and its locals have not escaped. What changes is that
    code reading three senders back through a chain of tail calls gets
    nil. The check on "mentions `call`" can't see `doString` and similar,
    so it is a heuristic.
  - **Built, then taken out, 2026-12-16.** The work on what a call
    recycles (see "Recently done") included the version above, with a
    stricter check: callers were released at a tail call when the method
    called, and the arguments of the message, had none of eleven words in
    their code (`call`, `thisLocalContext`, `thisContext`, `doString`,
    `doMessage`, `doFile`, `doRelativeFile`, `perform`,
    `performWithArgList`, `getSlot`, `getLocalSlot`). A million turns ran
    in 1.2 s at a level 80 MB, and the library's own uses (`resend`,
    `super`, `call delegateTo`, `?`) kept working. Three things could
    still tell the difference:
    - a method called in the ordinary way from the tail-called one,
      walking three senders up;
    - a method whose message tree was edited in place after it had run;
    - any method that reached the same objects under another name.
      `Object here := Object getSlot("thisLocalContext")`, and a helper
      `callOf := method(l, l getSlot("call"))`, and a method using
      `here` and `callOf` has none of the eleven words in it. Tried: it
      saw the wrong caller. The check went by names, and a name in Io
      is a slot anyone can fill.
  - **Steve, 2026-12-16**, asked which way to go: "Io really doesn't
    have any practical applications at the moment. It's mostly an
    experiment in going all the way when it comes to being dynamic and
    flexible. So I think we shouldn't take any shortcuts here, but
    instead should make a note to review it as time goes by." And on
    what the experiment is for: "My hope with all of this, and I say it
    with some skepticism, is that if we can build a simple enough and
    elegant enough system that will lend itself towards elegant and
    powerful optimization techniques. I haven't seen much evidence for
    that yet, and I'm not well versed in optimization techniques at
    all, but I'd like to see how far we can go down that path to see if
    there's anything there."
  - So a tail call releases nothing a program could look at. The
    callers are released when the frame returns. A tail-recursive
    method grows by one locals object and one `Call` for each turn, as
    it did: a million turns, 576 MB and 55 s. Three tests in
    `TailCallTest.io` hold this: every caller in a chain of tail calls
    can be found, including by a method that never says `call`.
  - **To look at again** (Claude's notes, not agreed):
    - *The time is the collector's, and can go without touching the
      language.* The memory follows from the rule that every caller can
      be reached. The 55 s does not: the collector runs every 10,000
      allocations however much is alive, so it marks a growing set over
      and over. An experiment (not kept) that ran it after a number of
      allocations at least half the objects alive: the same million
      turns in 2.1 s, 2 µs a turn at 100,000 and at a million, same
      576 MB. That would help any program with a lot alive, not only
      this one. It lets more garbage wait (a short run that peaked at
      87 MB peaked at 187), so it needs measuring in the browser before
      it is proposed.
    - *Bounded space needs a rule, not a check.* A program can only
      lose its callers safely if the language says a method that has
      made a tail call is no longer anyone's sender, as Scheme does.
      That is a change to layer 1, simple to state, and it would break
      `resend`, `super` and `call delegateTo` as they are written when
      they are reached by a tail call. Anything short of the rule is a
      guess about what code will do later.
    - *What would make a guess safe* is being able to take it back. A
      guess that only skips work can be undone (do the work when the
      guess fails). Releasing a caller can't be: once its locals have
      been given to another method there is nothing to restore. So this
      one does not fit the usual way a dynamic language is made fast,
      which is to assume, check, and fall back.
- **What still can't wait.** `Date cpuSecondsToRun`, and Io callbacks JS
  calls synchronously during an Io call (not fixable from the Io side).
  The comparison block of `sortBy` and `sortInPlaceBy` was on this list
  until 2026-12-15 (see "Recently done").
- **Ctrl-C in the terminal REPL** (the rest of #441). WASI delivers no
  signals, so under wasmtime Ctrl-C ends the process. Nothing to do until
  the host offers a way.
- **Io as a component, the rest.** Part 1 is built (`embed/`, see
  "Recently done"). Deferred until someone needs them: copying a whole
  List or Map in one call (`to-tree` / `from-tree`), callbacks into the
  host, and Io importing other components. See
  [Component.md](../../agents/wasm/subplans/Component.md). The interface may still
  change with feedback on discussion #559.
- **Left over from the primitives audit** (see "Recently done"), none
  known to cause a fault:
  - The bad-argument sweep runs `io_static`, so it doesn't reach `BigInt`
    (registered only by the embed component) or the JS bridge primitives
    in `browser/`. `BigInt` was read by hand, and the script that
    looks for a typed fetch with no check after it found nothing in
    `browser/` or `embed/`. Running the sweep against those builds would
    close the gap.
  - The array library records an unsupported operation as a pending
    error, which `IoCFunction_activate` raises when the primitive
    returns. One recorded outside a primitive would be raised by the next
    primitive to return. No path that does this was found.
  - A `File` that redirected standard error with `reopen` is no longer
    closed when collected, the same as standard output and input.
  - The sweep uses 14 fixed argument lists, not random ones, and in wasm
    a stray read inside linear memory doesn't trap.
- Phase 4g (rich JS objects) and Phase 5 (compacting collector):
  deferred. Phase 7 (WASI 0.3): blocked on the toolchain; the local
  wasmtime is still 42.0.1 and the plan needs 46 or later.

Wanted eventually. Not scheduled and not waiting on a user: these are
intentions, recorded so that nearer work doesn't close them off.

- **A much faster Io** (Direction, goal 9). The implementation gets
  faster and the language stays as it is. Two routes are described on the
  site's Future Work
  ["Performance"](../Technical%20Notes/Future%20Work/Performance/_index.md)
  page, a pure JavaScript interpreter and a more optimized WASM VM;
  neither is chosen.
  - **Within the WASM route, bytecode is not the first step.** Steve
    asked whether a bytecode interpreter would make sense; Claude's
    assessment was not now, and probably not as the main step, and
    Steve agreed (2026-12-24). Almost everything a bytecode compiler
    would settle ahead of time can change while an Io program runs, so
    it would mostly emit message sends. Better: make the message tree
    faster (shared layouts for objects, more that a message remembers),
    and later compile hot methods to WebAssembly from what it learned.
    The page had made bytecode a foundation; it is revised.
    The plan, with the state of the WebAssembly features it could use,
    is [Compilation.md](../../agents/wasm/subplans/Compilation.md).
  - **First, measure** where the time goes in a few real programs.
    That tree walking costs less than lookups and object creation is a
    judgement so far. Not started.
- **Ideas from strvct at the language level** (Direction, goal 10;
  Steve, 2026-11-29). Three related pieces, none designed yet. The
  descriptions of how each might look in Io are sketches.
  - **Slot annotations.** In strvct a slot is described by an object
    that states its type, whether it is saved, whether it can be edited
    and whether views follow it, and storage, screens and schemas are
    derived from those statements at runtime. In Io a slot is a name and
    a value with nothing attached, so this needs somewhere for a slot's
    declarations to live and a way to read them.
    A constraint (Steve, 2026-11-29): no infinite regress of objects
    made of slots that are themselves objects made of slots.

    Steve's leaning (2026-11-29, not settled): annotations are sparse,
    so only a slot that declares something has any, and they live in a
    low-level structure of their own with a parallel inheritance that is
    also differential. He is unsure whether strvct's model (slot objects
    kept on the prototype) is better. Strvct had no access to its
    runtime, so its model was shaped by what JavaScript allows; Io has
    no such limit. A low-level home may also suit security (below).

    Claude's notes on that, not agreed:
    - If the inheritance is differential field by field, the structure
      behaves like an Io object whose proto is the same slot's
      annotations in the proto. It could be exactly that: an ordinary
      object in a low-level place. Then there is a new place to look
      but no new inheritance rule.
    - With access to the runtime, checks need not be limited to
      generated setters. `setSlot` and `updateSlot` could consult the
      annotations, and slots that declare nothing would behave as now.
  - **Protocol-based type checking** (the next entry) is one kind of
    annotation: what a slot accepts.
  - **Transparent persistence.** Objects are saved and restored without
    the program containing code to do it: the VM, or a library working
    from the annotations, tracks what changed and stores it. The
    browser build has no file system, so where the data lives depends on
    the host.

  A closer look at strvct (Claude, 2026-12-03). Steve asked on
  2026-11-29 for a closer look at "what ideas would map well to
  implement as part of a language". Claude read strvct's overview,
  slots, notifications, persistence, lifecycle and plan pages. Every
  item here is Claude's proposal and not agreed, except where Steve is
  quoted. They are in the order Claude would build them, and each says
  what it needs first.
  - **A hook on slot writes, in the VM.** strvct depends on every write
    going through a generated setter: a write that goes around the
    setter posts no notification and is never saved. In Io every write
    is already a message (`setSlot`, `updateSlot`, `newSlot`), so one
    hook beneath them gives will-update and did-update, dirty marking
    and change notification, and `obj name = x` cannot go around it.
    This is the slot half of the mutation tracking described under
    "Kinds of send" and "Mutation transactions" below; the call at the
    top of each mutating primitive is the other half. The two together
    are what Claude would build first, since read-only sends,
    transactions and persistence all stand on them. The work is about
    the size of the primitives audit and can be checked the same way.
    To measure before anything else (Direction, "Measure"): writing a
    slot is the busiest path after the message send itself, and locals
    are written on every call, so the test has to cost almost nothing
    for an object nobody is watching. Needs: nothing.

    Agreed in principle by Steve, 2026-12-04 (see his answers below):
    the hook is acceptable if it measures as nearly free for objects
    that declare nothing, and it is built first.

    Found 2026-12-04 while reading the slot-write code (Claude): part
    of this is already in the VM, left from classic Io's persistence.
    Every object has an `isDirty` bit. The slot setter sets it on every
    write, as do the mutating List and Date primitives and a few of the
    mutable Sequence ones; Map sets it nowhere. `Collector dirtyObjects`,
    `Collector cleanAllObjects` and `Object markClean` read and clear
    it. `Object hasDirtySlot` always answers false, since the per-slot
    bits behind it are gone, and every new object starts dirty. So
    marking an object dirty already costs one store on every slot
    write, locals included, and no feature is built on it today. What
    the hook adds to that path is a test and, for a watched object, a
    message. All slot writes from Io and from C go through one inline
    function (`IoObject_inlineSetSlot_to_`), apart from a few places
    that fill a new locals object or update a loop counter.

    A first measurement (2026-12-04): the lookup cache fix (see
    "Recently done" once it is merged) added a test of one flag bit to
    that function, and the `localSets` and `slotSets` rates in
    `bench/micro.io` did not move (about 7.1 and 5.2 million a second
    before and after). The hook's test would be a second bit in the
    same word.
  - **A pool and an owner are the same thing.** In strvct a pool is one
    document, and it is already the unit of sync, of permission and of
    lifecycle; a reference from one pool into another "keeps nothing
    alive and grants no permissions" (its Capabilities & Permissions
    plan). That is the owner boundary described under "Security and
    capabilities" below. So the unit that is saved and the unit that is
    protected should be one concept in Io, not two. Needs: owners.
  - **Lazy slots, as a fault the VM raises.** A slot whose value is
    loaded the first time it is read; strvct shipped this in 2026 with
    a placeholder in the slot. It works in today's Io with no VM change
    (tested 2026-12-04, with a loader that waits): the slot holds an
    activatable placeholder whose `activate` loads the value, stores it
    in the slot and returns it. That version is fragile in two ways:
    `activate` runs with the receiver as `self`, so it has to find its
    placeholder by the name of the message, and keeping the placeholder
    in a local activates it again. A VM version would be a mark on the
    slot and one message to the object asking it to load that slot.
    Where Io is ahead of strvct: any coroutine can wait, so a load from
    slow storage needs nothing like strvct's promise-wrapped slots. The
    read just takes longer. Needs: somewhere to mark the slot (slot
    annotations, above).
  - **A hook at the end of a turn.** strvct posts its notifications and
    saves its dirty objects once, at the end of the event loop. Both
    are library code in Io, but they need the scheduler to offer "run
    this once before control goes back to the host". The JS host has
    such a moment, when Io returns to JS; the command line would need
    an equivalent (also noted under security below). Needs: nothing.
  - **Cloud persistence as a transaction commit.** Steve, 2026-11-29:
    "maybe cloud persistence is part of the picture". strvct's cloud
    pools commit a pool against the version it was loaded at, in one
    atomic step, and the answer is committed, conflict or refused. If a
    transaction (Direction, goal 12) is the unit that is committed, a
    conflict is a rollback and a retry, a refusal is a rollback and an
    exception, and local and cloud storage differ only in the host
    function behind the store. Needs: mutation tracking, transactions,
    pools.
  - **Stacks that can be saved.** Steve, 2026-11-29: "with persistable
    stacks, maybe we could do some interesting advanced features there
    - like migrating tasks between local and cloud, or different cloud
    locations, copying a live task, etc". Frames are already heap
    objects, and `Continuation asMap` already writes a stack out, but
    it keeps only numbers, strings, nil, true and false: any other
    object is reduced to its type name and slot names. With pools, a
    reference to an object becomes its id in the pool, and a parked
    coroutine is one more record. Moving a task is then: commit the
    pool, load it somewhere else, resume. Copying a live task is
    copying its records. The pool's version check also answers who is
    running it, since a second host's commit fails. The hard parts:
    handles to things in the host (JS objects, pending Promises, open
    files) do not travel; two hosts may hold different versions of the
    code; and only a coroutine parked at a wait or a yield can be
    saved, not one inside a primitive. Claude thinks this is the most
    distinctive thing Io could offer, and the furthest off. Needs:
    everything above.
  - **Left in strvct:** keeping views in step with the model, and its
    three-phase initialization. Both belong to a user interface
    framework, not to a language.

  Two questions this raised, and Steve's answers (2026-12-04):
  - Goal 10 names slot annotations and transparent persistence. Do
    cloud persistence and saved stacks belong in it too, or stay here
    as possibilities? Claude suggested they stay here until one of
    them has a working sketch. Steve: "Ok". Direction is unchanged.
  - Is a hook on every slot write acceptable in principle, provided it
    measures as nearly free for objects that declare nothing? Claude
    thought so, and would build it first and measure before anything
    is built on it. Steve: "Agreed".
- **Security and capabilities** (Steve, 2026-11-29; "I haven't given it
  a lot of thought"). He ranks it well above type checking for
  correctness (Direction, goal 11). Might build on annotations held at a low level,
  where a program cannot rewrite them the way it can an ordinary slot.
  The tension to resolve (Claude's note): layer 1 makes everything open
  at runtime, and capability security depends on code being unable to
  reach what it was not given. Today any Io code can reach `Lobby`, read
  and replace any slot, and evaluate strings. The existing `Sandbox` is
  a separate VM, which is isolation, not capabilities.

  A possible first step (Steve, 2026-11-29): capabilities at a coarse
  level. A unit that owns the objects in its space, and might be its
  own Io instance. It needs a name of its own, because "actor" stays
  with the lightweight coroutine actors Io has today, which are also to
  be supported. "Space" is used below as a working name; no name is
  chosen. Claude's notes, not agreed:
  - This settles the tension above. Inside a space everything stays
    open; the limit applies only at its edge, where other spaces hold
    references they were given and can do nothing but send messages.
  - Much of the machinery exists: `Sandbox` is already a second Io
    instance, a page can load several VMs, and the JS bridge and the
    embed component already keep handle tables for objects referred to
    from outside. Futures already stand in for results that arrive
    later.
  - Cost today (measured 2026-11-29, `io_static` under wasmtime on
    Apple Silicon): a new instance takes about 13 ms and 2.4 MB, where
    sending `@` to an object in the same heap takes about 18
    microseconds.
  - Steve expects a typical app to have a handful of spaces, or dozens
    for a complex one (2026-11-29). At that scale an instance per space
    is affordable as it stands: thirty of them is about 70 MB and under
    half a second of start-up. Actors and coroutines inside a space
    stay as cheap and as numerous as now.
  - Open: whether a send looks the same when the receiver is in
    another space, given that arguments are shared within a space and
    must be copied or passed as references across one. And whether
    spaces share one WebAssembly memory, as `Sandbox` does, or are
    separate WebAssembly instances created by the host.
  How it might look in a program (Steve, 2026-11-29): a prototype marks
  itself as running in its own instance by default. Creating one
  locally makes a separate instance and leaves a transparent proxy in
  the space that created it. The typical users are subsystems that are
  usually singletons: one for the user interface, one for the model,
  perhaps one for persistence, and others for code that is not known to
  be safe. Claude's notes, not agreed:
  - It serves the aim: putting a subsystem in its own space is one mark
    on a prototype, and its callers do not change.
  - It shows what capabilities buy. Each space is handed only the host
    access its job needs: the interface gets the page, persistence gets
    storage, and the model and untrusted code get nothing.
  - A message through the proxy looks like an ordinary call but waits
    on another instance. The stackless evaluator already lets any call
    wait, so this needs no new mechanism. Other coroutines in the
    calling space run meanwhile, as with any wait.
  - The interface and the model talk constantly, so that edge is the
    costly one and wants batched messages. Persistence and untrusted
    code have narrow edges and would be easier to do first.
  - Singletons that live as long as the app avoid the hard problem of
    collecting garbage across spaces. Short-lived marked objects would
    not.
  - Open: where the marked prototype's code lives. Simplest is that it
    is loaded only in its own space and every other space sees only the
    proxy.
  Another way to build it (Steve, 2026-11-29): keep one instance, mark
  every object with an integer saying which owner it belongs to, and
  check at runtime on each message send. Details to work out include
  arguments, and simple objects that are meant to be passed and not
  owned. Claude's notes, not agreed:
  - For the interface, model and persistence cases this fits better
    than separate instances. A reference across an edge is a plain
    pointer, nothing is copied, one collector frees cycles that cross
    edges, and an owner costs an integer, not megabytes.
  - It is weaker against code that is not trusted. All owners share one
    heap and one VM, so a fault in the VM crosses every edge, and
    owners cannot run in parallel. A separate instance still suits
    that case.
  - Memory limits per owner: to be decided, a later feature (Steve,
    2026-11-29). A limit can be kept by counting: add to the owner's
    count on each allocation and subtract on each free. A Sandbox
    needs the same counting today (issue #353), so this does not
    favour separate instances. Until it is designed, assume callers
    behave reasonably, and that code that is not trusted is used as a
    library: it is called and does not usually call out. Who is
    charged when owners call each other is left open. One thing
    already known (Steve): much of the messaging in strvct is by
    notifications, and a notifier should not pay for what all its
    observers allocate, which counts against charging the caller.
    Claude's notes, not agreed: charging an object to the owner it
    belongs to fits that; a first version could count and report
    without enforcing; allocation today is plain `malloc` with no
    owner passed in and no size at `free`.
  - The check on sends is not enough alone. Primitives reach into
    their arguments directly, so the check also has to sit where
    arguments are fetched (the typed helpers in `IoMessage.c`), and
    reflection (`getSlot`, `Collector`, `call sender`) needs the same
    care. The shared prototypes (`Object`, `List`) would have to be
    read-only to everyone, or one owner could change them for all.
  - If the two ways share one set of rules (who owns what, what a
    reference to another owner's object may do, what is shared), a
    program need not know which one is underneath.
  - With owners this cheap, an owner and a lightweight actor may be
    the same thing.
  The pattern to support, from strvct (Steve, 2026-11-29): the model is
  the core and posts notifications, which the interface and storage
  observe. The interface also holds references to model objects and
  sends them mutating messages when needed. Storage saves the dirty
  objects in one transaction at the end of an event loop, and loads
  objects on request through the transparent persistence hooks.
  Claude's notes, not agreed:
  - This fits owner marks and not separate instances. The interface
    holds references to many model objects, not to one object standing
    for the model, and loading on request has to finish inside the
    send that asked for it.
  - A rule that fits it: holding a reference lets you send messages;
    only the owner's code may go around an object's methods
    (`setSlot`, `updateSlot`, `removeSlot`, changing protos from
    outside). Saving depends on this, since a change that skips the
    setter skips the notification and is never saved.
  - Storage needs nothing beyond messages. In strvct an object writes
    its own record (`recordForStore`) and loads itself from one
    (`loadFromRecord`), so the store handles only records, which are
    plain data that is passed and not owned.
  - A new object would belong to the owner of the code that makes it,
    and code runs as the owner of the object receiving the message.
    Then an observer's work is the observer's, and an object the store
    asks a model prototype to make is the model's.
  - Io has no "end of an event loop" in the language today. The JS
    host has one (when Io returns to JS); the CLI would need an
    equivalent.
  How the check would work (Steve, 2026-11-29): when an object gets a
  message and the sender's owner is not the receiver's owner, the
  message is routed to a special message on the receiver's owner. The
  owner chooses what to do with it and implements its own policies.
  Claude's notes, not agreed:
  - This is better than a fixed rule in the VM. The VM supplies one
    mechanism and the policies are Io programs, much as `forward`
    works for one object. The rule above (send freely, only the owner
    goes around methods) becomes one policy among several.
  - Policies it would cover: refusing sends to an owner that has
    ended; logging or counting; making the shared prototypes
    read-only, as the policy of the owner that holds `Object` and
    `List`; queueing the message to run later, which is an actor; and
    passing the message to a separate instance, which would put both
    ways of building this behind one hook.
  - Cost (Steve, 2026-11-29): an owner that does not implement the
    special message refuses with an exception, quickly. An owner
    could also set low-level policy options on itself, such as an
    allow list and a deny list of senders. Io code would then run
    only for a sender on neither list, and one run could decide which
    list that sender goes on. Claude's notes, not agreed: a send
    inside one owner pays one compare, and a send across owners pays
    a compare and a table lookup once the sender is listed. Refusing
    by default is the safe default, and a program with one owner is
    unchanged. A list keyed by sender is all or nothing for that
    sender, so the interface could not be allowed to send to the
    model yet barred from `setSlot`; the lists may need a third
    verdict or a set of message names that always ask. An owner's
    number must not be reused while it is on another owner's list.
    The lists decide by who is sending, and holding a reference is
    still needed to send at all, so this is a mix of access lists and
    capabilities; a trusted owner can be talked into sending on
    another's behalf.
  - Still to settle: primitives that reach into an argument send no
    message, so the hook does not see them; and Io passes arguments
    unevaluated, so a receiver holds the sender's locals
    (`call sender`), which belong to the sender's owner.
  Protocols on the lists (Steve, 2026-11-29): an entry on the
  receiver's allow list could declare which protocol that sender is
  allowed, and that test is quick. Claude's notes, not agreed:
  - This answers the all-or-nothing problem better than a set of
    message names that always ask. The interface is allowed the
    model's protocol; `setSlot` and the like are not in it, so going
    around methods is refused without a rule of its own.
  - It gives protocols a second use beside type checking (see
    "Protocol-based type checking" below): one concept, used for what
    a slot accepts and for what a sender may send.
  - The test is a lookup of the message name, an interned symbol, in
    the protocol's table, about the cost of one slot lookup.
  - To settle: an entry is on the owner, but the owner holds many
    kinds of object. Matching on the message name alone is quick and
    coarse (`setTitle` is allowed on every object). Matching also on
    whether the receiver adopts the protocol is exact and costs more.
  - A protocol could also say which of its messages are read-only,
    which would put the kind of send in the protocol.
  Declaring at more than one level (Steve, 2026-11-29): this could be
  declared and filtered at different levels. A protocol might declare
  a capability category, and the owner might declare which protocols
  or which categories are available, and to whom. Claude's notes, not
  agreed:
  - The split puts each decision with whoever knows it. A protocol's
    author knows what its messages do; whoever assembles the owners
    knows who is trusted.
  - A category need not be a new concept. If a protocol is an object,
    a category can be a protocol that other protocols have as a
    proto, and granting it covers every protocol beneath it.
  - Read-only could be one such category, and the only one the VM
    knows about, because it is also enforced beneath the send.
  - Granting by category reaches protocols added later without anyone
    deciding again. Granting by protocol does not. That is the
    convenience and the risk.
  - The levels are for declaring. The check on each send should stay
    one lookup, in a table per sender built from the declarations and
    rebuilt when they change.
  Kinds of send (Steve, 2026-11-29): a send could be read-only or
  mutation-allowed. A read-only send sets a trigger, so that the first
  attempt in the same coroutine to change a mutation-protected slot
  raises an exception. Which slots are protected is a choice: telemetry
  and caching might not count as mutation in some cases. This gets
  hairy with more complex interactions, such as calls that start async
  calls, and notifications. Claude's notes, not agreed:
  - The EVM's `STATICCALL` is a precedent: every call beneath it is
    read-only too, and any change of state fails the call.
  - "Read-only" could be a third verdict on an owner's lists (refuse,
    read-only, allow, ask), which needs no new syntax and answers the
    all-or-nothing problem above for senders that only read.
  - Whether a slot is protected is a slot annotation. Loading an
    object on request during a read is the plain case of a change
    that should not count.
  - Async: the simplest rule to state is that read-only spreads.
    Anything a read-only send starts, in this coroutine or a new one,
    is read-only. The flag lives on the coroutine and is copied to
    what it starts.
  - Notifications may mostly settle themselves: they are posted
    because something changed, and a read-only send changes nothing
    that is protected.
  - Mutation in Io is not only slot writes. `List append`, `Map atPut`
    and the mutable Sequence methods change an object's data and
    write no slot, so a trigger on slots would miss them. Sequence
    already has a check of this kind for symbols
    (`IO_ASSERT_NOT_SYMBOL`, 58 uses in `IoSeq_mutable.c`); List and
    Map have none.
    Steve's answer (2026-11-29): all of that has to be tracked anyway
    to implement strvct-style transparent persistence, which must know
    when a list or map changes in order to save it. So it is one piece
    of work with two uses. Claude's notes, not agreed: one call at the
    top of each mutating primitive could serve both, refusing when the
    send is read-only and otherwise marking the object dirty. strvct
    does this by wrapping the mutating methods of arrays, maps and
    sets (`SvHookedArray` and the like); Io can put it in the
    primitives. A test like `make check-sweep` could run every
    primitive under a read-only send and fail if the receiver changed,
    which would catch a primitive that leaves the call out. This
    tracking is useful before any of the security work exists, so it
    could be built first.
  - A read often builds its result, which means setting slots on new
    objects. Objects made during the send have to be exempt somehow.
    Locals are written on every call and must be exempt too.

  - A space would also be the natural unit for a memory limit (issue
    #353), for saving (transparent persistence) and, later, for running
    in parallel.
- **Protocol-based type checking** (Steve, 2026-11-29). Optional
  checking with no classes or type hierarchy behind it: a slot declares
  the protocols it expects, and the check is whether the object says it
  accepts them. The declarations are not thrown away once checked. They
  stay on the objects at runtime, where introspection can read them,
  because that is what makes them useful for building further features
  (Direction, layer 1: dynamic and open at runtime). Nothing is designed
  yet: what a protocol is, how an object states that it accepts one, and
  when the check runs are all open.

  A possible first step (Steve, 2026-11-29): checks inside setters, in
  the style of [strvct.net](https://strvct.net). There a slot is
  described by an object that carries its declared type, the setter
  generated for the slot checks each new value against it, and the same
  declaration is read at runtime for other purposes (choosing an input
  control, generating a JSON schema). Its protocols are named sets of
  methods that a class states it adopts. In Io the natural place is the
  setter that `::=` (`newSlot`) generates: the slot gets a declared
  protocol, the generated setter checks it, and the declaration stays
  readable. As a suggestion, plain `:=` and `=` would stay unchecked, so
  no existing program changes meaning.
- **Mutation transactions with rollback** (Direction, goal 12; Steve,
  2026-11-29, "another major feature goal"). A group of changes either
  all happens or is undone. Nothing is designed for Io. Claude's notes,
  not agreed:
  - strvct already has this (`SvTransaction`): the first time an object
    or collection changes inside a transaction, its state from before is
    captured. Commit drops the captures. Rollback writes them back,
    retires the objects made inside, cancels the work that was queued
    and restores the store's dirty set. Its first milestone is
    synchronous.
  - It is a third use of the mutation tracking described under security
    above. The one call at the top of each mutating primitive would
    refuse if the send is read-only, capture the object if a
    transaction is open and has not touched it yet, and mark it dirty.
    Slot writes need the same call.
  - The objects a transaction touched are the dirty set that
    persistence saves, so committing a transaction and saving at the
    end of an event loop could be one structure.
  - Io's scheduling is cooperative, so a transaction that does not wait
    is never seen half done by another coroutine. What a transaction
    that waits should mean is the hard question, and the first version
    could refuse to wait.
  - Changes outside the VM cannot be undone: printed output, and calls
    through the JS bridge such as changes to the page or network
    requests. Inside a transaction they would have to be refused, or
    held until commit, or documented as not undone.
  - The captures hold references to old values, so the collector must
    treat them as roots while the transaction is open.

Housekeeping:

- **`native` is unmaintained** (decided 2026-11-22; README notices on both
  branches). Fixes are not ported to it as a rule. The exception: on
  2026-11-28 and 29, at Steve's request, it got crash fixes for bad
  arguments and the primitives audit that was then ported to master (tip
  `597aba85`; no CI runs there, tested on Apple Silicon only). The old
  C-stack coroutine library's Apple Silicon fixes are on a separate
  branch, `native-coroutines-arm64`.

### Recently done

- **Wider random programs: stops, coroutines, slots, and the collector's
  pace** (2026-12-25, the next part of the plan Steve approved on
  2026-12-24: "Yes, sounds good. Let's follow your plan."). The generator
  now also covers coroutines, resumable exceptions, inheritance, and
  programs that change themselves while running. It is still not in the
  repo. Fixed, each with tests that fail without the fix:
  - **A slot or a Map key could be stored twice.** When a key's first
    position in the hash table was empty, its second was not checked, so
    an old value could come back after a removal. Since 2009. Tests:
    `SlotTableTest.io`.
  - **`return`, `break` and `continue` in an argument.** `try(return 5)`
    as a method's last call also ended the calling method, or the program;
    `list(1, return 5, foo)` lost the return; `1 + (return "a")` raised.
    Once an argument has stopped, the call it was for is not made. The
    exceptions are `stopStatus` and assignments, which library code uses
    to look at a stop. `Map with` passes one on; other library methods
    that evaluate their own arguments with `call evalArgs` do not yet.
  - **Crashes.** `continue` ending a coroutine left a NULL result that
    the collector then followed; `try()` with no code stopped the VM.
  - **Coroutines.** A `try` whose body waited could finish before the
    body, and a name used in a `map` body after a switch could be looked
    up in the wrong place.
  - **`super` and `resend`** failed for slots that don't hold methods.
    They take about 10% longer for it. `Block setCode` was documented
    and missing.
  - **The collector could fall behind and never end a cycle.** A marking
    step made one walk along its list and dropped the marks it had not
    used, so a chain of objects was followed one link a step. The heap
    then grew until the collection forced after 500,000 allocations.
    Steps now use all their marks; speed and pauses are unchanged.
    `Collector allObjects` could also list an object twice while marking.

  Found and left alone (Claude's recommendations, not yet discussed): a
  coroutine switch inside code a C primitive is running can give a wrong
  value, and should raise; a `withHandler` handler is also reached by
  coroutines that only started during its body; and a handler stays on
  while it runs, so a signal inside it comes back to it.

- **Random programs with known results found three evaluator bugs**
  (released `2026.12.24`; 2026-12-24, part of the plan Steve approved that
  day). A generator writes Io programs and works out what each should
  print from a small model of Io, so wrong answers show as well as
  crashes. It is not in the repo yet. Fixed:
  - **Doubled parentheses.** `3 * ((1 + 2))` and `if(((1 == 2)), 5, 6)`
    raised an error: the operator inside was called with no argument. The
    fault dates from the first commit (2007). Tests:
    `OperatorTableTest.io`.
  - **`perform` ran its arguments twice**, so their side effects
    happened twice, and it ran ones the method never asked for. This came
    with the stackless evaluator. Tests: `RunsOnceTest.io`.
  - **`perform` of a missing slot lost its arguments**, so `forward` saw
    none.

  Also changed: `aBlock call(a, b)` evaluates only the arguments the
  block names, as a method does and as the recursive VM did. The
  stackless evaluator had evaluated all of them, and one again when the
  block asked for it with `call evalArgAt`. (Steve agreed, 2026-12-24.)

- **More arguments than a method names no longer overwrite memory**
  (released `2026.12.24`; found 2026-12-24 while reading the activation code,
  fixed at Steve's "Yes, please"). Arguments are evaluated into a buffer
  sized by the method's named arguments, and the eval loop filled and
  cleared it by the number passed. With `m := method(a, a)`,
  `m(1,2,3,4,5,6)` answered nil, twelve arguments ended the program with
  no message, and a method naming five called with 24 trapped. It dates
  from the stackless evaluator's pooled frames (2026-02-28), so
  `2026.12.15` has it. Tests: `ExtraArgsTest.io` (7), five of which fail
  without the fix.

- **A cleanup of the C code** (released `2026.12.24`; 2026-12-23). Asked
  what Claude thought of the C code's quality, then: "Yes, let's go with
  your cleanup recommendations. Also, I'm not sure if all the if-defs
  are still needed for multi-platform support." (Steve). Each step
  leaves behaviour unchanged and passed every check, with the micro
  benchmark run before and after.
  - **Every store of an object reference says how the collector learns
    of it.** `IOREF(holder, value)` names its holder, `IOSET(holder,
    field, value)` stores through it, and stores that need no barrier
    say why in a `// no barrier:` comment. `tools/check_stores.py`
    finds the rest; `make check-collector` (part of `make check`) runs
    it and the Io suite in collector check mode.
  - **Switched-off builds removed or checked.** Gone: reference
    counting, object recycling, block locals recycling, the retain
    stack's pop callback, `IoState_iterative_fast.c`, the collector's
    old driver and timer. `make check-variants` compiles the two that
    remain switchable: non-incremental marking and callcc.
  - **No warnings, and the bug-shaped kinds are errors.** Three were
    bugs: two unused functions returned an Io object as a `UArray`;
    `Date gmtOffset` wrote `-03-30` for `-0330`; BigInt ignored every
    libtommath error (`BigInt from(1/0)` was a silent 0, now an
    exception).
  - **Inlining and LTO.** The pre-C99 inline scaffolding is gone. LTO
    is on (`make LTO=` turns it off): bench/micro.io 1.81 -> 1.71 s, a
    one-file rebuild 0.3 -> 4 s. It found a function called through a
    pointer of another type, which traps in WebAssembly; `make check`
    now fails on any such call.
  - **Other platforms' code removed**: a portable `stdint.h`, a
    portable `snprintf` that compiled to nothing, x86/ARM/emulated SIMD,
    and the Windows, DOS, SunOS, Watcom, MSVC and ShiftJIS branches.
  - **Memory.** Asked what Claude thought of the object style and
    allocation conventions, then "Can you make a plan to fix the weak
    spots?" and "Ok, please implement that plan" (Steve). The allocators
    never return NULL: running out stops the VM with a message (a NULL
    used in WebAssembly corrupts memory instead of crashing). The JS
    module disposes a VM that traps, and says why. `make check-leaks`
    runs the suite on a VM that tracks every allocation; it found a
    token leak on each parse error and a Number-data leak on each VM
    freed (each `Sandbox`). `IoTag.h` says what a type's clone, mark and
    free functions may do.
  - **Block activation, the eval loop's file, and the pools**
    (2026-12-24, "Please continue with the cleanup work", Steve). They
    had waited for the work on what a call recycles, which changed the
    same code.
    - Every block activation (a call from the eval loop, a tail call, a
      block activated from C, callcc) makes its locals and Call in
      `IoState_activationLocals_` and binds arguments in
      `IoState_bindBlockArgs_`; there were four copies.
    - The frame states of if, while, loop, for, foreach and sorting are
      in `IoState_controlFlow.c`, one function per primitive.
      `IoState_iterative.c` goes from 3,136 to 2,290 lines. Called,
      those functions made while 10% slower, so link-time optimisation
      inlines them (`always_inline`); loops are within about 1% of
      before.
    - Frames, block locals and Calls share one kind of pool,
      `IoObjectPool`.
    - The `isReferenced` flag, which nothing read, is gone.
    - The eval loop itself is still one function of about 1,250 lines.
      Splitting the message states (send, look up, activate, return)
      would cost more: they are the hot path, and share its locals.
  - **Object recycling stays removed**, and so do `System
    maxRecycledObjects`, `setMaxRecycledObjects` and
    `recycledObjectCount`, which did nothing once it went ("Ok, let's
    remove them", Steve, 2026-12-24). It handed out a freed object again
    with part of its old self: WeakLinks to the dead object were not
    told and would point at the new one, and the type's free function
    was skipped. Memory is reused safely by type (markers, Number data,
    frames, block locals, Calls). If profiling shows allocation costing
    real time, Claude's suggestion is free lists of data blocks and slot
    tables by size, initialised in full like fresh memory.
  - **callcc: on for testing, off when deployed.** "You can turn it on
    for testing but I don't want it turned on when deployed" (Steve,
    2026-12-24). `make check-callcc` (part of `make check`) builds a VM
    with `IO_CALLCC` and runs the C tests (callcc's had never run), the
    Io suite and new callcc tests (`libs/iovm/tests/callcc`), in
    collector check mode. That found that invoking a continuation
    abandoned the old frames without ending them: escaping from inside
    a `lexicalDo` left its borrowed proto on the object for good, and
    the dropped frames kept pointers the collector check reported.
    `invoke` now ends the frames its eval loop owns as popping does
    (`IoState_clearFrame_`). Still unsafe, and why it stays out of
    deployed builds: invoking a continuation from inside C code that
    called Io (a nested eval loop) leaves that C code's frames behind.

- **The collector is incremental again** (released `2026.12.24`;
  2026-12-23). Steve, on why this matters: "I wanted Io to be usable
  for user interfaces, and that's a situation where any pause would be
  frustrating." Direction.md has it as goal 13. Io's collector was
  built incremental; Steve turned that off in April 2009 "until we can
  track down a bug in it" (f19d4284), and it stayed off, while the
  plans went on calling it incremental. Steve, 2026-12-23: re-enable
  it, and turn it off only to hunt a bug.
  - **What it needed beyond the define.** The stackless evaluator
    changes frames, the running coroutine, and pooled locals and Call
    objects without the write barrier. At the start and the end of a
    cycle the running coroutine and its frames are grayed again
    (`IoState_collectorRescan_`); a coroutine that stops running while
    a cycle is marking is grayed with its frames; a block's locals and
    Call are grayed after they are filled; `become` grays the object.
    Stores that skipped the barrier were found and fixed: the slot
    lookup cache in messages (its comment said no barrier was needed
    because the collector was not incremental), and a JS Promise's
    result stored into its Future (found by the Node tests crashing).
    An audit of the C source by a subagent found more, all fixed: the
    for-loop counter (the slot store that every slot write goes through
    now has the barrier), the JS handle table, continuation copies and
    `fromMap`, activation outside the eval loop (`IoBlock_activate`,
    `callcc`, `IoCall_with`), message shuffling, `setArgumentNames`,
    and `IOREF` calls whose holder was not the `self` the macro uses.
  - **Check mode.** `Collector setChecking(true)`, or
    `IO_COLLECTOR_CHECK=1` from startup: before each cycle frees
    anything, every marked object is traversed again, and anything
    still referred to that was about to be freed is kept, reported and
    counted (`Collector missedCount`). With the barrier switched off on
    purpose it found 60,220 such objects in the suite, which then
    passed; with it on, the suite, startup, six workloads and the Node
    tests find none. A test can only find a missed store that it
    happens to reach, so this is evidence, not proof.
  - **Ending a cycle.** Objects made during a cycle start unmarked;
    the ones kept are reached through the frames, so ending a cycle
    grays the frames and marks within a budget, and goes on marking in
    later steps if more is left. A cycle starts after half as many
    allocations as were alive, so the heap still peaks near twice the
    live set. The no-op will-free callback, which walked every freed
    object, is registered only in the reference-counting build.
  - **Longest pause, wasmtime, all at once and incremental:** a map
    growing to 200,000 entries 72 and 6 ms; 300,000 objects kept while
    2 million more are made 33 and 21 ms; the rest 4.5 ms or less
    either way. Run times are the same or a little lower. Memory is
    higher where a lot is alive: 261 MB against 180 for the 300,000
    objects.
  - Tests: `CollectorTest.io` (now 8): objects stored into old ones
    while marking survive; lists, maps and futures the same; check mode
    finds nothing missed; pauses can be timed. Checks: the Io suite, the
    suite in check mode, the C suite, the bad-argument sweep, 69 Node
    tests (and the Node tests in check mode) and 86 in headless
    Chromium.
  - **What is left** (Claude's notes, not agreed): the 21 ms is freeing
    1.1 million dead objects at the end of a cycle, all at once.
    Freeing them a step at a time needs care, since the symbol table
    and weak links can find an object between its condemnation and its
    freeing. The memory gap wants a look. And every store of an object
    reference should go through one setter that includes the barrier;
    at present many write `DATA(self)->field` directly, which is why
    missed stores have to be found by audit.

- **The collector paces itself by what is alive** (released `2026.12.24`;
  2026-12-23). Measuring why a long tail recursion was slow showed the
  time going to the collector, not the language, and Steve asked for a
  look at how it could do better ("Okay, would you like to investigate
  ways to improve the collector performance?", then "Sounds good." to
  the change). Measured over eight workloads under wasmtime with a
  build that timed every collection: with little alive the collector
  took 1 to 9% of the run; with a lot alive it took most of it (a map
  growing to 200,000 entries 94%, 300,000 objects kept while 2 million
  more were made 79%, a tail recursion of 100,000 turns 79%).
  - **Two causes, both in when and how often it ran.** It started a
    collection every 10,000 allocations whatever the size of the heap,
    and each marks everything alive. And each automatic collection ran
    the full mark and free twice: the second is there for incremental
    marking, which this build does not use. Counted over every workload
    and the test suite, the second pass freed nothing.
  - **Now:** a collection starts when the allocations since the last one
    exceed both `allocsPerSweep` (10,000) and the number of objects
    alive after the last one, and it runs once. `Collector collect`,
    which a program calls, still runs twice. Nothing a program can see
    changes: objects are freed later, never earlier.
  - **Under Node (the browser build), before and after:** the map
    7.4 s and 0.43 s; the 300,000 objects 14.4 s and 2.1 s; the tail
    recursion 0.38 s and 0.08 s; 3 million small lists 2.2 s and 1.8 s;
    300,000 string concatenations 0.70 s and 0.61 s; `fib(25)` 0.09 s
    both. Peak memory is unchanged except where a lot is alive: the
    300,000 objects 93 MB before and 151 MB after (the heap can reach
    about twice the live set between collections). Pacing at twice the
    live set was a little faster again and reached 201 MB under
    wasmtime, so it was not chosen.
  - Tests: `CollectorTest.io` (4): the heap stays within twice what is
    alive plus twice `allocsPerSweep`, with much or little alive; what
    is kept is not freed; `allocsPerSweep` is the least interval. Checks:
    the Io suite, the C suite, the bad-argument sweep, 69 Node tests and
    86 in headless Chromium.
  - **What is left** (Claude's notes, not agreed): with little alive the
    collector still takes about 20% of a run that makes and drops many
    small objects, about 0.8 ms a collection for 14,000 objects marked.
    Most of that looks like freeing. Every object is two blocks of
    memory, the collector's header (which C code points to) and the
    object's data, so making and freeing one is two allocations, and
    every slot lookup or tag check follows one more pointer. The split
    exists for `become`, which futures use to turn into their result.
    Steve suggested, 2026-12-23, that a future could instead find and
    change the references to it when it resolves, since there is no
    longer C code outside the VM holding them. Smalltalk's Spur VM does
    something close: the old object becomes a forwarder, a message sent
    to it follows the forward and fixes the reference, and the
    collector fixes the rest as it marks. The hard part here is that
    primitives read an object's tag and data directly, so each place C
    takes an object would have to follow forwards. Next step: measure
    what the extra pointer and the second allocation cost before
    proposing it.

- **Calls recycle what they should** (released `2026.12.24`; 2026-12-16). It began as two small speed fixes.
  Discussion #587 proposes one contiguous block per coroutine for
  activation records, and asks first how often a method's locals
  escape. Measuring that (1% over the correctness suite) and Steve's
  recollection that the C implementation recycled objects led to
  measuring how well the recycling here works. It worked for the
  innermost 8 calls and not for tail calls. Steve, 2026-12-16, to
  fixing those two: "Sounds good." The first turned out to sit on a
  fault, and another was found on the way.
  - **The pools hold 256, not 8.** A method's locals object and its
    `Call` are taken from a pool and returned to it. With 8 in each
    pool, code nested deeper than that allocated on the way down and
    discarded on the way up. Under wasmtime, per call: 20 deep 1.23 µs
    before and 0.91 now; 100 deep 1.42 and 0.93; 4 deep 0.83 and 0.84;
    2,000 deep 2.0 both (deeper than the pool).
  - **A stored `call` was wiped (fault).** The `Call` was returned to
    its pool whatever held it. `self saved := call` read nil for
    everything once the method had returned, and later showed another
    method's call. Locals had a flag for "something kept a reference";
    a `Call` now has the same, and is also kept when the locals are,
    since their `call` slot refers to it. A kept `Call` is there to
    evaluate its arguments later, in the sender's locals, so those are
    kept too, and the sender's own `Call`, and so on up as each
    returns. This is the language behaving as it always did before the
    pools: nothing here is a new rule.
  - **A frame that made tail calls gives back all of them when it
    returns.** A tail call reuses the frame, but the method that made
    it stays, as the `call sender` of the method it called. No frame of
    its own will ever return for it, so it was left for the collector.
    Each `Call` now records whether its sender made a tail call, and
    when the frame returns those senders go back to the pools with the
    method that returned. A call ending in a tail call cost 0.80 µs,
    more than one that did not (0.58), and now costs 0.47. The tail
    call also cuts the frame's retain stack back, as a return would;
    no program can see that stack.
  - **Tail recursion still grows, by decision.** Releasing callers at
    the tail call itself was built, and a million turns went from 41 s
    and 600 MB to 1.2 s and a level 80 MB. But it could only be done
    by guessing, from the names in a method's code, that the method
    would not look at its callers, and a program could tell. Steve,
    2026-12-16: "we shouldn't take any shortcuts here, but instead
    should make a note to review it as time goes by." It was taken
    out. The note, his words in full, and what to look at again are
    under "Parked": "A long tail recursion keeps every caller alive".
  - **A sort could crash the collector (fault, in the unreleased
    sort).** The list a sort merges into started with empty entries.
    The collector marks every item of a list without checking it, and
    took an empty entry for an object at address 0; whether that did
    harm turned on which of its two alternating passes it was in. The
    larger pools changed the timing enough to hit it in
    `StackOverflowTest`. The list is filled with nil first.
  - Other costs, before and after: `fib(24)` 144 and 143 ms; a
    `futureSend` and use 64 µs both; `asyncSend` 35 and 32 µs; a pair
    of yields 13 and 12 µs; a sort of 20,000 161 and 163 ms; a pair of
    calls with no tail call 0.58 and 0.59 µs.
  - Tests: `CallKeptTest.io` (11); 13 added to `TailCallTest.io`
    (every caller in a chain of tail calls can be found, and what a
    tail-called method can see: its sender, lazily evaluated arguments,
    `resend`, `super`, delegation, stop status); one added to
    `ListSortByTest.io`.
  - **On #587 itself** (Claude's reading, not agreed): the recycling
    already gives ordinary calls most of what that proposal would. What
    it would add is a parked coroutine's state sitting together.
    Measured here, a resume into memory that has left the cache costs
    about 0.5 µs more than a warm one (2.64 against 2.14 µs for the
    round trip, 100,000 parked coroutines resumed in a shuffled order),
    and about 0.13 µs more when neighbours in memory are resumed in
    turn. A `yield` costs about 6.5 µs, nearly all scheduler code in
    Io, so that comes first. Steve also recalled sizing a new object's
    slot table from its prototype's: clones do grow at exactly the same
    points, but a growth costs 0.07 µs against 0.4 µs for the evaluator
    to run one slot assignment, so it is not worth adding now.

- **A profiler that works** (released `2026.12.24`; 2026-12-15). The first
  of the four things listed under "Waits and actor sends cost less"
  below. Steve, 2026-12-15, to building it first: "2 sounds great.
  Let's do it." The `Profiler` object was there and recorded nothing:
  it timed a C function that the stackless evaluator no longer calls.
  - **What it does.** `Profiler profile(code)` runs code and prints,
    for each method that ran, the time in its own code, the time
    including the methods it called, the calls, and the evaluator
    steps; then the primitives by number of calls. `start`, `stop`,
    `show` and `entries` do the same in pieces.
  - **How.** While it is on, the eval loop charges the time and steps
    since the last charge to the method that is running, each time a
    method is called, returns or tail-calls another, and each time
    the coroutine changes. A frame adds up what it and its callees
    were charged, which gives totals. Nothing is sampled.
  - **What is kept out of a method's time**, and reported on its own:
    garbage collection (the collector times its own collections while
    the profiler is on), time asleep waiting for a timer, time the
    host spent outside Io, and the cost of reading the clock, which
    is measured at `start`. Before collection was taken out, a
    two-step method showed 0.3 µs a call in one run and 1.0 in
    another, by how many collections happened to start inside it.
  - **Limits, all stated in its documentation.** Primitives are
    counted, not timed; their time is in the method that called them.
    A total stops at a tail call, and does not include code started
    in another coroutine, which the body of a `try` is. Under a JS
    host reading the clock costs about what a small method takes, so
    small methods' times are rough there; calls and steps are exact.
  - **Cost when it is off:** one counter incremented at each step of
    the eval loop and a flag tested at each method call and return.
    Measured: no difference (`futureSend` and use 64 µs, a pair of
    yields 13 µs, `try` 9 µs, before and after).
  - **The Reference pages were regenerated** (`tools/gendocs.sh`).
    They had not been since before `2026.12.15`, so this also brings
    in that release's additions: a page for `Future`, and the new
    slots of `Coroutine`, `Block`, `List`, `Scheduler` and `Object`.
  - Tests: `ProfilerTest.io` (17).
  - Not done: timing primitives one by one (an option, since it
    costs two clock readings a call); a line-by-line view, which is
    what found most of the savings below.

- **Waits and actor sends cost less** (released `2026.12.24`; 2026-12-15).
  The `2026.12.15` work made them dearer, and the release notes said
  nothing had been done to win it back. Steve, 2026-12-15, agreed to
  Claude looking at it next. A first pass, with no change to what any
  code does.
  - **Where the time goes.** One `futureSend` and use of its result
    was about 1,000 steps of the eval loop, spread over the scheduler,
    the actor loop, the deadlock walk, the proxy and `try`, with no
    one place standing out. A bare switch between two coroutines costs
    about 1 µs; a `yield` cost 8, nearly all of it the run queue's
    bookkeeping, which is Io code. (The built-in Profiler records
    nothing under the stackless evaluator; the steps were counted with
    a tracing patch that is not in the tree.)
  - **What was done.** `List removeFirst`, `isEmpty` and `isNotEmpty`
    are primitives (each was a one-line Io method, and a method call
    costs several times what the list operation does); this helps any
    code that uses them. The deadlock walk answers at once for a
    coroutine that is not an actor's and is not inside a `try`. A
    Future's list of waiters is made by the first waiter. `pause` and
    `wakeExpiredTimers` take fewer steps when there are no timers.
  - **Measured**, under wasmtime, before and after: `futureSend` and
    use 74 to 64 µs; a pair of yields 16 to 13 µs; `wait(0)` 4 to 3
    µs; `asyncSend` 37 to 35 µs; `try` unchanged at about 10 µs. From
    JS in Node: `io.asyncCall` 17,800 to 18,800 calls a second.
  - **What would take more than trimming** (Claude's notes, not
    agreed, none started):
    - The actor loop runs every message in a `try`, which makes a
      coroutine each time: about a sixth of an actor send. An actor
      already survives its coroutine being ended, so a message could
      run on the actor's own coroutine and a new one be made only
      when a message fails. It changes where the exception handler
      runs and is not a small change.
    - `yield` and `pause` written as primitives would bring a pair of
      yields from 13 µs to perhaps 4. Hosts wrap them today, and the
      Io versions are easy to read and to change.
    - `try` costs 10 µs, most of it making and running a coroutine
      (5.7 µs in C). Reusing finished coroutines would cut that.
    - A profiler that works under the stackless evaluator (built the
      same day: the entry above).

- **The comparison block of a sort can wait** (released `2026.12.24`;
  2026-12-15). The last of the three requests from the bridge's first
  user (their 3.1), and the last common place where Io code could not
  wait, which Direction says any method can ("Concurrency without
  ceremony"). Steve, 2026-12-15, with the release done: "could you
  choose the next step to work on?" This is Claude's choice, and the
  design was not discussed first.
  - `sortInPlaceBy` (and `sortBy`, which is written with it) was a C
    `qsort` that called the block from C for each comparison. It is
    now a bottom-up merge sort that the eval loop runs (two frame
    states, `SORT_STEP` and `SORT_AFTER_COMPARE`), with each call of
    the block an ordinary frame. So the block can wait on anything:
    `wait`, `yield`, an actor's result, a JS Promise.
  - **It is faster.** 20,000 numbers with `block(a, b, a < b)`, under
    wasmtime: 606 ms before, 161 ms now. Each comparison used to start
    an eval loop of its own. A merge sort written in Io took 1,470 ms
    (the roadmap had said about 3 times slower).
  - **What changes for existing code.**
    - The sort is stable: items the block does not order keep the
      order they had. `qsort` promised nothing.
    - The list is written once, at the end, with the items it held
      when the sort began. A block that raises leaves the list as it
      was (it used to be left half sorted), and a change made to the
      list during the sort is lost.
    - The block is asked whether the right-hand item of a pair goes
      before the left-hand one, so a block that answers true for
      equal items (`a <= b`) still sorts, but puts equal items in the
      reverse of their old order.
  - Not changed: `sortInPlace` with no argument compares in C and
    calls no Io code; `sortInPlace(expression)` has worked out its
    keys in Io since 2026-11-22.
  - With `IO_CALLCC` (off by default) the two new frame states are
    not written out or read back by the continuation code.
  - Tests: `ListSortByTest.io` (19); one in
    `browser/test/vm.test.mjs` (a block that awaits JS Promises, a
    sort inside an `asyncCall`, and a long sort giving JS a turn).
    The two tests that used a sort's block as their example of code
    run from C now use `Date cpuSecondsToRun`.

- **Cancel and timeout** (released `2026.12.15`). The rest of
  step 3 of the queued item under "Recommended next", where the
  decisions are recorded with their dates. In `libs/iovm/io/Actor.io`
  for every host, and in `browser/` for the JS side.
  - **`aFuture cancel`** ends that call and nothing else: the actor,
    the rest of its queue and other Futures are left alone.
    - A message that has not started is taken off the queue and never
      runs. Its Future fails at once.
    - In one that is running, a `Future Cancelled` is raised where its
      code waits (`Coroutine endWaitWith`, the entry below), so its own
      handlers run. The Future fails when the message has ended, and
      fails with the `Future Cancelled` whatever the message then did:
      caught it and returned, raised something else, or never waited
      again and ran to its end. The actor then takes its next message.
    - Whatever is waiting on the result has the exception raised where
      it waits, as for any failed message.
    - A cancel is not passed on: a message that was itself waiting on
      another actor's Future leaves that one as it was.
  - **`aFuture timeout(seconds)`** is a cancel that a timer makes,
    with a `Future Timeout`, which is a `Future Cancelled`. The time
    counts from the message, so it covers the wait in the queue. When
    the Future settles first the timer is dropped, so it does not keep
    a program from ending.
  - **From JS:** the Promise that stands for an Io Future (what
    `io.asyncCall` returns, or one Io handed over) has `cancel()` and
    `timeout(ms)`. Both send the message to the Io Future; nothing
    settles on the JS side until the Io code has ended. The Promise
    rejects with an `IoError` whose `ioError` is the exception.
  - **Io waiting on JS:** a `JSFuture` answers `cancel` and
    `timeout(seconds)` too: `JS fetch(url) timeout(5) await`. There is
    no Io code doing the work, so what ends is the waiting: every
    coroutine in `await` has the exception raised there, and so does
    a later `await`. The JS work is not told, and its result is not
    used when it arrives.
  - In Io the holder of a call has a `FutureProxy`, which passes every
    message on to the result, so the Future is reached through it:
    `f := obj futureSend(load); f _future timeout(0.5)`.
  - `handleActorException` is sent for a cancelled message as for any
    failed one; the default prints nothing for a `Future Cancelled`.
  - **Cost**, under wasmtime, against the entry below: `futureSend`
    and use 73 to 74 µs, `asyncSend` 36 to 37 µs.
  - **Tests.** `FutureCancelTest.io` (19); three in
    `browser/test/vm.test.mjs` (cancel from JS, timeout from JS, Io
    cancelling or timing out its wait on a JS Promise).
  - **Open, Claude's notes, not agreed.**
    - The names, all Claude's: `cancel`, `cancelWith`, `timeout`,
      `stopTimeout`, `Future Cancelled`, `Future Timeout`, and in JS
      `cancel()` and `timeout(ms)`.
    - `f _future cancel` is how Io code reaches the Future. It works,
      and `_future` reads as private. A send that answers the Future
      itself (`actorSend` does, with a message object) may want a
      plainer form.
    - A timer is a coroutine that waits and then cancels. It is
      simple, and each pending timeout costs a coroutine.
    - "One protocol for both kinds of Io Future" (proposed under the
      queued item) is now true of `state`, `isReady`, `cancel`,
      `timeout` and `stopWaiting`, and not of the rest: an actor
      Future has `setResult` and `setError`, a `JSFuture` has `label`.
    - A cancelled message that never waits again cannot be stopped.
      With a time slice it could be: the host already stops
      background code that way. Not built, and it would break the
      rule that the exception arrives where the code waits.

- **A coroutine's wait can be ended with an exception** (released
  `2026.12.15`). The first part of step 3 of the queued item
  under "Recommended next": the building block that cancel and timeout
  need. Steve, 2026-12-15: "please start work on whatever you'd
  recommend from the roadmap"; this is what Claude recommended. In the
  core VM, for every host. Cancel and timeout (above) use it.
  - **`aCoroutine endWaitWith(anException)`** raises anException in
    that coroutine at the point where it waits: in `wait`, `yield` or
    `pause`, where it uses a Future's result, or at an `await` of a JS
    Promise. The code there can catch it with `try` like any other
    exception and carry on. Uncaught, it ends the coroutine as any
    exception does. This follows Steve on the timeout, 2026-12-12: "It
    seems like it should raise an exception that it gets a chance to
    deal with".
  - **Only waits are ended.** A coroutine that is not waiting (it has
    not started, or is running, or a time slice parked it) gets the
    exception when it next comes to wait. Code that never waits is not
    interrupted, as decided for the timeout ("the exception arrives
    where the Io code waits").
  - **It goes to the coroutine that is really waiting.** `try` runs
    its code in a coroutine of its own, so a method that waits inside
    a `try`, or an actor's message (the actor loop runs each in a
    `try`), is waiting in that inner coroutine. `endWaitWith` follows
    the chain down (`Coroutine innermost`, with a new primitive
    `Coroutine runningChild`) and raises it there, where the `try`
    around the wait catches it. One left for a coroutine that then
    enters a `try` goes in with it, and comes back out if the code in
    the `try` never waited.
  - **What the wait recorded is taken back** (`Coroutine waitEnded`):
    its timer, and its place among a Future's waiters. The Future is
    left as it was, and other coroutines waiting on it still get the
    result. `await` now records its Promise the way `waitOnResult`
    records its Future, and `JSFuture` answers `stopWaiting`.
  - Tried on an actor: ending the wait of a message that is running
    fails that message's Future with the exception, and the actor
    goes on to its next message.
  - **Cost**, under wasmtime, against the entry below: a pair of
    yields 15 to 16 µs, `wait(0)` 3 to 4 µs, `try` 9 to 10 µs,
    `futureSend` and use 70 to 73 µs, `asyncSend` 35 to 36 µs. It is
    one slot lookup at each wait, and two at each `try`.
  - **Tests.** `CoroEndWaitTest.io` (15); one in
    `browser/test/vm.test.mjs` for an `await` of a Promise that never
    settles.
  - **Open, Claude's notes, not agreed.**
    - The names: `endWaitWith`, `innermost`, `runningChild`,
      `waitEnded`, `waitException`.
    - The exception is whatever object the caller gives. Cancel and
      timeout will want protos of their own, to be named with `Future
      Deadlock`.
    - Cancel and timeout were built on it the same day (the entry
      above).

- **A time slice no longer ends inside the VM's coroutine
  bookkeeping** (released `2026.12.15`). The fault is described
  under "Recommended next" > "Queued" ("A time slice can end partway
  through the Scheduler's own bookkeeping"). Steve, 2026-12-15, asked
  whether to fix it before step 3: yes. In the core VM and
  `browser/io_browser.c`. Time slices exist only in the browser and
  Node build, and only when one is set.
  - **The fault was wider than the timer list.** Io's own code for
    coroutines, Futures and actors is written for coroutines that
    switch only at a wait: it looks at a queue and then acts on what
    it saw. A time slice parks a coroutine between any two messages,
    so other coroutines ran in between. Each of these was reproduced:
    - Two coroutines in `wait` at once: one came back to a timer list
      the other had changed, and raised from inside it. Reproduced
      with a very short slice, the VM could end with "Coroutine
      Exception loop detected".
    - A `wait` whose timer went off before it reached its `pause`
      then paused with no timer, and never woke. This was the other
      half of the failures of the Node test that first showed the
      fault (a counter that stopped counting).
    - An actor woken for a message that was not yet on its queue
      found nothing, went back to sleep, and was never woken for it.
    - A message could be run before `futureSend` had made its proxy.
      The result then had no proxy to become, and every use of the
      proxy called `forward` again without end.
    - A proxy could become its result between being chosen to answer
      a message and its first step, which then asked the result for
      `_future`.
  - **The rule.** A slice does not end while a method marked with
    `Block setNoSlice(true)` is running in the current coroutine. The
    host asks the VM before it parks anything
    (`IoState_isInNoSliceMethod`, which walks the coroutine's frames),
    and looks again at every step until the method has returned or
    the coroutine has waited. Nothing is kept on the coroutine, so an
    exception out of such a method leaves nothing to undo; the flag
    the browser set around `yield` and `pause` (`hostNoSlice`) is
    gone.
  - **What is marked.** `Scheduler addTimerAt`, `addTimer`,
    `removeTimerFor`, `wakeExpiredTimers`, `idleUntilNextTimer`;
    `Coroutine yield`, `pause`, `resumeLater`; `Object wait`,
    `coroDo`; `Future setResult`, `setError`, `wakeWaiters`,
    `waitOnResult`, `stopWaiting`; `Object actorRun`, `actorStart`,
    and three small methods split out so that they could be marked:
    `actorEnqueue`, `actorWaitForMessage`, `actorTakeOver`; and
    `JSFuture await` in the browser. Nothing that runs a message's
    own code is marked (`actorProcessQueue`, `try`, `futureSend`,
    `actorSend`), since that would keep the slice from ending for as
    long as that code ran.
  - **Two changes that are not marks.** `futureSend` makes the proxy
    before the message goes on the queue (`actorSendForProxy`). A
    proxy's `forward` is now a block that holds its Future, in place
    of a method that asked the proxy for it, and it sends the message
    to the result that `waitOnResult` returns.
  - **Cost.** Under wasmtime: `futureSend` and use 66 to 70 µs,
    `asyncSend` 32 to 35 µs; a pair of yields, `wait(0)` and `try`
    unchanged. The check itself runs only when a slice has run out.
  - **Tests.** `NoSliceTest.io` (11). One in
    `browser/test/vm.test.mjs`, which sets a slice so short that every
    check parks what is running, and pads the code so the cut falls
    on every step of a wait, an actor send, a Future's wait and an
    `await`; it fails without the change. The Node test that showed
    the fault, run 40 at a time: 35 of 480 runs failed before (the
    three sets of 160 above), 1 of 480 after, and that one for
    another reason (below). That test now disposes its VM when an
    assertion fails, so a failure no longer hangs the run.
  - **Open, Claude's notes, not agreed.**
    - The name `setNoSlice` is Claude's. It is a new slot on Block,
      and so a small addition to the language that only one host
      gives a meaning to.
    - **User code has the same exposure.** With a time slice set,
      another coroutine can run between any two messages of code
      that does not wait: `n = n + 1` on a shared slot can lose an
      update. That has been so since time slices were added and the
      READMEs did not say it; they do now, with `setNoSlice` as the
      way to keep a method in one piece. It sits badly with "code
      between waits is never interrupted", which Io code otherwise
      relies on, and with Direction's "don't break what running code
      expects". A slice is opt-in, which is the present answer.
    - The one remaining failure in the 480 loaded runs: a coroutine
      that waits was counted as busy for 149 ms. "Busy" is measured
      on the wall clock, so a machine that stops the whole process
      for most of a slice can make a waiting coroutine look as if it
      ran that long. Not seen in the 480 runs before the change,
      most of which got that far; one in 480 does not show whether
      the change made it likelier.
    - `interrupt()` and `interruptBackground()` still raise inside
      marked code. What that leaves behind was not looked at.

- **JS-to-Io calls follow JS's rules** (released `2026.12.15`).
  Step 4 of the queued item under "Recommended next". "JS-to-Io" is JS
  code calling Io. All of it is in `browser/`; the core VM is unchanged.
  - **A plain call may not wait.** `io.lobby.foo()`, or an Io block or
    object called as a JS function, returns what the Io code returns.
    A wait in it (`wait`, `yield`, `await`, using an actor's result)
    raises an Io exception at that point, which names `io.asyncCall`.
    Io code can catch it; otherwise JS gets a thrown `IoError` whose
    backtrace shows where the wait was. Before, JS got `null` and the
    Io code ran on.
  - **An Io Future that crosses to JS arrives as a JS Promise:** the
    Future itself, or the proxy `futureSend` returns while it has no
    result. It resolves with the result and rejects with an `IoError`
    (message, backtrace, the Io exception). It is the same Promise
    each time the Future crosses. Handed back to Io before it settles,
    it arrives as the Io object it stands for. A JS Promise that Io
    was given (a `JSFuture`) goes back to JS as that Promise.
  - **`io.asyncCall(target, name, ...args)`** does
    `target actorSend(message)` in Io and returns the Promise for that
    Future. It always returns a Promise and never throws. `io.call` is
    another name for it. `io_start` and `Scheduler hostCall`, which
    ran each call as a coroutine of its own, are gone, and
    `io_abi_version` is 3.
  - A failed message whose Future JS holds as a Promise is not printed
    by Io: the Promise rejects, and an unhandled rejection is JS's.
  - How it is built: `agents/wasm/Bridge.md`, "Io Futures as JS
    Promises".
  - Found while building it (Claude's, told to Steve):
    - **`asyncCall` costs more than `io.call` did.** In Node, a method
      that adds two numbers: about 19,000 calls a second, against
      29,000 before (and 60,000 for the plain call). The time goes to
      the actor's Future, its `try`, and a second entry into the VM to
      run the message at once. Not yet looked at for savings.
    - **A block used as a timer or event callback that waits now
      throws into its JS caller.** From `setTimeout` in Node that is an
      uncaught exception. This is the rule as decided; it is the case
      Steve's wish for promises is about.
    - **A method that sends its own object a message with
      `futureSend` and uses the result can't finish** when it was
      itself called with `asyncCall`: the second message is behind the
      first in the queue. It is the deadlock the Guide says is
      detected. With the check restored (see the queued item) the
      wait raises and the Promise rejects; before that it stayed
      pending. The README says so beside `asyncCall`.
    - **Each side holds the other until the Promise settles.** A
      Future that never settles is never collected, on either side.
      And once it has settled the Promise is an ordinary one: handed
      back to Io then, it arrives as a `JSFuture`, not as the Io
      Future.
    - **On `System exit` and `dispose` every such Promise rejects.**
      Those `asyncCall` did not return are marked as handled first,
      since JS may never have looked at them (a handler's return
      value) and tearing down a VM should not be an unhandled
      rejection. Claude's choice, not discussed.
    - An `IoError` holds its Io exception, and through it the
      coroutine that raised, until JS collects the error. So does one
      thrown by a plain call; it is how `e.ioError` works.
  - Not done: cancel and timeout (step 3); `io.asyncEval`; the
    release notes entry, at release time. The follow-up posted on #582
    names `io.call` and says several calls can be in flight, so its
    author is to be told when this ships (Steve sees the text first).
  - Tests: `browser/test/vm.test.mjs` 62 (3 new, 2 rewritten for the
    new rule, 4 changed); `browser/test.html` 86 (3 new).

- **A coroutine that finishes no longer wakes the one that started
  it** (released `2026.12.15`). Step 2 of the queued item under
  "Recommended next", where the fault is described. In the core VM
  (`IoCoroutine.c`, `IoState_iterative.c`, `Exception.io`), so for
  every host.
  - **The rule.** When a coroutine runs to its end, control goes, in
    order, to: the coroutine that ran it with `run` and is parked in
    that call (which is what `try` does); else the coroutine whose
    `resume` last switched to it, if that one is still parked in that
    `resume`. That `resume` answers nil, and `yield` and `pause` then
    carry on with the run queue. A coroutine that C started with an
    eval loop of its own (the main coroutine, the one a script runs
    in, the browser's tick) ends that loop, as before. The older rule
    (go to the coroutine that started it) is the last resort.
  - `coroDo` takes its own entry off the run queue when its coroutine
    ends without yielding.
  - Considered and not done (Claude's): a finished coroutine hands
    control to the scheduler, as a `pause` does. An explicit
    `c resume` would then no longer return when `c` ends if other
    coroutines could run, and in the browser the return of a JS-to-Io
    call would wait behind a round of background work.
  - Cost, under wasmtime: a pair of yields 13.9 to 14.0 µs; starting
    and finishing a coroutine 13.2 to 12.5 µs; `try` unchanged.
  - Tests: `CoroFinishTest.io` (14, of which 11 fail without the
    change), one in `test_iterative_eval.c`, one in
    `browser/test/vm.test.mjs`.

- **Actor Futures that can fail** (released `2026.12.15`). Step
  1 of the queued item under "Recommended next". All of it is in
  `libs/iovm/io/Actor.io`, inside Io, for every host.
  - A message sent with `futureSend` that raises settles its Future
    with the exception. A coroutine that uses the result has the
    exception raised at that point, so `try` around the use works;
    every waiter gets it, and the proxy raises the same exception each
    time it is used. A Future answers `state` ("pending", "resolved"
    or "rejected", the words a `JSFuture` uses), `isReady`, `result`
    and `error`, and settles once. `waitOnResult` returns the result.
  - `handleActorException` is sent the exception and the Future. The
    default prints the stack only for an `asyncSend`, where nothing
    can be waiting. A handler that raises is printed, and the actor
    goes on.
  - An actor whose coroutine is ended (the fault found on 2026-12-12)
    fails the message it was running with the error that ended it,
    and a new coroutine takes the rest of the queue. In Node, a
    JS-to-Io call stopped with `interruptBackground()` now rejects
    with "interrupted", and the next call to the same Io object runs.
  - A `return` in code passed to an actor
    (`list futureSend(foreach(v, return v))`) ended the actor's loop
    for good. It now ends that message only.
  - `futureSend` and `asyncSend` are the definitions. `@` and `@@`
    work as before and warn on standard error, once for each place in
    the source. The tests, Tutorial, FAQ, both READMEs and the samples
    use the words, and the Guide and the Book have a section
    "Exceptions in Futures". The Tutorial's coroutine example
    (`task(3) @@`) ran the task at once and then failed; it is
    replaced with one that runs.
  - Cost, measured under wasmtime: a `futureSend` and the use of its
    result 47 to 53 µs, an `asyncSend` and a `yield` 37 to 40 µs.
  - Claude's choices, which are Steve's to change: the names
    (`setError`, `state`, `result`, `error` on a Future; `actorSend`,
    `actorStart`, `actorFailed` on `Object`); the warnings going to
    standard error, where `deprecatedWarning` writes to standard
    output; and that a `futureSend` which fails and whose result
    nobody uses prints nothing. The last follows the default as
    decided, and is the same question as a failed Future that JS
    ignores.
  - Not done: the Reference pages are not regenerated from the changed
    doc comments.
  - Tests: `ActorFutureTest.io`, 21 tests (485 in the Io suite), and 1
    more in `browser/test/vm.test.mjs` (58).

- **Bridge follow-ups from the first user's own list** (released
  `2026.12.15`). After `2026.12.09` the author of #582 pointed
  to their tracking list of eight upstream requests (io-nodejs issue
  #8, section 3). Run against the release: three were fixed by it (the
  error text at the JS boundary, the output buffer, the bridge size),
  two were faults still there and are fixed here, and three are open.
  - Fixed: code that caught "can't wait or switch coroutines here"
    failed at its next wait with "nothing left to resume", and a
    coroutine waiting for its turn could be dropped for good. `yield`
    and `pause` had taken the next coroutine off the run queue before
    `resume` refused. They now check first (`Scheduler
    hostCheckSwitch`), and `pause` takes back the timer `wait` had set.
  - Fixed: `apply` and `bind` on a proxy were sent to the Io object as
    messages, so a block given to Node's `EventEmitter` failed. They
    now call the Io object, as they would a JS function.
  - Open, and now planned: the `null` a plain call from JS returns when
    the Io method waits, and cancelling a call that is waiting. See
    "Queued" under "Recommended next" for what Steve decided on
    2026-12-09 and 2026-12-10.
  - Open, still to be discussed with Steve (Claude's note, not agreed):
    a block given to `sortBy` or `sortInPlaceBy` can't wait, because it
    runs inside the C sort. Their case is a lazy getter that sometimes
    has to load. Doing the block-taking sorts on frames, or in Io,
    would remove the last common primitive with this limit; the cost
    is a slower sort when the block never waits, unless the C sort is
    kept for that case.
  - Left as it is ("ok for now", Steve, 2026-12-09): `proxy.call(a, b)`
    sends the Io message `call` with both arguments, where a JS
    function's `call` would take `a` as `this`. Io blocks answer `call`
    and code may rely on it; a JS library that calls a callback with
    `.call(this, x)` will pass one argument too many.
  - Tests: 2 more in `browser/test/vm.test.mjs` (57).
- **The JS bridge, after its first outside user** (released
  `2026.12.09`). Discussion #582 is from someone who built a Node worker
  pool on `@iolanguage/io` and listed what they had to work around.
  Each item was a fault or a gap in the module, and reproducing them
  turned up more. This is Direction's "build for a real use": none of
  it was found by our own tests. Steve agreed the reply on #582 that
  commits to this (2026-12-08, "post both"); inclusion of the pool in
  the package was declined for now, to be looked at again once it needs
  only public API.
  - Faults fixed (goal 7 for the first two):
    - Values crossed in a fixed 64 KiB buffer. A larger one read as
      `null` in JS, or threw a bare `RangeError` going in. An Io error
      message longer than the buffer was copied past its end, after
      which every call into the VM trapped. The buffer now grows, and
      is given back past 1 MiB. `eval`'s input buffer had the same
      limit and grows too.
    - A JS function Io called that went back into Io and grew the wasm
      memory lost its result: the JS side kept a view of the old
      memory. JS now writes values to a buffer of its own and copies
      them in last.
    - Text outside ASCII is held wide in Io, and the bridge sent the
      raw bytes: strings, Map keys, error messages, and the `==> value`
      line of an eval (so `"héllo"` typed into the REPL showed
      garbage).
    - An Io proxy handed back to Io failed with "does not respond to
      'then'"; the JS side never wrote `TYPE_IOREF`.
    - JS errors from get, at, call and jsfunction lost their message,
      and one from set was ignored. More than 32 arguments to a JS
      call were dropped silently. A message name over 255 bytes was
      cut. A result that can't be serialized (a cycle) read as `null`.
    - The output buffer was only emptied by an eval. And an exception
      that ended a background coroutine in its first tick was printed
      twice: `Scheduler hostRun` still printed it, from before
      coroutines reported their own (`handleException`).
  - Changed, and able to affect running code (stated in the release
    notes):
    - A string from JS now arrives as Io holds a literal of that text
      (ASCII, UCS-2 or UCS-4), where it was UTF-8 bytes. `size` counts
      characters and it equals the literal.
    - A proxy's `then` is `undefined`, so a proxy is not taken for a
      Promise.
    - `Io.load` refuses a wasm whose `io_abi_version` differs from the
      module's (2 now; a build without the export counts as 1).
  - New:
    - `io.call(target, name, ...args)`: a Promise for the result of a
      send, which settles when the Io code has finished, waits
      included. Built on a new export, `io_start`, which runs the send
      as a coroutine that time slices apply to, and `Scheduler
      hostCall`, which reports to JS through the coroutine's
      `handleException`, so an exception `try` can't catch
      ("interrupted") is reported too. Calls pending when the VM
      exits or is disposed reject.
    - `IoError` with `backtrace`, fetched from the exception by a
      second send when a send fails. `io.onExit`.
    - In the core library: `Exception backTraceString`, and
      `performWithArgList` forwards the message it was asked to send
      (it forwarded itself).
  - Measured (Node 22, Apple Silicon), against the `2026.12.07`
    package, best of five: a send from JS with two numbers 62,000 a
    second both before and after; with a 100-character string 54,000
    and 54,000; with a 10,000-character string 46,000 and 46,000 (it
    was 39,500 until the ASCII check was done a word at a time); Io
    calling JS and eval within 4%. `io.call` 29,000 a second.
  - Seen and left (Claude's notes, none asked for):
    - A send from JS costs about 16 microseconds whatever it does: each
      one makes a coroutine and runs a scheduler tick written in Io.
      `io.call` costs about 34. If the pool's users need more, that is
      where the time is.
    - A JS error reaches Io as its message only; the Error object is
      not kept.
    - An eval that never ends keeps all its output until it does.
    - An error raised from C with text outside ASCII is UTF-8 bytes in
      a Symbol marked ASCII, so it prints correctly and does not equal
      the same literal. Older than this work.
    - The VM's own UTF-8 converters stop at a zero character
      (`UArray_asUTF8`, `convertToFixedSizeType`). The bridge uses its
      own; the embed component still uses the VM's.
  - Tests: 15 more in `browser/test/vm.test.mjs` (55), 4 more Io tests
    (460), the npm package test calls `io.call`.
- **Lookup follow-ups** (released `2026.12.09`). Three things
  from a second pass over the lookup path:
  - A message remembers that its name is not in the locals proto
    (`localsMissVersion`, valid while `slotVersion` is unchanged), so a
    name sent with no target checks only the locals' own slots before
    going on to `self`, and goes there without a trip round the eval
    loop. Measured (wasmtime, Apple Silicon), against `2026.12.07`: a
    loop of bare-name calls 0.287 s to 0.251 s; `bench/micro.io`
    slotAccesses 8.2 to 9.6 M/s and blockActivations 7.8 to 9.1 M/s;
    instantiations 1.71 to 1.73 M/s (1.82 before the cache fix, so most
    of that cost remains: the locals' own slots and the `self` slot
    still have to be read); the mixed workload 1.32 s to 1.29-1.31 s.
  - A fault left by the `2026.12.07` fix: a message renamed with
    `setName` after it had run kept the cache entry for its old name,
    so the next send could read the slot from the wrong object in the
    chain. Before that fix it returned the old name's value.
    `IoMessage_rawSetName_` now drops the entry.
  - An older fault, found by a test written for the first item: a
    method that changed its locals' proto list (`thisLocalContext
    prependProto(x)`) left the change on the pooled locals object, and
    later calls of any method inherited from `x`. Such locals are no
    longer returned to the pool. Not looked at: other flags a method
    can set on its locals (`setIsActivatable`), which the pool does
    not reset either.
  - Tests: four more in `LookupCacheTest.io` (27); two of them fail on
    `2026.12.07`.
- **The lookup cache gave one object another's method** (released
  `2026.12.07`; found 2026-12-04 while reading the slot-write code for the
  hook under "A closer look at strvct"). Each message caches where its
  last slot lookup ended. Since March 2026 the cache was keyed on the
  target's tag, which all plain objects share, and held the slot's
  value. Faults, all with no error raised: two objects with different
  protos at one call site could get the same method; an inherited method
  called by bare name in a loop ran with the caller's locals as `self`
  after the first call; a loop variable read through another object
  kept its first value (`for(i, 1, 3, o i print)` at the top level
  printed `111`); `removeSlot`, `removeAllSlots`, `setProto` and
  `become` were not noticed. A `:=` anywhere reset the cache, which is
  why it went unreported.
  - The cache now holds the target's single proto and the object the
    slot was found in, and reads the value on each hit. `slotVersion`
    is bumped only when a lookup could move: a slot added to or removed
    from an object that is some object's proto (a new flag, `isProto`),
    a change to a proto list, or `become`. Writing a local, or an
    existing slot, no longer resets it.
  - Also fixed: `removeAllSlots` on a clone with no slots of its own
    cleared its proto's table (`Object clone removeAllSlots` emptied
    `Object`).
  - Measured (wasmtime, Apple Silicon): mixed code within 1%. Creating
    objects is about 7% slower and a tight loop of inherited calls
    about 3%. The 7% is the price of the correct path for a name found
    through `self`: the lookup on the locals has to miss before `self`
    is tried, and the old cache skipped that, which is what gave the
    wrong `self`. Remembering on the message that a name is not in the
    locals proto wins some of it back; done afterwards (the entry
    above).
  - Tests: `LookupCacheTest.io`, 23 tests, 11 of which fail on
    `2026.12.04`.
- **An exception that ends a coroutine is printed** (released `2026.12.07`):
  a coroutine started with `coroDo`, `coroDoLater` or `run` that raised
  kept the exception in its `exception` slot and nothing said so. Classic
  Io printed the backtrace of a coroutine that died with no parent set
  (and only `try` set one); the stackless VM gives every coroutine a
  parent, which lost that. When an error has popped every frame of a
  coroutine, the eval loop now pushes one more: `handleException(e)` sent
  to the coroutine, default `e showStack` (the same as
  `handleActorException`). It runs as ordinary frames, so it can wait or
  yield. A nil `handleException` slot means something else receives the
  exception: `try` sets it, as do `IoCoroutine_try` and, in the browser
  host, the eval's coroutine and a call from JS while JS is waiting for
  it. If `handleException` raises, that exception is printed and the
  coroutine ends. A Sandbox limit still ends the handler, because the
  limit's error is raised again at every step. Cost: `try` sets one more
  slot, about 2% on `try(nil)`. The naming and the default are Claude's
  choices, made while fixing a silent failure; Steve asked for the fix,
  not for this design in particular.
- **`System version` names the build** (#574, released `2026.12.04`):
  every release reported `20260302`, a constant in `IoVersion.h`, so the
  reporter of #574 could not tell they were running a release from before
  backtraces existed. The Makefile now writes the version into
  `build/gen/IoVersionBuild.h` from `IO_VERSION`, which defaults to
  `git describe --tags --always --dirty`; the release workflow sets it to
  the tag.
- **A hint when the script's directory wasn't granted** (#572, released
  `2026.12.04`): a WASI host reports a path outside the granted
  directories as missing, so `wasmtime io_static.wasm script.io` said
  only "unable to read file". `CLI doFile` now checks whether the
  script's directory is visible and, when it isn't, says so and prints
  the `wasmtime --dir=...` command.
- **The arguments of `list(...)` can wait** (released `2026.12.04`): `list`
  was an Io method that ran `call message argsEvaluatedIn(call sender)`,
  a nested eval, so `list(aFuture + 0)` raised "can't wait or switch
  coroutines here" in a JS host. It is now a primitive (`IoObject_list`)
  whose arguments the eval loop evaluates as frames. `list(1, 2, 3)` is
  also about twice as fast.
- **A tail call ran a primitive twice** (#568, released `2026.12.03`):
  `IoState_activateBlockTCO_` set `needsControlFlowHandling`, which the
  loop only consumes after a CFunction returns, so the first primitive of
  the tail-called method was run and then run again. Three more faults
  found while investigating: the same flag was left set when `doString`
  of source that doesn't compile raised (the loop now clears it on error
  unwind and before every CFunction); recursion through a C function
  (a `sortInPlaceBy` block, an activatable object's `activate`) overflowed
  the 64 KB wasm stack, and is now an Io error at
  `maxNestedEvalDepth` (50), with `activate` methods run as frames;
  `lexicalDo` removed a proto it had not added. Tests: `TailCallTest`,
  `RunsOnceTest`, `StackOverflowTest`. Found and not fixed here: the
  memory a long tail recursion keeps (parked, under "Recommended next"),
  and the arguments of `list(...)`, which couldn't wait in a JS host
  (fixed in #571).
- **Primitives audited for bad arguments** (released `2026.11.30`): every
  typed argument fetch is followed by a return when the argument was
  wrong, setters and multi-argument primitives check before they change
  anything, the array library raises exceptions where it used to end the
  process, and several out-of-range values that read or wrote out of
  bounds now raise. `File standardError` objects no longer close stderr
  when collected. `make check-sweep` (also in CI) calls about 1,900
  primitives with 14 bad argument lists each. The convention is in
  CLAUDE.md under "Error handling". Not covered: the sweep runs in wasm,
  where a stray read inside linear memory doesn't trap, so it catches
  traps, exits and changed receivers but not every bad read; the same
  fixes were checked under guarded allocation on the `native` branch.
  `BigInt` is registered only by the embed component, so the sweep
  (which runs `io_static`) doesn't reach it; its primitives were read by
  hand and already return on a bad argument.
- **Compile errors from the operator shuffle stop the shuffle** (released
  `2026.11.30`): `a :=` with no value, a run of more than 31 pending
  operators, and a bad `OperatorTable` entry each raised the error and
  then carried on, reading a null message or writing past the level pool
  (a wasm trap). `File readToBufferLength` now checks its arguments and
  that the file is open. Found by auditing the `native` branch's
  primitives.
- **Released `2026.11.29`**: the embed component flushes standard output
  before each call returns (what Io printed was lost when the host's
  stdout was not a terminal), and the Python wrapper releases a handle
  when its `IoObject` is collected. `make check-embed` now compares a
  piped run with `embed/test/output.expected`.
- **Io as a component other languages can call** (released `2026.11.28`, marked new and relatively untested):
  `make embed` builds `io_embed.wasm`, which exports the
  `iolanguage:io/vm` interface in `embed/wit/io.wit`. `make check-embed`
  runs 79 checks from a second component composed with it;
  `make check-embed-python` runs a Python host. Release builds attach
  `io_embed.wasm` and `io.wit`.
- **`System exit` in the browser build** (released `2026.11.28`) ends the
  VM cleanly; before, the eval that called it never finished. `io.exitCode`.
- **Released `2026.11.25`**: stdout is flushed before standard input is
  read, so the REPL prompt appears before the user types (#557, issue
  #556). Workflow actions moved off Node 20 (#555).
- **Released `2026.11.23`**:
  - **Output while an eval runs** (#550): `io.eval(code, { onOutput })`;
    the REPL shows a long eval's output live.
  - **Sandbox limits enforced** (#551, issue #353): `setTimeLimit` and
    `setMessageCount` are checked by a host poll installed in the
    sandbox's VM; the count is in evaluator steps.
  - **Stopping background code** (#553): `io.backgroundBusy`,
    `io.onBackgroundBusy`, `io.interruptBackground()`. Nothing is stopped
    automatically, and coroutines that wait or yield are never reported
    or stopped. Also fixed `loop(yield)` stalling with time slices on
    (`yield` and `pause` now finish before a slice ends).
  - **`CLAUDE.md` refreshed** (#552).
  - **Time slices and interrupt** (#548, issue #441). The eval loop calls
    `IoState.hostPollCallback` between steps every 1024 steps. The browser
    host uses it to return to JS when a time slice is used up
    (`Io.load({ timeSlice })`, off by default) and to raise an
    uncatchable "interrupted" error in the eval in progress
    (`io.interrupt()`). The REPL pages load with a 50 ms slice and a Stop
    button. Cost with no slice set: within noise.
  - **More code can wait in the browser** (#546): `lexicalDo`,
    `interpolate` and `sortInPlace(expression)`, which also became about
    3x faster because the expression runs once per item.
  - **Source text in wide Sequences** (#547): `doString`, `asMessage`,
    `Message fromString` and `interpolate` failed or truncated when the
    string held a non-ASCII character. Source files were never affected.
  - **Backtraces hide the VM's `opShuffle` line** on a compile error
    (#545).
- **Released `2026.11.22`**: parser and exception fixes from the issue
  backlog. Negative literals (`-1 acos`, #489); an operator directly
  before a minus (`a:=-1`, `x*-1`); operators added mid-file take effect,
  because run source is shuffled one statement at a time (#494, #438); a
  colon is no longer an identifier letter (`a:=2`, #253); `return`,
  `break` and `continue` pass through `try` and `catch` (#37); future
  sends leave code arguments unevaluated (#55); assignment with arguments
  on the left; the colvmn submodule over https (#504).
- **Issue backlog cleared** (2026-11-21 and 22): pre-WASM issues closed at
  the maintainer's request; #404 and #434 closed with replies.
- **VM bugs found while building the scheduler: all fixed.** Syntax errors
  crashing the VM (#511); the retain-stack growth in loops and coroutines
  ([Debug_Loop_Leak.md](../../agents/stackless/Debug_Loop_Leak.md), #513);
  `make` not tracking header dependencies (#515); and backtraces saying
  "nothing on stack" (#516). An exception now records its trace from the
  frame chain when it is raised (`Exception stackTrace`, `stackTraceLines`;
  `IoState_recordStackTraceOn_`). Known limit: a tail call reuses its
  caller's frame, so the caller of a method's last call has no entry.
- **Released `2026.11.20`**: everything below dated 2026-11-19.
- **Released `2026.11.19`**: backtraces, CLI exit status 1 on an uncaught
  exception (#517), header dependencies.
- **Outside PRs #491 and #492** (2026-11-19, released in `2026.11.20`), both by Weixie
  Cui and both closed in favour of our PRs that carry their fixes: #521 on
  master and #522 on `native`.
  - `List fromEncodedList` cleared the reference id before sending
    `objectForReferenceId(id)`, so the hook always received nil. Also new:
    an error raised by the hook stops the decode.
  - `Date setDay` accepted day 31 for April, June and September.
- **`Date setMonth` and `setYear` keep the month** (2026-11-19,
  released in `2026.11.20`). A day the new month doesn't have used to carry into the
  month after (Jan 31 `setMonth(2)` gave March 3); it now becomes the
  month's last day. Same for `setYear` on Feb 29. Found while fixing
  `setDay`.
- **`FRAME_STATE_AWAIT_JS` removed** from the core VM (2026-11-19), with
  `awaitingJsPromise`, `suspendedCoro` and the frame's `awaitInfo`. Nothing
  had used them since Phase 4i.
- **The Io-side handle table grows** (2026-11-19, released in `2026.11.20`). It was
  fixed at 1024 entries (Io objects JS holds, plus unsettled Promises) and
  rejected new Promises when full; it now doubles when it fills
  (`ioHandles_grow`, `browser/io_js_bridge.c`).
- **Pages use `<script type="module">`** (2026-11-19, released in `2026.11.20`):
  `browser/index.html`, `browser/test.html` and `repl/index.html` import
  the module directly, and the `io.js` shim is deleted. The release's
  browser kit ships `index.html` instead of `io.js`.
- **#479 closed** (2026-11-19), the last open outside PR. Nothing in it
  applied to master: its build scripts were for the removed CMake build,
  DynLib is gone, the parser cases are now lexer errors, and `File atPut`
  no longer evaluates its position twice because arguments are evaluated
  before a primitive runs.
- **CI builds with wasi-sdk 25**, the same version as the local SDK in
  `deps/wasi-sdk` (was 24). Benchmark history may show a step at this
  commit.
- **More code can wait in the browser** (2026-11-19, released in `2026.11.20`):
  `IoState_evalInFrame_` lets a primitive hand code to the eval loop as a
  frame. Used by `call evalArgAt`, `perform`, `performWithArgList`, `do`
  and the `init` run by `clone`, which also makes List `map`, Map `select`
  and `foreachSlot` waitable. Side effect: `clone` with an `init` is about
  2x faster and `perform` about 1.6x, since no nested eval loop starts.
  A second batch the same day: `Number repeat` runs on the `for` frame
  state and Sequence `foreach` on the `foreach` frame state, which also
  makes List `select` and `selectInPlace` waitable (they use `repeat`).
  `n repeat(literal)` no longer evaluates anything per iteration.
- **Nested lists print correctly** (2026-11-19, released in `2026.11.20`):
  `list(list(2))` printed as `list(list("2"))` because `List
  asSimpleString` applied `asSimpleString` to its elements twice. Present
  since April (#36's fix), so `native` has it too.
- **Build**: the Makefile finds wasi-sdk in `deps/wasi-sdk` (untracked)
  before `~/wasi-sdk` (#519). colvmn pinned to `1a57f19` (#520).

---

## Key Architectural Decisions

**Toolchain**: Compile Io's existing C implementation to WASM using wasi-sdk. Io's C codebase is already fairly portable and the stackless work has eliminated the biggest porting hazard (setjmp/longjmp and stack manipulation).

**Memory**: Use WASM's `memory.grow` for dynamic heap expansion in 64KB pages rather than a static allocation. Start with ~16-32MB, grow on demand, no artificial ceiling.

**Garbage Collector**: Keep Io's existing `libgarbagecollector` — an incremental tricolor Baker Treadmill collector (incremental marking was off from 2009 until 2026-12-23) — as the primary collector. Do **not** switch to WASM GC, whose nominal type system is a poor fit for Io's dynamic prototype-based object model.

**External references** (browser target): Use `externref` for holding JS/DOM object references from within WASM. Use `FinalizationRegistry` on the JS side as a safety net, with Io's existing object `free` hook as the primary eager cleanup path. Use `WeakRef` for non-owning JS->WASM references to avoid cycles.

**API bindings**: Replace platform-specific C bindings with WASI imports for the server target. For the browser target, expose DOM/fetch/WebSockets as WASM imports through a thin JS glue module. Long term, target the WASI component model for typed cross-language interop.

---

## 1. Audit Summary

### What's already WASM-compatible (~80% of codebase)

The entire VM core compiles as pure C with no platform dependencies:
- IoObject, IoMessage, IoList, IoMap, IoNumber, IoSeq — core data types
- IoBlock, IoCFunction, IoTag — method dispatch
- IoCoroutine, IoContinuation, IoEvalFrame — stackless execution (no C stack switching)
- IoState_iterative.c — eval loop (frame state machine)
- IoCompiler, IoLexer, IoToken — parser
- IoProfiler, IoDebugger — introspection
- libgarbagecollector — Baker treadmill collector (pure C, no platform deps)
- libbasekit — collections, UArray, hashing (mostly pure C)
- parson — embedded JSON library

### What needs changes (~20%)

| Category | Files | Difficulty |
|----------|-------|------------|
| Dynamic loading (dlopen) | DynLib.c, IoDynLib.c, AddonLoader.io | **Disable** — not applicable in WASM |
| Process execution | IoSystem.c (system, daemon, getpid) | **Stub** — return errors |
| Pipe I/O | IoFile.c (popen/pclose) | **Stub** — not available in WASI |
| CPU detection | IoSystem.c (sysctl, sysconf) | **Stub** — return 1 |
| Signal handling | IoState_debug.c (SIGINT) | **Stub** — no signals in WASI |
| Platform detection | IoConfig.h, IoSystem.c (uname) | **Add WASM case** |
| Time functions | PortableGettimeofday.c, PortableUsleep.c | **Replace** with WASI clock_gettime/nanosleep |
| NAN detection | libs/iovm/CMakeLists.txt (check_c_source_runs) | **Hardcode** USE_BUILTIN_NAN |
| Build system | All CMakeLists.txt | **Restructure** for cross-compilation |

### What gets dropped

- `libs/coroutine/` — already removed on stackless
- All addons in `addons/` — rely on dlopen, not needed for core
- Windows-specific code — `#ifdef WIN32` blocks, NSIS packaging
- Symbian stubs — dead code

---

## 2. Phased Plan

> Phases 1–3 below are the original plan, kept for history. They were
> implemented with a Makefile and a native `io2c` instead of CMake; see the
> status table above.

### Phase 1: Minimal WASI Build (get it compiling)

**Goal**: `io.wasm` that runs `"hello" println` under wasmtime.

#### 1a. Create wasi-sdk toolchain file

Create `cmake/wasi-sdk.cmake`:
```cmake
set(CMAKE_SYSTEM_NAME WASI)
set(CMAKE_SYSTEM_PROCESSOR wasm32)
set(WASI_SDK_PREFIX "/opt/wasi-sdk" CACHE PATH "wasi-sdk install path")
set(CMAKE_C_COMPILER "${WASI_SDK_PREFIX}/bin/clang")
set(CMAKE_SYSROOT "${WASI_SDK_PREFIX}/share/wasi-sysroot")
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -D__wasi__ -DUSE_BUILTIN_NAN")
```

**Difficulty**: Easy

#### 1b. Solve the io2c bootstrap problem

io2c is a host tool that runs during build to convert `.io` files to C. In cross-compilation, the WASM-compiled io2c can't run on the host.

**Solution**: Two-stage build.
1. Build native io2c first (host compiler)
2. Cross-compile everything else for WASM, using native io2c to generate IoVMInit.c

Implementation: CMake `ExternalProject_Add` or a simple wrapper script:
```bash
# Stage 1: build io2c natively
mkdir -p build-native && cd build-native
cmake .. && make io2c
# Stage 2: cross-compile for WASM using native io2c
mkdir -p build-wasm && cd build-wasm
cmake .. -DCMAKE_TOOLCHAIN_FILE=../cmake/wasi-sdk.cmake \
         -DIO2C_EXECUTABLE=../build-native/_build/binaries/io2c
make
```

The libs/iovm/CMakeLists.txt custom command must use `IO2C_EXECUTABLE` instead of `${PROJECT_BINARY_DIR}/_build/binaries/io2c`.

**Difficulty**: Medium

#### 1c. Switch all libraries to static

WASM doesn't support dynamic linking. Change `add_library(xxx SHARED ...)` to `add_library(xxx STATIC ...)` when building for WASI. Gate with:
```cmake
if(CMAKE_SYSTEM_NAME STREQUAL "WASI")
    add_library(basekit STATIC ${SRCS})
else()
    add_library(basekit SHARED ${SRCS})
endif()
```

Apply to: basekit, garbagecollector, iovmall.

**Difficulty**: Easy

#### 1d. Stub out unsupported APIs

Create `libs/iovm/source/IoWASI_stubs.c` (compiled only for WASI target) with stubs for:

```c
#ifdef __wasi__
// DynLib — no dynamic loading in WASM
void *DynLib_open(DynLib *self) { return NULL; }
void *DynLib_symbol(DynLib *self, const char *name) { return NULL; }

// popen — no process pipes
// system() — no shell execution
// daemon() — no daemonization
// getpid() — return 1
// signal() — no-op
#endif
```

Also add `#ifdef __wasi__` guards in:
- `IoSystem.c` — stub system(), daemon(), getpid(), cpuCount(), platform()
- `IoFile.c` — stub popen/pclose
- `IoState_debug.c` — skip signal(SIGINT, ...)
- `IoConfig.h` — add WASM platform detection

**Difficulty**: Medium (many small changes, but straightforward)

#### 1e. Fix platform-specific build flags

- Root CMakeLists.txt: skip `-msse2` for WASM
- libs/basekit/CMakeLists.txt: skip `-ldl` for WASM
- tools/CMakeLists.txt: skip `-ldl`, `-lm`, `-lcurses`, `SANE_POPEN` for WASM
- libs/iovm/CMakeLists.txt: skip `check_c_source_runs` for WASM, hardcode `USE_BUILTIN_NAN`

**Difficulty**: Easy

#### 1f. Verify basic execution

```bash
wasmtime build-wasm/_build/binaries/io.wasm -- -e '"hello" println'
```

**Milestone**: Io prints "hello" running as WASM under wasmtime.

---

### Phase 2: File I/O via WASI

**Goal**: Io scripts can read/write files using WASI's preopened directory model.

WASI provides POSIX-like file APIs (`fopen`, `fread`, `opendir`, etc.) through wasi-libc. Most of IoFile.c and IoDirectory.c should work with minimal changes since they already use POSIX calls.

**Work items**:
- Test file operations under wasmtime with `--dir` preopened directories
- Fix any `getcwd`/`chdir` issues (WASI sandboxes these)
- Verify stat/lstat work (WASI provides these)
- Stub `IoFile_popen_` to raise Io exception ("not supported on WASM")
- Test IoDirectory operations (opendir/readdir/closedir)

**Difficulty**: Easy-Medium

**Milestone**: Test suite runs under wasmtime (at least the subset not requiring process spawning or dynamic loading).

---

### Phase 3: Clean up platform code

**Goal**: Remove dead platform code, simplify for WASM-only target.

- Remove all `#ifdef WIN32` / `#ifdef _MSC_VER` blocks
- Remove `#ifdef __SYMBIAN32__` blocks
- Remove Windows-specific implementations in DynLib.c, IoSystem.c, IoFile.c, IoDirectory.c, PortableUsleep.c, PortableGettimeofday.c
- Remove NSIS/DEB/RPM packaging from CMakeLists.txt
- Remove `extras/win32vc10/` directory
- Remove `libs/coroutine/` if any remnants exist
- Simplify IoConfig.h to only detect WASM
- Remove shared library build paths (static only)

**Difficulty**: Easy (deletions)

**Milestone**: Codebase compiles only for WASM. No platform conditionals remain.

---

### Phase 4: Browser target

**Goal**: Io REPL running in a browser with full JS interop.

#### Phase 4a: Browser REPL MVP - COMPLETE
- Custom C entry point (`browser/io_browser.c`) with `io_init()`, `io_eval()`, `io_get_output()` exports
- Compiled with `-mexec-model=reactor` (exports `_initialize` + custom functions)
- JS glue (originally `browser/io.js`, now the `browser/src/` ES module) — WASM loader + minimal WASI shim (fd_write capture, clock, proc_exit)
- HTML REPL (`browser/index.html`) — input, output, persistent eval
- `make browser` / `make serve` targets

#### Phase 4b: Bidirectional Io-JS bridge - COMPLETE
- Generic bridge replacing hand-wrapped DOM CFunctions (see Bridge.md)
- JSObject proto with forward dispatch, get/set/at/call/typeof methods
- Binary serialization protocol (12 type tags, 64KB shared buffer)
- Handle tables: jsHandles (JS side, Map), ioHandles (C side, fixed array)
- Deep copy for containers (List/Array, Map/Object, Set), proxy for opaque JS objects
- TypedArray/Vector support, JS undefined singleton, cycle detection
- Error propagation both directions via TYPE_ERROR
- GC marking hook via function pointer (no link-time coupling)
- FinalizationRegistry cleanup for JS->Io proxies

#### Phase 4c: jsfunction (JS callbacks from Io) - COMPLETE
- CFunction `jsfunction(codeString)` on Lobby — wraps `new Function(...)` on JS side, returns JSObject handle
- WASM import `js_new_function(code_ptr, code_len) -> handle`
- Syntax errors in code string raise Io exceptions
- Enables event handlers, callbacks, requestAnimationFrame, setTimeout

#### Phase 4d: Callable IoProxy (Io blocks as JS callbacks) - COMPLETE
- IoProxy uses function target with `apply` trap — Io objects are callable from JS
- `block(x, x * 2)` crosses as TYPE_IOREF, JS gets a callable Proxy
- When JS calls the Proxy, `apply` trap fires → `io_send(handle, "call", args...)`
- Enables: `setTimeout(block(...), ms)`, `addEventListener("click", block(...))`, `Array.map(block(...))`, etc.
- No C changes needed — JS-only change to `makeIoProxy`

#### Phase 4e: Async — Run Loop, Futures, Scheduler

JS owns the run loop. Io is a guest. Every entry into Io from JS is a short, synchronous call that returns promptly. Three layers: eval loop yield-to-host, Future type with auto Promise detection, JS-side scheduler driving Io coroutines via `requestIdleCallback`/`requestAnimationFrame`.

**See [Async.md](../../agents/wasm/subplans/Async.md) for full design.**

**Step 1 COMPLETE**: IoFuture proto + TYPE_FUTURE wire format
- `io_future.c`/`.h` — Future type with await, isReady, state, label, setLabel, forward, type methods
- TYPE_FUTURE (12) wire type on both sides, auto-detection of JS thenables in serializeToWasm
- `js_watch_promise` import wires `.then()`/`.catch()` to `io_resolve_future`/`io_reject_future` exports
- `forward` delegates unrecognized messages (then, catch, etc.) to underlying JS Promise

**Step 2 COMPLETE**: FRAME_STATE_AWAIT_JS + eval loop yield/resume
- AWAIT_JS frame state in eval loop; `await` on pending Future suspends coro and yields to JS host
- `io_resume_eval` WASM export resumes suspended coro when Promise settles
- Saves *active* coroutine (handles `try()` child coro frame swap correctly)
- `do_resume_eval` supports chained awaits (re-yields if another await is hit)
- JS side: `resumeIfAwaiting()` + `pendingAsyncResolve` callback mechanism
- Steps 3+4 (resolve/reject, error handling) subsumed — all tested end-to-end
- 68/68 browser tests passing (2 new asyncAwait tests)

**Step 5 COMPLETE**: Implicit forward — auto-await on unrecognized messages
- Future's `forward` method: resolved → frame redirect to resolved value; pending → AWAIT_JS yield; rejected → error
- AWAIT_JS resume goes to LOOKUP_SLOT (not ACTIVATE) — correct for both explicit await and implicit forward
- `then`/`catch`/`finally` explicit methods delegate to underlying JS Promise
- 73/73 browser tests passing (5 new implicit forward tests)

**Difficulty**: Hard — **Milestone**: `JS fetch(url)` yields to JS, resumes on resolve, no callbacks in Io code. **Reached.**

**Layer 3 (JS-side scheduler) COMPLETE** as Phase 4i, which also replaced the Step 2 mechanism: `await` now parks the coroutine with the scheduler instead of leaving the eval loop through `FRAME_STATE_AWAIT_JS`, so several coroutines can await at once.

#### Phase 4f: BigInt — COMPLETE

- Vendored libtommath v1.3.0, created IoBigInt type, added TYPE_BIGINT (13) to wire format
- Full arithmetic, comparison, conversion methods; JS BigInt round-trips losslessly
- See [BigInt.md](../../agents/wasm/subplans/BigInt.md) for full design

#### Phase 4g: Rich JS objects (future, driven by real use cases)

- Formerly Async Step 6 — deferred until needed
- JsXhrRequest, JsEvent, JsPersistence wrapping platform-specific JS objects
- See [Async.md](../../agents/wasm/subplans/Async.md) Step 6 for design

**Difficulty**: Medium

#### Phase 4h: JS module and npm package — module COMPLETE, npm READY

- `browser/io.js` split into the `browser/src/` ES module: `class Io` with `Io.load()`, `await io.eval()`, `io.lobby`, `onOutput`, `dispose`. It works in browsers and Node, and each VM is independent.
- Node tests (`make check-browser-node`) in CI.
- `@iolanguage/io` package staged by `make npm-package` and checked by `make check-npm-package`. The Release workflow publishes it on a release tag by npm trusted publishing, with no token. The `iolanguage` npm org exists and `2026.11.16-alpha` was published by hand on 2026-11-16 (a package must exist before a trusted publisher can be added).
- The pages (`browser/index.html`, `test.html`, `/repl/`) import the module with `<script type="module">`; the `io.js` shim that first kept them working was removed on 2026-11-19.
- See [JS_Module_Refactor.md](../../agents/wasm/JS_Module_Refactor.md).

#### Phase 4i: Browser scheduler — COMPLETE

Io coroutines, `@` actors and `wait` run inside the JS event loop. Io never blocks the JS thread.

- Every entry from JS runs one scheduler tick: a short-lived coroutine (`Scheduler hostRun`, Io source in `browser/io_browser.c`) resumes runnable coroutines until none are left or a 10 ms budget runs out, then tells JS when it next has work. `class Io` sets a timer for that, and ticks again when a Promise settles.
- An eval is a coroutine. If it parks, `io_eval_input` returns 2 and a later `io_tick` finishes it. An eval that nothing can wake fails with "nothing left to resume", as native Io does.
- `await` on a JS Promise parks the coroutine on the Future, so any number of coroutines can await at once.
- JS calls into Io from the event loop (proxy sends, event handlers, timers) run as coroutines too. One that parks returns `null` to JS and finishes later.
- Core VM changes, needed so parked code isn't inside a nested C eval loop: Io `forward` methods and `aBlock call(...)` are activated as ordinary frames (`IoState_iterative.c`). Side effects: recursion through either no longer uses the C stack, and a `yield` inside one no longer runs part of the body twice.
- Where switching still can't work (nested C eval loops), it raises an Io error instead of hanging.
- VM bugs fixed on the way, all present natively:
  - **Closures over method locals were broken.** A method's locals object went back to the reuse pool when the method returned, even if a block created there still had it as its scope; the next method call wiped it (`counter := method(n, block(n = n + 1; n))` failed). `IoObject_addingRef_` now marks a locals object when a reference to it is stored, and marked locals are not pooled. Cost: slot assignment about 2–3% slower in `bench/micro.io`; everything else within noise.
  - **`List_removeLast_` never removed anything** (unsigned index compared with -1), so `IoState_stopRetaining_` did nothing and every retained object lived forever.
  - **A message chain sent to an actor future was applied twice** (`Actor.io`).
- Bridge bugs fixed on the way:
  - Each JS Promise held an Io-side handle forever, so after about 1000 Promises every later `await` hung. Handles are released when the Promise settles.
  - A Future never released its Promise's JS handle; a temporary wrapper could release it early.
  - `aFuture then(...)`, `catch` and `finally` evaluated the rest of the statement a second time.
  - Calls from the JS event loop and Promise settlements left their objects on the main coroutine's retain stack.
- Tests: `SchedulerTimerTest.io` (3 new), `ClosureTest.io` (7 new), `browser/test/vm.test.mjs` (16 new).

See [Async.md](../../agents/wasm/subplans/Async.md) "Layer 3 as built".

**Milestone reached**: `A @work` returns a value in the browser; `wait(1)` doesn't freeze the page; a coroutine parked on `wait` wakes on time with no further evals.

---

### Phase 5: Compacting collector (optimization)

The current Baker treadmill collector fragments memory over time. A compacting collector would reduce memory usage for long-running browser sessions. Codebase is moderately ready (7/10). Not needed during WASM migration, but avoid making it harder (no new interior pointers, no new global caches).

**See [CompactingGC.md](../../agents/wasm/subplans/CompactingGC.md) for full design.**

---

### Phase 6: Distribution

- GitHub Releases carry `io_static.wasm`, `io_component.wasm`, `io_browser.wasm` and a browser kit — **done** (`.github/workflows/release.yml`).
- npm — see Phase 4h.

### Phase 7: WASI component model

- WASI 0.2 component (`make component`) — **done**; the full suite passes against it.
- WASI 0.3 native async — **blocked on toolchain**. See [WASI_ASYNC_PLAN.md](../../agents/WASI_ASYNC_PLAN.md) for the plan and the upgrade triggers to re-check.
- An Io-specific interface, so other components can call Io — **built** (`make embed`, `embed/`). See [Component.md](../../agents/wasm/subplans/Component.md). Io calling other components needs generated bindings per interface and has no plan yet.

---

## 3. Dependency Map

### Core (must compile for WASM)

| Library | External deps | WASM status |
|---------|--------------|-------------|
| basekit | `-lm` (math) | OK — wasi-libc provides math |
| garbagecollector | basekit only | OK — pure C |
| iovm | basekit, garbagecollector, parson | OK with stubs |
| parson | none (embedded) | OK |
| io2c | none (standalone) | Host-only tool |

### Dropped

| Component | Reason |
|-----------|--------|
| `addons/*` | All require dlopen or platform-specific libs |
| `libs/coroutine/` | Replaced by stackless frames |
| `DynLib` functionality | No dynamic loading in WASM |
| `AddonLoader.io` | Depends on DynLib |

### Replaced/Stubbed

| Component | Current | WASM approach |
|-----------|---------|---------------|
| `system()` | Spawns shell | Raise exception |
| `popen()` | Opens pipe to process | Raise exception |
| `getpid()` | Returns PID | Return 1 |
| `daemon()` | Daemonizes | Raise exception |
| `signal()` | Installs handler | No-op |
| `gettimeofday()` | Platform-specific | clock_gettime (WASI) |
| `usleep()` | Platform-specific | nanosleep (WASI) |
| `dlopen/dlsym` | Load .so/.dll | Return NULL |
| `uname()` | Platform detection | Return "wasm-wasi" |
| `sysctl/sysconf` | CPU detection | Return 1 |

---

## 4. Risk Assessment

### Highest risk: io2c bootstrap

The two-stage build (native io2c + cross-compiled WASM) is the most architecturally complex change. If CMake's cross-compilation support fights us, we may need a wrapper script or Makefile layer.

**Mitigation**: io2c is 94 lines of trivial C with zero dependencies. We can pre-generate IoVMInit.c and check it in as a fallback.

### Medium risk: WASI filesystem sandboxing

WASI's preopened directory model may surprise code that assumes free filesystem access. `getcwd`, `chdir`, absolute paths, and symlink resolution may behave differently.

**Mitigation**: Test early with wasmtime's `--dir` flag. Most Io code uses relative paths.

### Medium risk: Test suite coverage under WASM

Some tests may rely on features we stub out (system calls, process spawning). Need to identify and skip those.

**Mitigation**: Run test suite incrementally, track which tests need WASM-specific skips.

### Low risk: Math/NaN handling

WASM has IEEE 754 float semantics. The `USE_BUILTIN_NAN` flag already handles NaN portably.

### Low risk: Memory/performance

WASM's linear memory model with `memory.grow` is a good fit for Io's malloc-based allocation. No architectural changes needed for phase 1. Compaction (phase 2) can reclaim fragmented memory later.

---

## 5. Build Instructions (target state)

> Historical: this is the CMake flow the plan started with. The build that
> exists is the Makefile; see the README or `CLAUDE.md`.

```bash
# Install wasi-sdk
# https://github.com/WebAssembly/wasi-sdk/releases

# Stage 1: build native io2c
mkdir -p build-native && cd build-native
cmake .. && cmake --build . --target io2c
cd ..

# Stage 2: cross-compile for WASM
mkdir -p build-wasm && cd build-wasm
cmake .. -DCMAKE_TOOLCHAIN_FILE=../cmake/wasi-sdk.cmake \
         -DIO2C_EXECUTABLE=../build-native/_build/binaries/io2c
cmake --build .

# Run
wasmtime --dir=. _build/binaries/io.wasm -- -e '"hello" println'
wasmtime --dir=.. _build/binaries/io.wasm -- ../libs/iovm/tests/correctness/run.io
```

---

## 6. File Change Summary

### New files
- `cmake/wasi-sdk.cmake` — toolchain file
- `libs/iovm/source/IoWASI_stubs.c` — WASI-specific stubs (compiled only for WASM)

### Modified files
- `CMakeLists.txt` — skip SSE2, skip packaging for WASM
- `libs/CMakeLists.txt` — io2c bootstrap, static-only libs
- `libs/iovm/CMakeLists.txt` — io2c path, skip NAN check, static-only
- `libs/basekit/CMakeLists.txt` — skip `-ldl`, static-only
- `libs/garbagecollector/CMakeLists.txt` — static-only
- `libs/iovm/tools/CMakeLists.txt` — support external io2c path
- `tools/CMakeLists.txt` — skip `-ldl`, `-lcurses`, SANE_POPEN; WASM binary
- `libs/iovm/source/IoConfig.h` — add WASM platform detection
- `libs/iovm/source/IoSystem.c` — stub system/daemon/getpid/cpuCount
- `libs/iovm/source/IoFile.c` — stub popen
- `libs/iovm/source/IoState_debug.c` — skip signal handler
- `libs/basekit/source/DynLib.c` — WASM stubs

### Deleted (phase 3)
- `extras/win32vc10/` — Windows project files
- All `#ifdef WIN32` code paths
- All `#ifdef __SYMBIAN32__` code paths
- NSIS/DEB/RPM packaging logic
