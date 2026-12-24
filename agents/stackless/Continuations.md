# Continuations Implementation

## CRITICAL: NO C STACK MANIPULATION

**The entire purpose of this project is to remove C stack dependency.**

This means:
- **NO setjmp/longjmp** - not even for "error handling"
- **NO ucontext** - not even for "lightweight switching"
- **NO fibers** - not even for "performance"
- **NO assembly coroutine code** - this is what we're removing
- **NO Coro_switchTo_** - libcoroutine is deleted

The goal is portable, serializable, network-transmittable execution state.
All execution state must be in heap-allocated frames, not on the C stack.

**Error handling:** `IoState_error_` sets `errorRaised = 1` and returns
normally. Every CFunction that calls a helper which might raise an error
must check `IOSTATE->errorRaised` and return early. The eval loop checks
`errorRaised` after each CFunction returns and unwinds frames.

---

## VM Architecture

### Core Concept

One operation (SEND) + frame manipulation. Control flow primitives manipulate frames directly.

### Frame Structure

```c
typedef struct Frame {
    IoMessage *message;         // current message (instruction pointer)
    struct Frame *caller;       // return address (calling frame)
    IoObject *locals;           // context for slot lookup
    IoObject *target;           // current receiver
    IoObject *result;           // evaluation result
    IoObject *originalTarget;   // reset point for semicolon
    bool tailCall;              // if true, reuse frame instead of push
    bool isBlockBoundary;       // for return unwinding
    bool isLoopBoundary;        // for break/continue unwinding
} Frame;
```

### Sentinel Value

```c
#define SKIP_NORMAL_DISPATCH ((IoObject *)-1)
```

When a primitive returns this, it has already manipulated the frame directly.

### Two Primitive Styles

**Normal primitives** - receive evaluated args, return value:

```c
IO_METHOD(IoNumber, add) {
    double a = IoNumber_asDouble(self);
    double b = IoNumber_asDouble(args[0]);
    return IoNumber_new(state, a + b);
}
```

**Control flow primitives** - receive frame + unevaluated message, manipulate frame:

```c
IO_METHOD(IoTrue, ifTrue) {
    // Push frame to evaluate the argument
    Frame *argFrame = Frame_new();
    argFrame->message = IoMessage_argAt(m, 0);
    argFrame->locals = frame->locals;
    argFrame->target = frame->target;
    argFrame->caller = frame;

    state->currentFrame = argFrame;
    frame->message = IoMessage_next(m);

    return SKIP_NORMAL_DISPATCH;
}

IO_METHOD(IoFalse, ifTrue) {
    frame->result = self;
    frame->target = self;
    frame->message = IoMessage_next(m);
    return SKIP_NORMAL_DISPATCH;
}
```

### Minimal C Primitives Required

**Must be C (frame manipulation):**

| Primitive | Reason |
|-----------|--------|
| `ifTrue` on true | Conditional - push frame for branch |
| `ifTrue` on false | Conditional - skip branch |
| `ifFalse` on true | Conditional - skip branch |
| `ifFalse` on false | Conditional - push frame for branch |
| `while` | Loop with break/continue support |
| `for` | Loop with break/continue support |
| `loop` | Loop with break/continue support |
| `return` | Unwind to block boundary |
| `break` | Unwind to loop boundary, exit |
| `continue` | Unwind to loop boundary, restart |
| `try`/`catch` | Exception frame handling |

**Should be C (performance):**
- Number arithmetic (+, -, *, /, etc.)
- String operations
- List/Array operations
- Slot operations (setSlot, getSlot, etc.)

### Stop Status Handling

```c
typedef enum {
    STOP_NONE,
    STOP_RETURN,
    STOP_BREAK,
    STOP_CONTINUE
} StopStatus;
```

**return:** Unwind to `isBlockBoundary`, set result, continue after block.
**break:** Unwind to `isLoopBoundary`, exit loop entirely.
**continue:** Unwind to `isLoopBoundary`, restart loop iteration.

### Argument Evaluation

**Fast path (synchronous):**
- Literals (cached result)
- Simple slot lookup (single message, no args, non-activatable)

**Slow path (frame-based):**
- Complex expressions
- Method calls
- Message chains

```c
IoObject *Frame_evaluateArgSync(Frame *frame, IoMessage *m, int i) {
    IoMessage *argMsg = IoMessage_argAt(m, i);

    // Literal
    if (IoMessage_cachedResult(argMsg)) {
        return IoMessage_cachedResult(argMsg);
    }

    // Simple slot lookup
    if (!IoMessage_next(argMsg) && IoMessage_argCount(argMsg) == 0) {
        IoObject *slotValue = IoObject_getSlot_(frame->locals, IoMessage_name(argMsg));
        if (slotValue && !IoObject_isActivatable(slotValue)) {
            return slotValue;
        }
    }

    return NEEDS_FRAME_EVAL;
}
```

### Implementation Layers

```
+------------------------------------------+
|  Io Code                                 |
|  - if, forEach, map, select, etc.        |
+------------------------------------------+
|  Control Flow (C, frame manipulation)    |
|  - ifTrue/ifFalse, while, for, loop      |
|  - return, break, continue               |
+------------------------------------------+
|  Core Primitives (C, non-reentrant)      |
|  - Number, String, List, Map             |
+------------------------------------------+
|  VM (C)                                  |
|  - eval loop, frames, GC                 |
+------------------------------------------+
|  Platform Bindings (FFI)                 |
|  - JS for WASM, C libs for native        |
+------------------------------------------+
```

### Result

- **No re-entrancy** - primitives never call evaluator
- **Portable coroutines** - all state in frames (serializable)
- **Clean break/continue** - loops as C primitives
- **TCO** - recursive calls in tail position reuse frames
- **Minimal C** - ~300 lines eval loop + primitives

---

## Work Items

### Phase 1: Core VM - COMPLETE

- [x] Define new Frame structure (`IoEvalFrame.h`)
- [x] Implement eval loop (~800 lines in `IoState_iterative.c`)
- [x] Implement frame push/pop with pooling
- [x] Implement TCO detection (direct tail calls + through if branches)
- [x] Implement stop status handling for loops (break/continue)
- [x] Add GC marking for frame stack (`IoEvalFrame_mark`)

### Phase 2: Control Flow Primitives - COMPLETE

- [x] Implement `if` with lazy branch evaluation (frame state machine)
- [x] Implement `while` (loop with break/continue)
- [x] Implement `for` (loop with break/continue)
- [x] Implement `loop` (infinite loop with break)
- [x] `return`, `break`, `continue` work with existing stop status mechanism

**Note:** `IoMessage_locals_performOn_` redirects to the iterative eval loop
when `currentFrame` is set. All evaluation — including CFunction argument
evaluation and block activation — goes through the iterative path. A bootstrap-
only recursive fallback remains for VM initialization before the first eval
loop starts.

### Phase 3: Argument Evaluation - DEFERRED

Current approach: Let CFunctions handle their own argument evaluation.
Control flow primitives receive unevaluated messages.

Future work could pre-evaluate args in the loop for full iterative evaluation,
but this requires modifying all CFunctions. See "Future: Arg Pre-evaluation"
section below for the detailed design.

### Phase 4: Io Standard Library - COMPLETE

- [x] `if` works as C primitive (not needed in Io)
- [x] `forEach` on List: C primitive with iterative eval (frame state machine)
- [x] `map`, `select`: pure Io methods in `List_bootstrap.io` using `foreach` internally
- [x] `reverseForeach`, `foreachLine`, `foreachSlot`: iterative via `IoMessage_locals_performOn_` redirect
- [x] Test control flow constructs (21/21 tests pass including callcc, exceptions, coros)

**Note:** Original plan was to rewrite forEach as pure Io. Instead, forEach was
implemented as a C frame state machine (FRAME_STATE_FOREACH_*), which is better
because it avoids the overhead of Io-level loop management. map/select were
already Io-level methods from the start and work correctly through the iterative
path since forEach is iterative.

### Phase 5: Continuation API - COMPLETE

- [x] Design continuation capture API (`IoContinuation.h`)
- [x] Implement frame stack copy (`IoContinuation_copyFrameStack_`)
- [x] Implement `callcc` primitive with frame state machine
- [x] Implement `Continuation invoke` method (frame stack replacement)
- [x] Test continuation invoke (13/13 tests pass)
- [x] Add continuation introspection methods (`frameCount`, `frameStates`, `frameMessages`)
- [x] Implement serialization/deserialization (`asMap`/`fromMap`)

**Implementation Notes:**
- `Continuation` object type created with capture and invoke methods
- `callcc(block)` captures frame stack before evaluating block
- Frame captured in `CALLCC_EVAL_BLOCK` state so restoration continues correctly
- `cont invoke(value)` replaces frame stack, sets `continuationInvoked` flag
- Eval loop checks flag after CFunction returns, restarts with new frame stack
- No setjmp/longjmp needed - frame state machine handles unwinding

**Tail Call Optimization (TCO):**
Two mechanisms work together to keep frame stacks flat for recursive patterns:
1. **Direct TCO** (`IoState_activateBlockTCO_`): When a Block call is the last message
   in a block body frame (`frame->blockLocals && !next`), reuse the frame instead of
   pushing a new one. Handles `factorial(n-1, acc)` directly.
2. **TCO through if branches** (`IF_EVAL_BRANCH`): When `if()` is the last message in
   the chain, evaluate the selected branch in-place instead of pushing a child frame.
   This enables TCO for `if(n <= 0, acc, recurse(n-1, acc))`.
3. **savedCall preservation**: In-place if optimization saves `frame->call` in
   `frame->savedCall` before repurposing the frame. The RETURN handler checks both
   `frame->call` and `frame->savedCall` for Call stop status. This prevents the
   `relayStopStatus`/`?` operator from losing its RETURN status when TCO replaces
   `frame->call` after an in-place if optimization.
4. **Releasing the callers** (2026-12-16): reusing the frame does not keep a
   tail-recursive method at a constant size, and nothing does. The new Call's sender
   is the caller's locals, which hold the caller's Call, whose sender is the caller
   before: every caller can be reached from the method running, so every one is kept.
   Each Call records whether its sender made a tail call (`senderMadeTailCall`), and
   when the frame returns `IoState_releaseTailCallers_` returns those senders to the
   pools, since no frame of their own will. The tail call itself cuts the retain stack
   back to the frame's mark, which no program can see. Releasing callers at the tail
   call was built and taken out the same day; the Roadmap's parked entry "A long tail
   recursion keeps every caller alive" says why.

### Phase 6: Coroutine Replacement - COMPLETE

- [x] Implement coroutine as frame stack wrapper (IoCoroutineData with frameStack)
- [x] Implement save/restore state functions
- [x] Rewrite rawRun for frame-based operation
- [x] Rewrite rawReturnToParent for frame-based operation
- [x] Fix error handling without longjmp (helper functions return early)
- [x] REPL starts successfully!
- [x] Fix recursive/iterative evaluator mixing (added `state->inRecursiveEval` flag)
- [x] Make IoState_error_ lightweight (no coro swap from C stack)
- [x] Integrate Io-level exceptions with eval loop (Exception raise/pass)
- [x] Replace libcoroutine build dependency (deleted `libs/coroutine/`, cleaned CMakeLists)
- [x] Remove platform-specific assembly (all in deleted `libs/coroutine/`)
- [x] Test yield/resume (C tests: resume, yield, @@; CLI smoke tests all pass)
- [x] Test portable coroutines (21/21 C tests, 23/23 Io correctness test files pass)

**Error Safety (return-and-check pattern):**
On master, `IoState_error_` did a longjmp (never returned). On this branch it returns
normally after setting `errorRaised = 1`. Every C function that calls a helper which
might raise an error must check `IOSTATE->errorRaised` and return early. Fixed sites:
- `IOASSERT` macro: added `return IONIL(self)` after `IoState_error_`
- `IoObject_rawClonePrimitive`: must set `isActivatable` from proto (prevents stale flags on recycled markers)
- `IoList_checkIndex`: changed to return int (0=ok, 1=error), callers check
- `IoList_sortInPlaceBy`: check `errorRaised` after `blockArgAt_`
- `IoFile_assertOpen/assertWrite`: return IONIL on error, all callers check
- `IoDirectory` opendir: `return IONIL(self)` after error (3 sites)
- `IoObject_self` (thisContext): skip arg pre-evaluation (prevents `ifNil` body executing on non-nil)
- `IoMessage_assertArgCount_receiver_`: all callers check `errorRaised` after
- `IoSeq_mutable.c IO_ASSERT_NOT_SYMBOL`: macro checks `errorRaised` after
- `IoCFunction_activate`: return after type mismatch error
- All `listArgAt_`/`mapArgAt_`/`blockArgAt_` callers: check `errorRaised`
- Various: `IoSeq_asJSON`, `IoSeq_findAnyOf`, `IoSeq_translate`, `IoBlock_code_`, etc.
- Nested eval loops: clear `inRecursiveEval` on entry (for correct control flow path)

**IoState_error_ Made Lightweight:**
`IoState_error_` no longer calls `IoCoroutine_raiseError` -> `rawReturnToParent`.
Instead it creates the Exception inline and sets `errorRaised = 1`. The eval loop
handles all frame unwinding: (1) the ACTIVATE handler catches errors during CFunction
calls and pops the retain pool, (2) a top-of-loop generic handler catches errors from
other contexts (e.g., `forward` in LOOKUP_SLOT). After unwinding, the `frame=NULL`
handler takes over for coro switching / nested eval exit. This eliminates the SIGSEGV
that occurred when `rawReturnToParent` tried to unwind frames from deep inside a
CFunction's C call stack.

**Io-Level Exception Integration:**
Io-level exceptions now work via `rawSignalException` which sets `errorRaised = 1`,
bridging Io-level exceptions to the eval loop's error handling. `Exception raise` and
`Exception raiseFrom` use `raiseException` which calls `rawSignalException` on the
current coro when there's no parent to resume. The eval loop then unwinds frames just
like C-level errors. `try()` catches both C-level and Io-level exceptions.

**Critical Bug Fixed (recursive/iterative mixing):**
When CFunctions (like `doString`) call `IoMessage_locals_performOn_` (recursive evaluator)
while the iterative eval loop is running, control flow primitives (if, while, for, loop)
would see `state->currentFrame != NULL` and incorrectly try to use the iterative approach,
modifying the wrong frame. Fixed by adding `state->inRecursiveEval` flag that's set when
entering the recursive evaluator, allowing control flow primitives to use the correct path.

### Phase 7: GC-Managed Frames - COMPLETE

- [x] Phase 0: Mechanical rename (`frame->` -> `fd->` via FRAME_DATA macro)
- [x] Phase 1: IoEvalFrame as IoObject (`typedef IoObject IoEvalFrame`, data behind `IoObject_dataPointer`)
- [x] Phase 2: Performance recovery (IoObject-level frame pool, 256 entries)
- [x] Phase 3: Io-level frame introspection (expose frame chain to Io code)

**What changed:**
- `IoEvalFrame` is now `typedef IoObject IoEvalFrame` — frames are GC-managed
- `FRAME_DATA(frame)` dereferences `IoObject_dataPointer(frame)` (no longer identity cast)
- `pushFrame_` reuses pooled frames; `popFrame_` returns to pool (GC reclaims overflow)
- Continuations use grab-pointer capture (no deep copy); `copy` method for explicit snapshots
- `IoCoroutine_mark` simplified: single `IoObject_shouldMarkIfNonNull(frame)` marks entire chain
- `IoState_iterative_fast.c` excluded from build (dead code)
- 30/30 C tests, 239 Io tests (0 failures)
- Frame pool gives 6x speedup (23.85s -> 3.65s on 1M for-loop)
- Block activation retain pool bracketing fixes WeakLink GC regression
- IoList atInsert/removeAt errorRaised checks fix pre-existing test failures

**FRAME_DATA NULL safety:** Must check for NULL before calling `FRAME_DATA()` since it
dereferences a pointer. Pattern: `fd = frame ? FRAME_DATA(frame) : NULL;`

---

## Future: Arg Pre-evaluation

This is deferred Phase 3 work. The goal is to eliminate `IoMessage_locals_valueArgAt_`
re-entrancy by pre-evaluating CFunction arguments in the eval loop.

### Strategy

After slot lookup, if the slot is a CFunction (not a block/method):
1. Count arguments
2. Push frames to evaluate each argument
3. Store results in `frame->argValues`
4. Then call the CFunction

### Lazy vs Eager Arguments

Some methods need unevaluated arguments:
- `and(a, b)` - don't evaluate `b` if `a` is false
- `or(a, b)` - don't evaluate `b` if `a` is true
- Macro-style methods

**Solution**: Check if the CFunction has an "eager" tag. Default to eager.
Lazy methods (and/or/etc.) are marked specially.

### Implementation Sketch

**Modified LOOKUP_SLOT -> ACTIVATE transition:**
```c
case FRAME_STATE_LOOKUP_SLOT: {
    // ... existing slot lookup code ...

    if (slotValue) {
        frame->slotValue = slotValue;
        frame->slotContext = slotContext;

        // Check if we need to pre-evaluate arguments
        if (ISCFUNCTION(slotValue) && !IoCFunction_isLazy(slotValue)) {
            int argCount = IoMessage_argCount(frame->message);
            if (argCount > 0 && !state->inRecursiveEval) {
                // Set up argument evaluation
                frame->argCount = argCount;
                frame->argValues = io_calloc(argCount, sizeof(IoObject*));
                frame->currentArgIndex = 0;
                frame->state = FRAME_STATE_EVAL_ARGS;
                break;
            }
        }

        frame->state = FRAME_STATE_ACTIVATE;
    }
    // ...
}
```

**EVAL_ARGS state:**
```c
case FRAME_STATE_EVAL_ARGS: {
    if (frame->currentArgIndex >= frame->argCount) {
        // All arguments evaluated
        frame->state = FRAME_STATE_ACTIVATE;
        break;
    }

    IoMessage *argMsg = IoMessage_rawArgAt_(frame->message, frame->currentArgIndex);

    // Check for cached result (literal)
    if (IOMESSAGEDATA(argMsg)->cachedResult && !IOMESSAGEDATA(argMsg)->next) {
        frame->argValues[frame->currentArgIndex] = IOMESSAGEDATA(argMsg)->cachedResult;
        frame->currentArgIndex++;
        break;
    }

    // Push frame to evaluate argument
    IoEvalFrame *argFrame = IoState_pushFrame_(state);
    argFrame->message = argMsg;
    argFrame->target = frame->locals;
    argFrame->locals = frame->locals;
    argFrame->cachedTarget = frame->locals;
    argFrame->state = FRAME_STATE_START;

    // Result will be captured when argFrame returns
    break;
}
```

**Modified RETURN to capture arg results:**
```c
case FRAME_STATE_RETURN: {
    // ... existing code ...

    if (parent && parent->state == FRAME_STATE_EVAL_ARGS) {
        parent->argValues[parent->currentArgIndex] = result;
        parent->currentArgIndex++;
    }
    // ...
}
```

**Modified IoMessage_locals_valueArgAt_:**
```c
IoObject *IoMessage_locals_valueArgAt_(IoMessage *m, IoObject *locals, int n) {
    IoState *state = IOSTATE;

    // Check for pre-evaluated arguments
    if (state->currentFrame && state->currentFrame->argValues) {
        if (n < state->currentFrame->argCount) {
            IoObject *preEval = state->currentFrame->argValues[n];
            if (preEval) return preEval;
        }
    }

    // Fallback to recursive evaluation
    IoMessage *argMessage = IoMessage_rawArgAt_(m, n);
    return argMessage ? IoMessage_locals_performOn_(argMessage, locals, locals)
                      : state->ioNil;
}
```

### Files to Modify
- `IoState_iterative.c` - LOOKUP_SLOT, EVAL_ARGS, RETURN cases
- `IoMessage.c` - IoMessage_locals_valueArgAt_ and variants
- `IoCFunction.h/c` - Add isLazy flag (optional, for and/or)

---

## Future: Remove Recursive Fallbacks

After arg pre-evaluation is done:

1. Ensure all control flow works without fallback
2. Ensure doString/doMessage work without fallback
3. Ensure collection iteration works without fallback
4. Remove `inRecursiveEval` flag from IoState
5. Remove recursive code paths from control flow primitives
6. Remove `IoMessage_locals_performOn_` or keep only for legacy/bootstrap

### Remaining Re-entrancy to Audit

1. **Block activation from recursive context** - Blocks called via `IoBlock_activate`
   when not in iterative context still use recursive eval
2. **Dynamic method calls** - `perform`, `resend`, `super` may need conversion
3. **Bootstrap** - Initial loading of Io files uses recursive eval
   - This is acceptable since continuations aren't used during bootstrap

---

## Files

### Implementation
- `libs/iovm/source/IoEvalFrame.h` - Frame structure (IoObject typedef + IoEvalFrameData)
- `libs/iovm/source/IoEvalFrame.c` - Frame proto, tag, mark, free, reset, state names
- `libs/iovm/source/IoState_iterative.c` - Iterative eval loop with pooled push/pop
- `libs/iovm/source/IoObject_flow.c` - Control flow primitives (if, while, for, loop)
- `libs/iovm/source/IoContinuation.h` - Continuation object header
- `libs/iovm/source/IoContinuation.c` - Continuation capture (grab-pointer), invoke, copy, callcc, asMap/fromMap
- `libs/iovm/source/IoCoroutine.c` - Coroutine with simplified GC marking

### Tests
- `libs/iovm/tests/test_iterative_eval.c` - 30 tests for iterative evaluator (coro, TCO, continuations, ? operator, asMap)
- `libs/iovm/tests/debug_if.c` - Debug test for if primitive

## Performance Notes

**Frame pool recovery:** With GC-managed frames, the raw allocation path (IOCLONE per frame)
was 6x slower than the old C struct pool. Adding an IoObject-level pool (256 entries) in IoState
that reuses allocated-but-detached frames recovered the performance. Pooled frames are marked
by `IoCoroutine_mark` to prevent GC collection while parked.

**Future optimizations:**
- Inline caching for slot lookup
- Bytecode compilation
- JIT (if really needed)
