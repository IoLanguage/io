
// metadoc State copyright Steve Dekorte 2002, 2025
// metadoc State license BSD revised
// metadoc State category Core
/*metadoc State description
Iterative (non-recursive) message evaluation for Io.
This provides a C-stack-independent evaluator that enables
first-class continuations, serializable execution state,
and network-portable coroutines.
*/

/*cmetadoc State description
Iterative evaluator implementation. One giant switch in
IoState_evalLoop_ drives a state machine over a heap-allocated
IoEvalFrame chain (state->currentFrame). Every piece of evaluation
— message sends, argument pre-eval, block activation, special forms
like if/while/for/foreach, coroutine switches, continuation invoke —
is expressed as a frame state rather than a C recursion.

Frames are managed by IoState_pushFrame_ / IoState_popFrame_, which
use state->framePool for reuse. A popped frame's pointer fields are
cleared so the GC does not keep dead objects alive via pooled memory.
Errors unwind by walking the parent chain and popping frames until
either the chain is empty (coro boundary) or an isNestedEvalRoot
frame is hit, at which point control returns to the C caller that
entered the eval loop. Block activation is split into a full push
path (activateBlock_) and a tail-call-optimized reuse path
(activateBlockTCO_) so straightforward tail recursion stays flat.
*/

#include "IoState.h"
#include "IoMessage_opShuffle.h"
#include "IoEvalFrame.h"
#include "IoMessage.h"
#include "IoObject.h"
#include "IoBlock.h"
#include "IoCall.h"
#include "IoCFunction.h"
#include "IoNumber.h"
#include "IoCoroutine.h"
#include "IoProfiler.h"
#include "IoMap.h"
#include "IoList.h"
#include <stdio.h>
#include <string.h>

// Forward declarations
static void IoState_activateBlock_(IoState *state, IoEvalFrame *callerFrame);

// Loops: forget the previous iteration's temporaries ----------------------
//
// Every CFunction result stays on the current retain stack until the
// enclosing block returns (see the retain pool around CFunction calls), so
// a loop body that creates values adds to the stack on every iteration.
// A loop records the stack height when it starts and trims back to it at
// the start of each later iteration. Nothing the loop still needs is lost:
// its frame holds the last result, the collection and the body, and the
// GC marks frames. The trim is skipped if a retain pool mark sits above the
// recorded height (pools must nest) or the stack is a different one.

// Loop counters and indexes: IoState_numberWithDouble_ pushes a new Number
// onto the retain stack, but returns cached small integers without pushing.
// Once the number is stored in a slot, drop the retain only if the call
// pushed one; an unconditional pop removed someone else's entry (an outer
// retained object, or a retain pool mark) on every cached-integer iteration.
static void IoState_dropNumberRetain_(IoState *state, IoObject *number,
                                      int countBefore) {
    Stack *stack = state->currentIoStack;
    if (Stack_count(stack) == countBefore + 1 && Stack_top(stack) == number) {
        Stack_pop(stack);
    }
}

// A CFunction that switches coroutines (resume, yield, pause) leaves the
// retain pool pushed around it on the stack it switched away from: popping
// it from the new stack would corrupt that one, and nothing pops it when the
// old coroutine resumes. Such an orphaned mark threw every later pop on that
// stack off by one, and the entries above it were never released. Dissolve
// it instead: remove the mark but keep its entries, which then belong to the
// enclosing pool and are released with it. Only done when the mark is still
// the stack's top mark.
static void IoState_dissolveOrphanedPool_(IoState *state, Stack *stack,
                                          intptr_t mark) {
    if (!mark || stack->lastMark != mark) return;
    stack->lastMark = (intptr_t)(stack->items[mark]);
    // The slot becomes an ordinary entry, which the GC marks, so it must
    // hold an object; nil is permanent.
    stack->items[mark] = state->ioNil;
}

static int IoFrameState_startsLoop_(IoFrameState s) {
    return s == FRAME_STATE_WHILE_EVAL_CONDITION ||
           s == FRAME_STATE_LOOP_EVAL_BODY ||
           s == FRAME_STATE_FOR_EVAL_SETUP ||
           s == FRAME_STATE_FOR_EVAL_BODY ||
           s == FRAME_STATE_FOREACH_EVAL_BODY ||
           s == FRAME_STATE_SORT_STEP;
}

// Called wherever a primitive may have just put the current frame into a
// loop state, so a frame never trims to a height left over from an earlier
// loop it ran.
static void IoState_recordLoopStart_(IoState *state) {
    if (!state->currentFrame) return;
    IoEvalFrameData *lfd = FRAME_DATA(state->currentFrame);
    if (IoFrameState_startsLoop_(lfd->state)) {
        lfd->loopRetainTop = Stack_count(state->currentIoStack) + 1;
        lfd->loopRetainStack = state->currentIoStack;
    }
}

static void IoState_trimLoopRetains_(IoState *state, IoEvalFrameData *fd) {
    Stack *stack = state->currentIoStack;
    intptr_t base = fd->loopRetainTop - 1;

    if (!fd->loopRetainTop || fd->loopRetainStack != (void *)stack) return;
    if (stack->lastMark > base) return;
    if (Stack_count(stack) > base) {
        stack->top = stack->items + base;
    }
}
static void IoState_activateBlockTCO_(IoState *state, IoEvalFrame *blockFrame);

// ---- Recycling a method's locals and Call -------------------------------

/*cdoc State IoState_blockReachesCall_(state, block)
Whether the block's code can get at its own Call or its locals as
objects: it has a message named call, thisLocalContext or thisContext
anywhere in it, or one that runs code or finds a slot by a name made at
run time (doString, doMessage, doFile, doRelativeFile, perform,
performWithArgList, getSlot, getLocalSlot). Looked up once for a block
and kept in it; Block setMessage clears it. A message tree edited in
place after the block has been called is not looked at again.

A method that can't do any of these can't reach its caller's Call (`call
sender call`), which is what lets a tail call to it release the callers
before that one: see IoState_activateBlockTCO_.
*/
static int IoState_messageReachesCall_(IoState *state, IoMessage *m,
                                       IoSymbol **names, int nameCount) {
    while (m) {
        IoMessageData *md = IOMESSAGEDATA(m);
        int i;
        for (i = 0; i < nameCount; i++) {
            if (md->name == names[i]) return 1;
        }
        if (md->args) {
            LIST_FOREACH(md->args, j, arg,
                         if (IoState_messageReachesCall_(
                                 state, (IoMessage *)arg, names, nameCount)) {
                             return 1;
                         });
        }
        m = md->next;
    }
    return 0;
}

enum { IO_REACH_WORD_COUNT = 11 };

static void IoState_reachWords_(IoState *state, IoSymbol **names) {
    static const char *words[IO_REACH_WORD_COUNT] = {
        "call",    "thisLocalContext", "thisContext",        "doString",
        "doMessage", "doFile",         "doRelativeFile",     "perform",
        "performWithArgList",          "getSlot",            "getLocalSlot"};
    int i;
    for (i = 0; i < IO_REACH_WORD_COUNT; i++) {
        names[i] = IoState_symbolWithCString_(state, words[i]);
    }
}

static int IoState_blockReachesCall_(IoState *state, IoBlock *block) {
    IoBlockData *bd = (IoBlockData *)IoObject_dataPointer(block);

    if (!bd->reachesCall) {
        IoSymbol *names[IO_REACH_WORD_COUNT];
        IoState_reachWords_(state, names);
        bd->reachesCall = IoState_messageReachesCall_(state, bd->message, names,
                                                      IO_REACH_WORD_COUNT)
                              ? 2
                              : 1;
    }
    return bd->reachesCall == 2;
}

/*cdoc State IoState_argsReachCall_(state, m)
The same question for the arguments of one message, which are evaluated
in the locals of the method the message is in. Kept in the message.
*/
static int IoState_argsReachCall_(IoState *state, IoMessage *m) {
    IoMessageData *md = IOMESSAGEDATA(m);

    if (!md->argsReachCall) {
        IoSymbol *names[IO_REACH_WORD_COUNT];
        int found = 0;
        IoState_reachWords_(state, names);
        if (md->args) {
            LIST_FOREACH(md->args, j, arg,
                         if (!found && IoState_messageReachesCall_(
                                           state, (IoMessage *)arg, names,
                                           IO_REACH_WORD_COUNT)) {
                             found = 1;
                         });
        }
        md->argsReachCall = found ? 2 : 1;
    }
    return md->argsReachCall == 2;
}

//
// A method's locals object and its Call go back to a pool when the method
// is finished, for the next activation to use, unless something kept a
// reference to one of them (IoObject_addingRef_ sets localsEscaped on
// both kinds).
//
// A method that made a tail call is finished too, but its locals are the
// `call sender` of the method it called, which may still evaluate
// arguments in them. So they are released later, by
// IoState_releaseTailCallers_: at the next tail call in the same frame,
// or when the frame returns.

static void IoState_poolLocals_(IoState *state, IoObject *locals) {
    // Locals whose proto list the method changed (thisLocalContext
    // prependProto and the like) are not reused: the next method to get
    // them would inherit from that proto.
    if (IoObject_protos(locals)[0] == state->localsProto &&
        IoObject_protos(locals)[1] == NULL &&
        state->blockLocalsPoolSize < BLOCK_LOCALS_POOL_MAX) {
        state->blockLocalsPool[state->blockLocalsPoolSize++] = locals;
    }
}

static void IoState_poolCall_(IoState *state, IoObject *call) {
    if (state->callPoolSize < CALL_POOL_MAX) {
        // Clear pointer fields for GC safety (pooled objects are marked,
        // so stale pointers would keep dead objects alive)
        IoCallData *cd = (IoCallData *)IoObject_dataPointer(call);
        cd->sender = state->ioNil;
        cd->target = state->ioNil;
        cd->message = state->ioNil;
        cd->slotContext = state->ioNil;
        cd->activated = state->ioNil;
        cd->coroutine = state->ioNil;
        cd->senderMadeTailCall = 0;
        state->callPool[state->callPoolSize++] = call;
    }
}

/*cdoc State IoState_releaseTailCallers_(state, sender, madeTailCall, keepA, keepB, keepC)
sender and *madeTailCall are a Call's sender and its senderMadeTailCall
flag. While the sender is the locals of a method that made a tail call,
returns those locals and their Call to the pools and moves on to that
Call's own sender. Stops at the first sender that is a method still
waiting for a result, or one that something kept a reference to (its
locals or its Call escaped, or it is one of the keep arguments).
Returns the sender it stopped at and leaves its flag in *madeTailCall;
the caller stores both in the Call it started from, or drops that Call.

This is what keeps a tail-recursive method at a constant size. Each
tail call's Call has the caller's locals as its sender, those locals
hold their own Call in their `call` slot, and that Call has the caller
before as its sender, so without this every activation of the loop
stayed reachable from the newest one.
*/
static IoObject *IoState_releaseTailCallers_(IoState *state, IoObject *sender,
                                             int *madeTailCall,
                                             IoObject *keepA, IoObject *keepB,
                                             IoObject *keepC) {
    while (*madeTailCall) {
        IoObject *locals = sender;
        IoObject *call;
        IoCallData *cd;

        if (!locals || !IoObject_isLocals(locals) ||
            IoObject_localsEscaped(locals) || locals == keepA ||
            locals == keepB || locals == keepC) {
            break;
        }
        // The method may have put something else in its `call` slot
        call = (IoObject *)PHash_at_(IoObject_slots(locals), state->callSymbol);
        if (!call || !IoObject_isCall(call) || IoObject_localsEscaped(call) ||
            call == keepA || call == keepB || call == keepC) {
            break;
        }
        cd = (IoCallData *)IoObject_dataPointer(call);
        sender = cd->sender;
        *madeTailCall = cd->senderMadeTailCall;
        IoState_poolLocals_(state, locals);
        IoState_poolCall_(state, call);
    }
    return sender;
}

/*cdoc State IoState_keepSenders_(state, sender, madeTailCall)
A Call is being kept past the end of its method (a reference to it or
to the method's locals was stored). Its sender must then stay as it is
too: a stored Call is used to evaluate its arguments later, in the
sender's locals. Marks the sender's locals as escaped, and goes on
through senders that made tail calls, which no frame will return for.
A sender that is still waiting passes this on when it returns itself.
*/
static void IoState_keepSenders_(IoState *state, IoObject *sender,
                                 int madeTailCall) {
    for (;;) {
        IoObject *call;
        IoCallData *cd;

        if (!sender || !IoObject_isLocals(sender)) return;
        IoObject_localsEscaped_(sender, 1);
        if (!madeTailCall) return;
        call = (IoObject *)PHash_at_(IoObject_slots(sender), state->callSymbol);
        if (!call || !IoObject_isCall(call)) return;
        cd = (IoCallData *)IoObject_dataPointer(call);
        sender = cd->sender;
        madeTailCall = cd->senderMadeTailCall;
    }
}

/*cdoc State IoState_finishActivation_(state, fd, result, canPool)
The method whose frame this is has ended, with result (NULL when an
error is unwinding it). Returns its locals and Call to the pools, and
those of the methods whose tail calls led to it, unless something kept
them; then makes sure whatever was kept keeps its senders. With canPool
0 (an error is unwinding the frame) nothing is returned to a pool, and
only the second part is done.
*/
static void IoState_finishActivation_(IoState *state, IoEvalFrameData *fd,
                                      IoObject *result, int canPool) {
    IoObject *locals = fd->blockLocals;
    IoObject *call = (IoObject *)fd->call;
    IoObject *sender = NULL;
    int madeTailCall = 0;
    int localsKept;
    int callKept;

    if (!locals && !call) return;

    // Kept: a block created in the method has the locals as its scope, a
    // coroutine as its runLocals, a slot or a list holds them, or they
    // are the method's result. Recycling them then would wipe slots that
    // are still in use. A Call is kept on the same terms (`self saved :=
    // call`, `call` passed as an argument), and when the locals are,
    // since their `call` slot refers to it.
    localsKept = !canPool || (locals && (IoObject_localsEscaped(locals) ||
                                         result == locals));
    callKept = localsKept || (call && (IoObject_localsEscaped(call) ||
                                       result == call));

    if (call) {
        IoCallData *cd = (IoCallData *)IoObject_dataPointer(call);
        sender = cd->sender;
        madeTailCall = cd->senderMadeTailCall;
    }

    if (locals && !localsKept) {
        IoState_poolLocals_(state, locals);
    }

    if (call && !callKept) {
        IoState_poolCall_(state, call);
        sender = IoState_releaseTailCallers_(state, sender, &madeTailCall,
                                             result, NULL, NULL);
        // Stopped at a tail caller that something kept: its senders stay
        if (madeTailCall) {
            IoState_keepSenders_(state, sender, madeTailCall);
        }
    } else if (call && (IoObject_localsEscaped(call) ||
                        (locals && IoObject_localsEscaped(locals)) ||
                        result == call || result == locals)) {
        IoState_keepSenders_(state, sender, madeTailCall);
    }
}


// Debug: Validate that a frame's message field is a Message.
// This should be called after every frame setup where message is assigned.
#define VALIDATE_FRAME(f, location) do { \
    IoEvalFrameData *_vfd = FRAME_DATA(f); \
    if (_vfd->message && !ISMESSAGE(_vfd->message)) { \
        fprintf(stderr, "FRAME VALIDATION FAILED at %s\n", location); \
        fprintf(stderr, "  frame=%p, message=%p (tag=%s), target=%p, locals=%p\n", \
                (void*)(f), (void*)_vfd->message, \
                IoObject_tag((IoObject*)_vfd->message) ? IoObject_tag((IoObject*)_vfd->message)->name : "NULL", \
                (void*)_vfd->target, (void*)_vfd->locals); \
        fprintf(stderr, "  parent=%p, state=%d\n", (void*)_vfd->parent, _vfd->state); \
        fflush(stderr); \
        abort(); \
    } \
} while(0)

/*cdoc State IoState_preEvalArgAt_(self, msg, n)
Fast-path lookup for a pre-evaluated argument on the current frame.
Called from the inline IoMessage_locals_quickValueArgAt_ so a CFunction
that asks for its n-th argument can skip recursive evaluation when the
eval loop has already stashed the value in fd->argValues. Lives in
this translation unit (not the header) to keep IoEvalFrame.h out of
IoState_inline.h's include chain and avoid cycles.
*/
IoObject *IoState_preEvalArgAt_(IoState *self, IoMessage *msg, int n) {
    IoEvalFrame *frame = self->currentFrame;
    if (!frame) return NULL;
    IoEvalFrameData *fd = FRAME_DATA(frame);
    if (
        fd->argValues &&
        msg == fd->message &&
        n < fd->argCount &&
        fd->argValues[n] != NULL) {
        return fd->argValues[n];
    }
    return NULL;
}

/*cdoc State IoState_isInNoSliceMethod(state)
True if a method marked with Block setNoSlice is running in the current
coroutine: one of its frames is an activation of such a method. A host
that parks coroutines when a time slice runs out asks this first, and
looks again a few steps later if the answer is yes. Each coroutine has a
frame chain of its own, so a marked method that another coroutine is
parked in does not count.
*/
int IoState_isInNoSliceMethod(IoState *state) {
    IoEvalFrame *f = state->currentFrame;
    while (f) {
        IoEvalFrameData *fd = FRAME_DATA(f);
        if (fd->call) {
            IoObject *activated =
                ((IoCallData *)IoObject_dataPointer(fd->call))->activated;
            if (activated && ISBLOCK(activated) &&
                IoBlock_rawNoSlice((IoBlock *)activated)) {
                return 1;
            }
        }
        f = fd->parent;
    }
    return 0;
}

// ---- Profiler ----
//
// Time is charged to methods (Blocks), by what the eval loop is doing:
// each time a method is called, returns or tail-calls another, and each
// time the coroutine changes, the time since the last such moment goes to
// the method whose code was running. That is a method's self time; it
// includes the primitives the method called, which are counted and not
// timed. A frame adds up what it and the methods it called were charged,
// which gives the total time when it returns.

// The block activation `from` belongs to: the nearest frame at or above it
// that is a method's own.
static IoEvalFrame *IoState_profilerOwner_(IoEvalFrame *from) {
    IoEvalFrame *f = from;
    while (f) {
        IoEvalFrameData *fd = FRAME_DATA(f);
        if (fd->call && fd->blockLocals) return f;
        f = fd->parent;
    }
    return NULL;
}

static IoBlockData *IoState_profilerBlockOf_(IoEvalFrame *owner) {
    IoObject *activated;
    if (!owner) return NULL;
    activated = ((IoCallData *)IoObject_dataPointer(FRAME_DATA(owner)->call))->activated;
    if (!activated || !ISBLOCK(activated)) return NULL;
    return (IoBlockData *)IoObject_dataPointer(activated);
}

/*cdoc State IoState_profilerCharge_(state, fromFrame)
Charges the time and the eval loop steps since the last charge to the
method whose code fromFrame is running, or to "outside any method".
*/
void IoState_profilerCharge_(IoState *state, IoObject *fromFrame) {
    double now = IoProfiler_now();
    double dt = now - state->profilerLastTime;
    unsigned long long ds = state->profilerSteps - state->profilerLastSteps;
    IoEvalFrame *owner = IoState_profilerOwner_((IoEvalFrame *)fromFrame);
    IoBlockData *bd = IoState_profilerBlockOf_(owner);

    state->profilerLastTime = now;
    state->profilerLastSteps = state->profilerSteps;
    // Between two readings of the clock lies the work and, in two parts,
    // about one reading. Left in, it would be most of what a small method
    // is charged.
    dt -= state->profilerClockCost;
    // A collection runs when some allocation tips it over, and takes far
    // longer than the method that made that allocation. It is reported on
    // its own.
    {
        double collected = Collector_collectSeconds(state->collector) -
                           state->profilerLastCollect;
        if (collected > 0) {
            state->profilerLastCollect += collected;
            state->profilerCollectTime += collected;
            dt -= collected;
        }
    }
    if (dt < 0) dt = 0;
    state->profilerCharges++;

    if (bd) {
        bd->profSelfTime += dt;
        bd->profSteps += ds;
        FRAME_DATA(owner)->profAccum += dt;
    } else {
        state->profilerTopTime += dt;
        state->profilerTopSteps += ds;
    }
}

/*cdoc State IoState_profilerSkip_(state)
Sets aside the time since the last charge instead of charging it to a
method: the program was asleep, or the host was running its own code
between two entries into the eval loop.
*/
void IoState_profilerSkip_(IoState *state) {
    double now = IoProfiler_now();
    double dt = now - state->profilerLastTime;
    if (dt > 0) state->profilerIdleTime += dt;
    state->profilerLastTime = now;
    state->profilerLastCollect = Collector_collectSeconds(state->collector);
}

// A method is about to be called from callerFrame, by the name in m
static void IoState_profilerEnter_(IoState *state, IoEvalFrame *callerFrame,
                                   IoBlock *block, IoMessage *m) {
    IoBlockData *bd = (IoBlockData *)IoObject_dataPointer(block);
    IoState_profilerCharge_(state, callerFrame);
    bd->profCalls++;
    if (m) bd->profName = IoMessage_name(m);
}

// The block running in this frame is done with it: it returns, or
// tail-calls another block that takes the frame over
static void IoState_profilerLeave_(IoState *state, IoEvalFrame *frame) {
    IoEvalFrameData *fd = FRAME_DATA(frame);
    IoBlockData *bd = IoState_profilerBlockOf_(frame);
    (void)state;
    if (bd) bd->profTotalTime += fd->profAccum - fd->profBlockStart;
    fd->profBlockStart = fd->profAccum;
}

/*cdoc State IoState_pushFrame_(state)
Pushes a new IoEvalFrame onto state->currentFrame. Reuses pooled
frames when available (their pointer fields were nulled on pop for
GC safety) and falls back to IoEvalFrame_newWithState otherwise.
Only fields that are actually read before assignment are reset —
the controlFlow union is left uninitialized and stamped later by
whichever control-flow primitive owns the state. Raises a stack
overflow error if frameDepth crosses state->maxFrameDepth.
*/
IoEvalFrame *IoState_pushFrame_(IoState *state) {
    IoEvalFrame *frame;
    IoEvalFrameData *fd;

    if (state->framePoolCount > 0) {
        // Reuse a pooled frame (already a valid collector object)
        // Pointer fields were cleared on pool return (GC safety).
        // Only initialize the fields we actually use.
        frame = state->framePool[--state->framePoolCount];
        fd = FRAME_DATA(frame);
    } else {
        frame = IoEvalFrame_newWithState(state);
        fd = FRAME_DATA(frame);
    }

    // Selective initialization: set only the fields that matter.
    // The controlFlow union is left uninitialized — it's set by
    // control flow primitives before use.
    fd->message = NULL;
    fd->target = NULL;
    fd->locals = NULL;
    fd->cachedTarget = NULL;
    fd->parent = NULL;
    fd->state = FRAME_STATE_START;
    fd->argCount = 0;
    fd->currentArgIndex = 0;
    fd->argValues = NULL;
    // inlineArgs left uninitialized — set when used
    fd->result = NULL;
    fd->slotValue = NULL;
    fd->slotContext = NULL;
    fd->call = NULL;
    fd->savedCall = NULL;
    fd->blockLocals = NULL;
    fd->passStops = 0;
    fd->isNestedEvalRoot = 0;
    fd->retainPoolMark = 0;
    fd->profAccum = 0;
    fd->profBlockStart = 0;
    fd->loopRetainTop = 0;
    fd->loopRetainStack = NULL;

    fd->parent = state->currentFrame;
    state->currentFrame = frame;
    state->frameDepth++;

    if (state->frameDepth > state->maxFrameDepth) {
        IoState_error_(state, NULL, "Stack overflow: frame depth exceeded %d",
                      state->maxFrameDepth);
    }

    return frame;
}

/*cdoc State IoState_popFrame_(state)
Pops the current frame and returns it to state->framePool (up to
FRAME_POOL_SIZE); overflow frames fall to regular GC. Frees the
heap-allocated argValues buffer unless it was the inline 4-slot
buffer. All pointer fields and the state enum are zeroed so pooled
frames don't carry stale GC roots — otherwise objects kept alive by
a dead pooled frame would never be collected (WeakLink behavior
regression). The controlFlow union is not memset; resetting the
state enum is enough to keep IoEvalFrame_mark from walking its
contents.
*/
void IoState_popFrame_(IoState *state) {
    IoEvalFrame *frame = state->currentFrame;
    if (frame) {
        IoEvalFrameData *fd = FRAME_DATA(frame);
        state->currentFrame = fd->parent;
        state->frameDepth--;

        // A frame unwound by an error while its lexicalDo code was still
        // running: take the borrowed proto off here instead.
        if (fd->state == FRAME_STATE_DO_WAIT &&
            fd->controlFlow.doInfo.removeProtoAfter) {
            IoObject_rawRemoveProto_(fd->controlFlow.doInfo.evalTarget,
                                     fd->controlFlow.doInfo.removeProtoAfter);
            fd->controlFlow.doInfo.removeProtoAfter = NULL;
        }

        // Free heap-allocated argValues (not inline buffer)
        if (fd->argValues && fd->argValues != fd->inlineArgs) {
            io_free(fd->argValues);
        }
        fd->argValues = NULL;

        // Clear only pointer fields so pooled frames don't hold stale
        // GC references. Without this, GC marking of pooled frames keeps
        // dead objects alive (e.g. WeakLink targets that should be collected).
        fd->message = NULL;
        fd->target = NULL;
        fd->locals = NULL;
        fd->cachedTarget = NULL;
        fd->parent = NULL;
        fd->inlineArgs[0] = NULL;
        fd->inlineArgs[1] = NULL;
        fd->inlineArgs[2] = NULL;
        fd->inlineArgs[3] = NULL;
        fd->result = NULL;
        fd->slotValue = NULL;
        fd->slotContext = NULL;
        fd->call = NULL;
        fd->savedCall = NULL;
        fd->blockLocals = NULL;
        // Reset state so GC mark function won't walk stale controlFlow pointers.
        // This is cheaper than memset of the ~80-byte controlFlow union.
        fd->state = FRAME_STATE_START;

        // Return to pool if space available
        if (state->framePoolCount < FRAME_POOL_SIZE) {
            state->framePool[state->framePoolCount++] = frame;
        }
        // else: frame stays in collector, GC reclaims when unreferenced
    }
}

/*cdoc State IoState_startExceptionHandler_(state)
Called when an error has popped every frame of the current coroutine.
Unless something is set to receive the exception (a try, or a C caller
that looks at it), the coroutine's last act is to send itself
handleException(e), which by default prints the exception and its
stack. That runs as an ordinary frame of the dying coroutine, so it
can wait or yield like any other code. A coroutine whose
handleException slot is nil is left to end with nothing run.

If handleException raises, the coroutine is back here with that
exception, and the one thing left to try is printing it. If that
raises as well, the coroutine ends.

Before this, an exception that ended a coroutine started with coroDo,
coroDoLater or run was stored in its exception slot and nothing said
so.
*/
static void IoState_startExceptionHandler_(IoState *state) {
    IoCoroutine *coro = state->currentCoroutine;
    IoCoroutineData *cd;
    IoObject *e, *handler;
    IoSymbol *name;
    IoMessage *m;
    IoObject *target;

    // The main coroutine's exception is printed where the loop exits
    if (!coro || coro == state->mainCoroutine) return;
    cd = (IoCoroutineData *)IoObject_dataPointer(coro);
    if (cd->handlingException >= 2) return;

    e = IoCoroutine_rawException(coro);
    if (!e || e == state->ioNil) return;

    if (cd->handlingException == 0) {
        name = IoState_symbolWithCString_(state, "handleException");
        handler = IoObject_rawGetSlot_(coro, name);
        if (!handler || handler == state->ioNil) return;
        m = IoMessage_newWithName_andCachedArg_(state, name, e);
        target = coro;
    } else {
        name = IoState_symbolWithCString_(state, "showStack");
        if (!IoObject_rawGetSlot_(e, name)) return;
        m = IoMessage_newWithName_(state, name);
        target = e;
    }
    cd->handlingException++;

    {
        IoEvalFrame *frame = IoState_pushFrame_(state);
        IoEvalFrameData *fd = FRAME_DATA(frame);
        fd->message = m;
        fd->target = target;
        fd->locals = target;
        fd->cachedTarget = target;
        fd->state = FRAME_STATE_START;
    }
}

/*cdoc State IoState_unwindFramesForError_(state)
Error-unwinding walker. Pops frames (and any retain-pool marks they
carry) until either the chain is empty or a frame with
isNestedEvalRoot is found. A nested eval root marks a boundary
installed by IoMessage_locals_performOn_iterative; crossing it would
corrupt the outer loop's frame pointers, especially across coroutine
switches. Returns 1 when the boundary was hit (errorRaised is re-set
so the C caller propagates the error); returns 0 when the whole
stack was popped, which lets the caller fall through to the
frame=NULL handler for coro-switch or process exit.
*/
static int IoState_unwindFramesForError_(IoState *state) {
    // A CFunction can both set needsControlFlowHandling and raise an error
    // (doString of source that fails to compile did). The frames it
    // arranged are popped here, so its claim is void. Left set, the flag
    // made the next CFunction to run, in whichever coroutine carried on,
    // run twice.
    state->needsControlFlowHandling = 0;

    while (state->currentFrame) {
        IoEvalFrameData *ufd = FRAME_DATA(state->currentFrame);
        int isRoot = ufd->isNestedEvalRoot;
        // Nothing is recycled on this path, but a Call or locals that
        // something kept must still keep its senders
        IoState_finishActivation_(state, ufd, NULL, 0);
        if (ufd->retainPoolMark) {
            IoState_popRetainPool(state);
        }
        IoState_popFrame_(state);
        if (isRoot) {
            // Hit a nested eval boundary. Re-set errorRaised so the
            // C caller (IoMessage_locals_performOn_iterative) propagates
            // the error to the outer eval loop.
            state->errorRaised = 1;
            return 1;
        }
    }
    IoState_startExceptionHandler_(state);
    return 0;  // All frames popped
}

/*cdoc State IoState_evalLoop_(state)
The one and only iterative evaluator. Runs a state-machine switch
over IoEvalFrame states until the frame chain empties or a nested
eval boundary returns control to its C caller. Coroutine switching
is not a C-stack operation in this design: the loop keeps running
and only the current frame chain changes (via IoCoroutine_saveState_
/ restoreState_), so every coro runs on the same C stack.

Empty-frame handling chooses one of: parent coroutine resumption
(CORO_WAIT_CHILD / CORO_YIELDED), nested-eval return, or exit.
Error handling defers to IoState_unwindFramesForError_, which
respects isNestedEvalRoot. Continuation invoke sets
state->continuationInvoked and installs a replacement frame chain;
the loop's top-of-iteration re-read of state->currentFrame picks
that up transparently.

Compile with DEBUG_EVAL_LOOP for per-iteration tracing.
*/
IoObject *IoState_evalLoop_(IoState *state) {
    IoEvalFrame *frame;
    IoEvalFrameData *fd;
    IoObject *result = state->ioNil;

#ifdef DEBUG_EVAL_LOOP
    static int loopIter = 0;
#endif

    while (1) {
        frame = state->currentFrame;
        fd = frame ? FRAME_DATA(frame) : NULL;

        // Check if System exit was called
        if (state->shouldExit) {
            while (state->currentFrame) IoState_popFrame_(state);
            return result;
        }

#ifdef DEBUG_EVAL_LOOP
        loopIter++;
        // Always print to trace coro issues
        fprintf(stderr, "evalLoop iter %d: frame=%p, coro=%p, msg=%s, state=%d, nestedDepth=%d\n",
                loopIter, (void*)frame, (void*)state->currentCoroutine,
                (frame && fd->message) ? CSTRING(IoMessage_name(fd->message)) : "NULL",
                frame ? fd->state : -1,
                state->nestedEvalDepth);
        fflush(stderr);
#endif

        // Check if current coroutine's frame stack is empty
        if (!frame) {
#ifdef DEBUG_EVAL_LOOP
            fprintf(stderr, "evalLoop: frame=NULL, coro=%p, nestedDepth=%d, result=%p\n",
                    (void*)state->currentCoroutine, state->nestedEvalDepth, (void*)result);
            fflush(stderr);
#endif

            IoCoroutine *current = state->currentCoroutine;
            IoCoroutine *parent = IoCoroutine_rawParentCoroutine(current);

            // An empty frame stack means this coroutine's body ran to
            // completion. Mark it so the scheduler (Coroutine pause/yield)
            // can drop stale run-queue entries instead of restarting it.
            ((IoCoroutineData *)IoObject_dataPointer(current))->hasFinished = 1;

            // Where control goes now. Two coroutines can be expecting it:
            //
            // - One that ran this one (`run`, which `try` uses) and is
            //   parked in that call until this one ends.
            // - One that switched to this one (`resume`, which `yield` and
            //   `pause` use) and is still parked in that call. Its `resume`
            //   answers nil, which tells it that nothing has resumed it:
            //   the coroutine it switched to has only finished. `yield` and
            //   `pause` then go on to the next coroutine on the run queue.
            //
            // The coroutine that first started this one is not one of them
            // unless it is also one of these. It may be parked somewhere
            // else by now: on the run queue after a `yield`, in a `wait`,
            // in a `try` whose body is waiting. Handing it control there
            // made its `try` return before the body had finished (losing
            // the body's exception), and left its run-queue entry behind
            // to resume it once more at some later wait.
            //
            // A coroutine that C code started with an eval loop of its own
            // (the main coroutine, the one a script runs in, a host's
            // scheduler) is not handed back to whoever switched to it
            // last: its loop returns to that C code, further down. A
            // coroutine with no parent is treated the same way, since Io
            // code gives every coroutine it starts a parent.
            {
                IoCoroutineData *cd = (IoCoroutineData *)IoObject_dataPointer(current);
                IoCoroutine *resumer = cd->resumedBy;
                IoCoroutine *resumedAs = cd->resumedAs;
                IoCoroutine *to = NULL;
                int byResume = 0;

                cd->resumedBy = NULL;
                cd->resumedAs = NULL;

                if (parent && ISCOROUTINE(parent) && parent != current) {
                    IoEvalFrame *pf = ((IoCoroutineData *)IoObject_dataPointer(parent))->frameStack;
                    if (pf && FRAME_DATA(pf)->state == FRAME_STATE_CORO_WAIT_CHILD &&
                        FRAME_DATA(pf)->controlFlow.coroInfo.childCoroutine == (IoObject *)current) {
                        to = parent;
                        // Whoever switched to this one was switching to the
                        // chain of coroutines it is the end of. The parent
                        // is the end of that chain now.
                        if (resumer) {
                            IoCoroutineData *pd = (IoCoroutineData *)IoObject_dataPointer(parent);
                            pd->resumedBy = resumer;
                            pd->resumedAs = resumedAs;
                        }
                    }
                }

                if (!to && !cd->ownsEvalLoop && current != state->mainCoroutine &&
                    parent && ISCOROUTINE(parent) &&
                    resumer && ISCOROUTINE(resumer) && resumer != current) {
                    IoCoroutineData *rd = (IoCoroutineData *)IoObject_dataPointer(resumer);
                    IoEvalFrame *rf = rd->frameStack;
                    if (!rd->hasFinished && rf &&
                        FRAME_DATA(rf)->state == FRAME_STATE_CORO_YIELDED &&
                        FRAME_DATA(rf)->controlFlow.coroInfo.childCoroutine == (IoObject *)resumedAs) {
                        to = resumer;
                        byResume = 1;
                    }
                }

                if (to) {
                    IoCoroutine_rawSetResult_(current, result);
                    IoCoroutine_saveState_(current, state);

                    IoCoroutine_restoreState_(to, state);
                    IoState_setCurrentCoroutine_(state, to);

                    frame = state->currentFrame;
                    fd = FRAME_DATA(frame);
                    fd->result = byResume ? state->ioNil : result;
                    fd->state = FRAME_STATE_CONTINUE_CHAIN;
                    continue;
                }
            }

            // Neither is there. What follows is the older rule, kept for
            // what those two don't cover (a host that switched coroutines
            // itself, a coroutine resumed out of a `run` it was parked
            // in): the nearest coroutine up the parentCoroutine chain that
            // is parked in a `run` or a `resume`.

            // Walk up past dead ancestors (no saved frames). A coroutine
            // can finish after its parent already finished — e.g. scheduler
            // timer wakeups resume coros whose starting coro is long dead —
            // leaving dead links in the parentCoroutine chain. Resume the
            // nearest ancestor that still has frames to run.
            while (parent && ISCOROUTINE(parent) &&
                   ((IoCoroutineData *)IoObject_dataPointer(parent))->frameStack == NULL) {
                parent = IoCoroutine_rawParentCoroutine(parent);
            }

            // Check if this is a child coro started via coro swap that has
            // finished. The parent's saved frameStack will have a
            // CORO_WAIT_CHILD or CORO_YIELDED frame. We must check
            // this BEFORE the nestedEvalDepth check, because a coro swap
            // child can finish within a nested eval loop.
            if (parent && ISCOROUTINE(parent)) {
                IoEvalFrame *parentTopFrame = ((IoCoroutineData *)IoObject_dataPointer(parent))->frameStack;
                if (parentTopFrame) {
                IoEvalFrameData *parentTopFd = FRAME_DATA(parentTopFrame);
                if (parentTopFd->state == FRAME_STATE_CORO_WAIT_CHILD ||
                    parentTopFd->state == FRAME_STATE_CORO_YIELDED) {
#ifdef DEBUG_EVAL_LOOP
                    fprintf(stderr, "evalLoop: coro finished, returning to parent coro (parent state=%d)\n",
                            parentTopFd->state);
                    fflush(stderr);
#endif
                    // Child coro finished - restore parent
                    IoCoroutine_rawSetResult_(current, result);
                    IoCoroutine_saveState_(current, state);

                    IoCoroutine_restoreState_(parent, state);
                    IoState_setCurrentCoroutine_(state, parent);

                    // Parent's top frame: transition to CONTINUE_CHAIN
                    frame = state->currentFrame;
                    fd = FRAME_DATA(frame);
                    if (frame && fd->state == FRAME_STATE_CORO_WAIT_CHILD) {
                        fd->result = result;
                        fd->state = FRAME_STATE_CONTINUE_CHAIN;
                    } else if (frame && fd->state == FRAME_STATE_CORO_YIELDED) {
                        // nil: see above
                        fd->result = state->ioNil;
                        fd->state = FRAME_STATE_CONTINUE_CHAIN;
                    }
                    continue;  // Continue with parent's frames
                }
                }
            }

            // If we're in a nested eval (e.g., from IoCoroutine_try), return
            // immediately. The C caller (IoCoroutine_try or rawRun) handles
            // cleanup and coroutine state restoration.
            if (state->nestedEvalDepth > 0) {
                return result;
            }

            // Not nested, not a coro swap child — check for regular parent
            if (parent && ISCOROUTINE(parent)) {
#ifdef DEBUG_EVAL_LOOP
                fprintf(stderr, "evalLoop: returning to parent coro\n");
                fflush(stderr);
#endif

                // Child coroutine finished - return to parent
                IoCoroutine_rawSetResult_(current, result);
                // Keep the stop status it ended with (Coroutine
                // finalStopStatus); the swap path above saves it too.
                ((IoCoroutineData *)IoObject_dataPointer(current))->stopStatus =
                    state->stopStatus;

                // Restore parent's frame stack
                IoCoroutine_restoreState_(parent, state);
                IoState_setCurrentCoroutine_(state, parent);

                // Parent's top frame should be waiting for us
                frame = state->currentFrame;
                fd = frame ? FRAME_DATA(frame) : NULL;
#ifdef DEBUG_EVAL_LOOP
                fprintf(stderr, "evalLoop: parent frame=%p, state=%d\n",
                        (void*)frame, fd ? fd->state : -1);
                fflush(stderr);
#endif

                if (frame && fd && fd->state == FRAME_STATE_CORO_WAIT_CHILD) {
                    fd->result = result;
                    fd->state = FRAME_STATE_CONTINUE_CHAIN;
                }
                continue;  // Continue with parent's frames
            }

#ifdef DEBUG_EVAL_LOOP
            fprintf(stderr, "evalLoop: exiting (no parent)\n");
            fflush(stderr);
#endif
            // Main coroutine done - check for uncaught exception
            {
                IoObject *exc = IoCoroutine_rawException(current);
                // (a coroutine that ran handleException has said so already)
                if (exc != state->ioNil &&
                    !((IoCoroutineData *)IoObject_dataPointer(current))->handlingException) {
                    IoCoroutine_rawPrintBackTrace(current);
                }
            }
            return result;
        }

        IoMessage *m;
        IoMessageData *md;

#ifdef DEBUG_FRAME_VALIDATION
        // Validate frame integrity (enabled by -DDEBUG_FRAME_VALIDATION)
        if (!ISEVALFRAME(frame)) {
            fprintf(stderr, "CORRUPTION: currentFrame is not an EvalFrame! frame=%p, tag=%s\n",
                    (void*)frame,
                    IoObject_tag(frame) ? IoObject_tag(frame)->name : "NULL");
            fflush(stderr);
            abort();
        }

        if (fd->message && !ISMESSAGE(fd->message)) {
            fprintf(stderr, "CORRUPTION: fd->message is not a Message!\n");
            fprintf(stderr, "  frame=%p, state=%d, message=%p, tag=%s\n",
                    (void*)frame, fd->state,
                    (void*)fd->message,
                    IoObject_tag(fd->message) ? IoObject_tag(fd->message)->name : "NULL");
            fprintf(stderr, "  target=%p, locals=%p, result=%p, cachedTarget=%p\n",
                    (void*)fd->target, (void*)fd->locals,
                    (void*)fd->result, (void*)fd->cachedTarget);
            fprintf(stderr, "  slotValue=%p, slotContext=%p, blockLocals=%p\n",
                    (void*)fd->slotValue, (void*)fd->slotContext,
                    (void*)fd->blockLocals);
            fprintf(stderr, "  argValues=%p, argCount=%d, currentArgIndex=%d\n",
                    (void*)fd->argValues, fd->argCount, fd->currentArgIndex);
            fprintf(stderr, "  parent=%p\n", (void*)fd->parent);
            // Walk parent chain
            IoEvalFrame *p = fd->parent;
            int depth = 0;
            while (p && depth < 10) {
                IoEvalFrameData *pd = FRAME_DATA(p);
                fprintf(stderr, "  parent[%d]: frame=%p, state=%d, msg=%p (%s)\n",
                        depth, (void*)p, pd->state, (void*)pd->message,
                        (pd->message && ISMESSAGE(pd->message))
                            ? CSTRING(IoMessage_name(pd->message)) : "INVALID/UNKNOWN");
                fprintf(stderr, "    target=%p, locals=%p, blockLocals=%p\n",
                        (void*)pd->target, (void*)pd->locals, (void*)pd->blockLocals);
                p = pd->parent;
                depth++;
            }
            fflush(stderr);
            abort();
        }
#endif

        // Give the host a turn (see hostPollCallback in IoState.h). This is
        // between steps, so the callback can raise an error, or park this
        // coroutine as it stands and switch to another.
        if (state->hostPollCallback && --state->hostPollCountdown <= 0 &&
            !state->errorRaised) {
            state->hostPollCountdown = IOSTATE_HOST_POLL_INTERVAL;
            state->hostPollCallback(state);
            if (state->currentFrame != frame) continue;
        }

        // Check for signals (Ctrl-C, etc.)
        if (state->receivedSignal) {
            IoState_callUserInterruptHandler(state);
        }

        // Stop status (return/break/continue) propagates naturally through
        // CONTINUE_CHAIN → RETURN at each frame level. Method frames
        // (blockLocals && !passStops) catch all stop statuses in
        // CONTINUE_CHAIN. This matches the recursive evaluator where
        // performOn_ checks stopStatus after each message.
        //
        // NOTE: We intentionally do NOT eagerly intercept 'return' here.
        // Eager interception would bypass frames that need to observe
        // state->stopStatus (e.g., IoObject_stopStatus used by
        // relayStopStatus). Instead, return propagates frame-by-frame
        // like break/continue.

        // Generic errorRaised check: catches errors raised outside of ACTIVATE
        // (e.g., from forward handlers in LOOKUP_SLOT, or other CFunction calls).
        // The ACTIVATE case has its own errorRaised handler that also pops the
        // retain pool — errors raised during ACTIVATE are caught there first.
        if (state->errorRaised) {
#ifdef DEBUG_EVAL_LOOP
            fprintf(stderr, "evalLoop: top-level errorRaised, unwinding frames\n");
            fflush(stderr);
#endif
            state->errorRaised = 0;
            if (IoState_unwindFramesForError_(state)) {
                return state->ioNil;  // Hit nested eval boundary
            }
            continue;  // frame=NULL handler takes over
        }

        state->profilerSteps++;

        // Show message if debugging
        if (state->showAllMessages && fd->message) {
            printf("M:%s:%s:%i\n", CSTRING(IoMessage_name(fd->message)),
                   CSTRING(IoMessage_rawLabel(fd->message)),
                   IoMessage_rawLineNumber(fd->message));
        }

        switch (fd->state) {

        start_message:
        case FRAME_STATE_START: {
            // Starting evaluation of a message
            m = fd->message;
            if (!m) {
                // No message to evaluate, return nil
                fd->result = state->ioNil;
                fd->state = FRAME_STATE_RETURN;
                break;
            }

#ifdef DEBUG_EVAL_LOOP
            {
                // Print full message chain for debugging
                IoMessage *dbgMsg = m;
                fprintf(stderr, "  START chain: ");
                while (dbgMsg) {
                    IoSymbol *dbgLabel = IoMessage_rawLabel(dbgMsg);
                    fprintf(stderr, "%s@%s:%d -> ",
                            CSTRING(IoMessage_name(dbgMsg)),
                            dbgLabel ? CSTRING(dbgLabel) : "(null)",
                            IoMessage_rawLineNumber(dbgMsg));
                    dbgMsg = IOMESSAGEDATA(dbgMsg)->next;
                    if (!dbgMsg) fprintf(stderr, "(end)");
                }
                fprintf(stderr, "\n");
                fflush(stderr);
            }
#endif

            md = IOMESSAGEDATA(m);

            if (!md) {
                fprintf(stderr, "FATAL: NULL message data for message %p, frame=%p, state=%d\n",
                        (void*)m, (void*)frame, fd->state);
                fprintf(stderr, "  fd->target=%p, fd->locals=%p\n",
                        (void*)fd->target, (void*)fd->locals);
                fprintf(stderr, "  fd->argValues=%p, fd->argCount=%d, fd->currentArgIndex=%d\n",
                        (void*)fd->argValues, fd->argCount, fd->currentArgIndex);
                fprintf(stderr, "  IoObject_tag(m)->name=%s\n",
                        IoObject_tag(m) ? IoObject_tag(m)->name : "NULL");
                IoEvalFrame *p = fd->parent;
                int depth = 0;
                while (p && depth < 10) {
                    IoEvalFrameData *pd = FRAME_DATA(p);
                    fprintf(stderr, "  parent[%d]: state=%d, msg=%p", depth,
                            pd->state, (void*)pd->message);
                    if (pd->message) {
                        IoMessageData *pmd = IOMESSAGEDATA(pd->message);
                        if (pmd) {
                            fprintf(stderr, " name=%s", CSTRING(IoMessage_name(pd->message)));
                        } else {
                            fprintf(stderr, " (no msg data, tag=%s)",
                                    IoObject_tag(pd->message) ? IoObject_tag(pd->message)->name : "NULL");
                        }
                    }
                    fprintf(stderr, " argValues=%p argCount=%d\n",
                            (void*)pd->argValues, pd->argCount);
                    p = pd->parent;
                    depth++;
                }
                fprintf(stderr, "  (total parent depth: searched %d)\n", depth);
                fflush(stderr);
                fd->result = state->ioNil;
                fd->state = FRAME_STATE_RETURN;
                break;
            }

            // Check if this is a semicolon (resets target)
            if (md->name == state->semicolonSymbol) {
                // Source run with doString/doFile is operator-shuffled one
                // statement at a time, just before the statement runs, so
                // an operator added by one statement applies to the next.
                if (md->shufflePending) {
                    IoMessage_opShuffleNextStatement_(fd->message);
                    if (state->errorRaised) {
                        break;
                    }
                }
                fd->target = fd->cachedTarget;
                fd->message = md->next;
                if (md->next) {
                    // Continue with next message
                    fd->state = FRAME_STATE_START;
                } else {
                    // End of chain after semicolon
                    fd->result = fd->target;
                    fd->state = FRAME_STATE_RETURN;
                }
                break;
            }

            // Check if message has a cached result (literal)
            if (md->cachedResult) {
                fd->result = md->cachedResult;
                // If there's no next message, we can return immediately
                if (!md->next) {
                    fd->state = FRAME_STATE_RETURN;
                    break;
                } else {
                    fd->state = FRAME_STATE_CONTINUE_CHAIN;
                    goto continue_chain;  // Fast path: skip loop restart
                }
            }

            // Skip to slot lookup — special form detection is done in
            // ACTIVATE where it actually matters for arg pre-evaluation.
            fd->state = FRAME_STATE_LOOKUP_SLOT;
            goto lookup_slot;  // Fast path: skip loop restart
        }

        case FRAME_STATE_EVAL_ARGS: {
            // Evaluate arguments one at a time iteratively (no C recursion).
            // Entered from FRAME_STATE_ACTIVATE when args need pre-evaluation.
            IoMessage *argMsg;

            if (fd->currentArgIndex >= fd->argCount) {
                // All arguments evaluated, return to ACTIVATE to call the function
                fd->state = FRAME_STATE_ACTIVATE;
                break;
            }

            // Get the next argument message
            argMsg = IoMessage_rawArgAt_(fd->message, fd->currentArgIndex);

            if (!argMsg) {
                // Shouldn't happen, but handle gracefully
                fd->argValues[fd->currentArgIndex] = state->ioNil;
                fd->currentArgIndex++;
                break;
            }

            // Check if argument has a cached result
            if (IOMESSAGEDATA(argMsg)->cachedResult &&
                !IOMESSAGEDATA(argMsg)->next) {
                // Use cached value, no need to push frame
                fd->argValues[fd->currentArgIndex] =
                    IOMESSAGEDATA(argMsg)->cachedResult;
                fd->currentArgIndex++;
                break;
            }

            // Need to evaluate this argument - push a new frame
            IoEvalFrame *argFrame = IoState_pushFrame_(state);
            IoEvalFrameData *argFd = FRAME_DATA(argFrame);
            argFd->message = argMsg;
            argFd->target = fd->locals; // Args eval in sender context
            argFd->locals = fd->locals;
            argFd->cachedTarget = fd->locals;
            argFd->state = FRAME_STATE_START;

            // When argFrame returns, we'll resume at EVAL_ARGS state
            // and currentArgIndex will be incremented
            break;
        }

        lookup_slot:
        case FRAME_STATE_LOOKUP_SLOT: {
            // Perform slot lookup on target
            IoMessageData *lookupMd = IOMESSAGEDATA(fd->message);
            IoSymbol *messageName = lookupMd->name;
            IoObject *slotValue;
            IoObject *slotContext;

            // Lookup cache. The message remembers, from its last lookup,
            // the target's proto and the object the slot was found in.
            // Another target with that same single proto, and no slot of
            // this name itself, finds the slot in the same object, so the
            // walk up the proto chain is skipped. That holds as long as no
            // slot has been added to or removed from an object in the
            // chain and no proto list has changed, and each of those bumps
            // slotVersion (IoObject_lookupChanged). The value is read from
            // the context each time, so the cache never hands back an old
            // value. Hits on the target itself are not cached.
            //
            // A name sent with no target is looked up on the method's
            // locals first, and most such names (a method of self, an
            // inherited slot) are not there, nor in the locals proto. The
            // message remembers that miss too (localsMissVersion), so the
            // next time only the locals' own slots are checked before the
            // lookup goes on to self.
            IoObject **targetProtos = IoObject_protos(fd->target);
            int notInLocals = 0;

            slotValue = NULL;
            if (lookupMd->inlineCacheVersion == state->slotVersion &&
                lookupMd->inlineCacheProto &&
                targetProtos[0] == lookupMd->inlineCacheProto &&
                targetProtos[1] == NULL &&
                !(IoObject_ownsSlots(fd->target) &&
                  PHash_at_(IoObject_slots(fd->target), messageName))) {
                slotContext = lookupMd->inlineCacheContext;
                slotValue = (IoObject *)PHash_at_(IoObject_slots(slotContext),
                                                  messageName);
            } else if (lookupMd->localsMissVersion == state->slotVersion &&
                       IoObject_isLocals(fd->target) &&
                       targetProtos[0] == state->localsProto &&
                       targetProtos[1] == NULL) {
                if (IoObject_ownsSlots(fd->target)) {
                    slotValue = (IoObject *)PHash_at_(
                        IoObject_slots(fd->target), messageName);
                    slotContext = fd->target;
                }
                notInLocals = !slotValue;
            }
            if (!slotValue && !notInLocals) {
                slotValue = IoObject_rawGetSlot_context_(fd->target, messageName,
                                                        &slotContext);
                // The message marks both objects (IoMessage_mark). The
                // collector is not incremental, so storing them needs no
                // write barrier.
                if (slotValue && slotContext != fd->target &&
                    targetProtos[0] && targetProtos[1] == NULL) {
                    lookupMd->inlineCacheProto = targetProtos[0];
                    lookupMd->inlineCacheContext = slotContext;
                    lookupMd->inlineCacheVersion = state->slotVersion;
                } else if (!slotValue && IoObject_isLocals(fd->target) &&
                           targetProtos[0] == state->localsProto &&
                           targetProtos[1] == NULL) {
                    lookupMd->localsMissVersion = state->slotVersion;
                }
            }

            if (slotValue) {
                fd->slotValue = slotValue;
                fd->slotContext = slotContext;
                fd->state = FRAME_STATE_ACTIVATE;
                goto activate;  // Fast path: skip loop restart
            } else if (IoObject_isLocals(fd->target)) {
                // Slot not found on block locals — look up 'self' (the scope)
                // and re-do the lookup there. This is the iterative equivalent
                // of IoObject_localsForward which would call performOn_
                // recursively. By retargeting here, we avoid C stack growth.
                IoObject *scope = IoObject_rawGetSlot_(fd->target,
                                                       state->selfSymbol);
                if (scope) {
                    // Retry the lookup on the scope. Nothing has run since
                    // the top of the loop, so go straight back.
                    fd->target = scope;
                    goto lookup_slot;
                } else {
                    // No scope — use regular forward
                    state->needsControlFlowHandling = 0;
                    fd->result = IoObject_forward(fd->target, fd->locals,
                                                     fd->message);
                    if (state->errorRaised) {
                        state->errorRaised = 0;
                        if (IoState_unwindFramesForError_(state)) {
                            return state->ioNil;
                        }
                        break;
                    }
                    if (state->needsControlFlowHandling) {
                        state->needsControlFlowHandling = 0;
                        IoState_recordLoopStart_(state);
                        break;
                    }
                    fd->state = FRAME_STATE_CONTINUE_CHAIN;
                }
            } else {
                // Slot not found on non-locals target. If its forward is
                // an Io method, activate that as an ordinary frame rather
                // than through IoObject_forward, which would run it in a
                // nested C eval loop. A forward method that parks its
                // coroutine (actor FutureProxy, JS Future) can then be
                // switched away from and resumed like any other frame.
                {
                    IoObject *forwardContext = NULL;
                    IoObject *forwardSlot = IoObject_rawGetSlot_context_(
                        fd->target, state->forwardSymbol, &forwardContext);
                    if (forwardSlot && ISBLOCK(forwardSlot) &&
                        IoObject_isActivatable(forwardSlot)) {
                        fd->slotValue = forwardSlot;
                        fd->slotContext = forwardContext;
                        fd->state = FRAME_STATE_ACTIVATE;
                        goto activate;
                    }
                }
                state->needsControlFlowHandling = 0;
                fd->result = IoObject_forward(fd->target, fd->locals,
                                                 fd->message);
                if (state->errorRaised) {
                    state->errorRaised = 0;
                    if (IoState_unwindFramesForError_(state)) {
                        return state->ioNil;
                    }
                    break;
                }
                // forward may have set up control flow (e.g., IoFuture auto-await
                // redirects to LOOKUP_SLOT on resolved value, or yields for JS Promise)
                if (state->needsControlFlowHandling) {
                    state->needsControlFlowHandling = 0;
                    IoState_recordLoopStart_(state);
                    break;
                }
                fd->state = FRAME_STATE_CONTINUE_CHAIN;
            }
            break;
        }

        activate:
        case FRAME_STATE_ACTIVATE: {
            // Activate the slot value (if activatable)
            IoObject *slotValue = fd->slotValue;

            // An activatable object (setIsActivatable(true)) whose
            // `activate` slot is a method: activate that method as an
            // ordinary frame, with the same target, locals and message
            // IoObject_activateFunc would give it, rather than through
            // that function, which runs it in a nested C eval loop. The
            // method can then wait or yield, and recursion through it is
            // bounded by frame depth and not by the C stack.
            if (IoObject_isActivatable(slotValue) && !ISBLOCK(slotValue) &&
                IoObject_tag(slotValue)->activateFunc ==
                    (IoTagActivateFunc *)IoObject_activateFunc) {
                IoObject *activateContext = NULL;
                IoObject *activateSlot = IoObject_rawGetSlot_context_(
                    slotValue, state->activateSymbol, &activateContext);
                if (activateSlot && ISBLOCK(activateSlot) &&
                    IoObject_isActivatable(activateSlot)) {
                    slotValue = activateSlot;
                    fd->slotValue = activateSlot;
                    fd->slotContext = activateContext;
                }
            }

            // The second test is the re-entry, after EVAL_ARGS, of a
            // `aBlock call(args)` already rewritten below: its slotValue is
            // now the block, which (unlike a method) isn't activatable.
            // Only activations pre-evaluate args, so argValues marks it.
            if (IoObject_isActivatable(slotValue) ||
                (fd->argValues && ISBLOCK(slotValue))) {
                // `aBlock call(args)`: activate the block as a frame, as a
                // method call would be, rather than through IoBlock_call,
                // which runs the body in a nested C eval loop. The body
                // can then park its coroutine (wait, a future) and be
                // resumed like any other frame. Mirrors IoBlock_call:
                // the sender's locals are the target and slot context.
                // Like any CFunction, IoBlock_call has all of its
                // arguments evaluated first, not only the named ones.
                int isBlockCall = 0;
                if (ISCFUNCTION(slotValue) && ISBLOCK(fd->target) &&
                    ((IoCFunctionData *)IoObject_dataPointer(slotValue))->func ==
                        (IoUserFunction *)IoBlock_call) {
                    slotValue = fd->target;
                    fd->slotValue = slotValue;
                    fd->target = fd->locals;
                    fd->slotContext = fd->locals;
                    isBlockCall = 1;
                }

                // ============================================================
                // ARG PRE-EVALUATION
                // Before calling any Block or CFunction, pre-evaluate all
                // arguments iteratively. This eliminates C stack re-entrancy
                // for argument evaluation (~95% of all re-entrant call sites).
                //
                // Skip pre-eval for CFunctions with isLazyArgs flag set.
                // The flag is set at init time on all special-form CFunctions
                // (if, while, for, foreach, method, block, etc.) and
                // automatically covers aliases (e.g., elseif := getSlot("if"))
                // since they share the same CFunction object.
                //
                // Also skip for CFunctions using IoObject_self (thisContext,
                // ifNil, etc.) which ignore their arguments entirely.
                //
                // This must be checked on every activation — a polymorphic
                // call site can dispatch to a normal method on one pass and
                // a lazy CFunction on the next, so the result cannot be
                // cached on the message node.
                // ============================================================
                int isSpecialForm = 0;
                if (ISCFUNCTION(slotValue)) {
                    IoCFunctionData *cfData =
                        (IoCFunctionData *)IoObject_dataPointer(slotValue);
                    if (cfData->isLazyArgs ||
                        cfData->func == (IoUserFunction *)IoObject_self) {
                        isSpecialForm = 1;
                    }
                }

                if (!isSpecialForm && !fd->argValues) {
                    // Pre-evaluate arguments iteratively (no C stack re-entrancy).
                    //
                    // For CFunctions: pre-evaluate ALL args.
                    // For Blocks: pre-evaluate only the named formal parameters.
                    //   Extra args beyond named params remain unevaluated for
                    //   lazy access via call argAt() / call evalArgAt()
                    //   (e.g., map(asUTF8) passes the message, not a value).
                    int msgArgCount = IoMessage_argCount(fd->message);
                    int preEvalCount = msgArgCount;

                    if (ISBLOCK(slotValue) && msgArgCount > 0 && !isBlockCall) {
                        IoBlockData *bd = (IoBlockData *)IoObject_dataPointer(slotValue);
                        int namedCount = (int)List_size(bd->argNames);
                        if (namedCount < preEvalCount) {
                            preEvalCount = namedCount;
                        }
                    }

                    if (preEvalCount > 0) {
                        fd->argCount = preEvalCount;
                        fd->currentArgIndex = 0;
                        // Use inline buffer for small arg counts (avoids heap alloc)
                        if (preEvalCount <= FRAME_INLINE_ARG_MAX) {
                            fd->argValues = fd->inlineArgs;
                            memset(fd->inlineArgs, 0, preEvalCount * sizeof(IoObject *));
                        } else {
                            fd->argValues = (IoObject **)io_calloc(preEvalCount, sizeof(IoObject *));
                        }

                        // Fast path: check if ALL args are simple cached literals
                        int allCached = 1;
                        int i;
                        for (i = 0; i < msgArgCount; i++) {
                            IoMessage *argMsg = IoMessage_rawArgAt_(fd->message, i);
                            if (argMsg) {
                                IoMessageData *argMd = IOMESSAGEDATA(argMsg);
                                if (argMd->cachedResult && !argMd->next) {
                                    fd->argValues[i] = argMd->cachedResult;
                                } else {
                                    allCached = 0;
                                    break;
                                }
                            } else {
                                fd->argValues[i] = state->ioNil;
                            }
                        }

                        if (allCached) {
                            // All args were cached literals - done
                            fd->currentArgIndex = msgArgCount;
                        } else {
                            // Slow path: evaluate args iteratively via EVAL_ARGS
                            // Reset to evaluate from the first non-cached arg
                            fd->currentArgIndex = 0;
                            // Clear fast-path partial results
                            memset(fd->argValues, 0, msgArgCount * sizeof(IoObject *));
                            fd->state = FRAME_STATE_EVAL_ARGS;
                            break;
                        }
                    }
                }

                // ============================================================
                // ACTIVATION (args are pre-evaluated or not needed)
                // ============================================================
                if (ISBLOCK(slotValue)) {
                    // Fast path: trivial method body (single cached literal).
                    // Skip entire block activation (locals clone, Call object,
                    // PHash creation, frame push/pop) and return directly.
                    {
                        IoBlockData *blockData =
                            (IoBlockData *)IoObject_dataPointer(slotValue);
                        IoMessage *bodyMsg = blockData->message;
                        if (bodyMsg && BODY_IS_CACHED_LITERAL(bodyMsg)) {
                            if (state->profilerOn) {
                                // Counted; its time stays with the caller
                                blockData->profCalls++;
                                blockData->profName = IoMessage_name(fd->message);
                            }
                            fd->result = CACHED_LITERAL_RESULT(bodyMsg);
                            fd->state = FRAME_STATE_CONTINUE_CHAIN;
                            goto continue_chain;
                        }
                    }

                    // Tail Call Optimization: if this is the last message
                    // in a block body frame, reuse the frame instead of
                    // pushing a new one. This prevents stack overflow for
                    // recursive methods like factorial.
                    if (fd->blockLocals &&
                        !IOMESSAGEDATA(fd->message)->next) {
                        IoState_activateBlockTCO_(state, frame);
                    } else {
                        IoState_activateBlock_(state, frame);
                    }
                } else {
                    // CFunction - call directly
                    IoTagActivateFunc *activateFunc =
                        IoObject_tag(slotValue)->activateFunc;

                    // Save ioStack pointer before CFunction call.
                    // Coroutine operations (rawRun, rawReturnToParent,
                    // rawResume) switch state->currentIoStack to a
                    // different coroutine's stack. We must NOT pop the
                    // retain pool from the wrong stack - that causes
                    // buffer underflow and ioStack corruption.
                    Stack *savedIoStack = state->currentIoStack;

                    intptr_t cfunctionPool =
                        (intptr_t)IoState_pushRetainPool(state);

                    if (state->profilerOn && ISCFUNCTION(slotValue)) {
                        ((IoCFunctionData *)IoObject_dataPointer(slotValue))->profCalls++;
                    }

                    // needsControlFlowHandling is read below as "this
                    // CFunction rearranged frames". Clear it first, so a
                    // value left over from anywhere else can't be taken
                    // for that and make this CFunction run a second time.
                    state->needsControlFlowHandling = 0;
                    fd->result =
                        activateFunc(slotValue, fd->target, fd->locals,
                                    fd->message, fd->slotContext);


#ifdef DEBUG_EVAL_LOOP
                    fprintf(stderr, "evalLoop ACTIVATE: CFunction %s returned, result=%p, frame=%p\n",
                            CSTRING(IoMessage_name(fd->message)),
                            (void*)fd->result, (void*)frame);
                    fflush(stderr);
#endif

                    // Check if System exit was called during activation.
                    // IoState_exit sets shouldExit and calls rawResume to swap
                    // to the main coroutine. The nested eval loop (if any) will
                    // pop all frames in its coroutine on the loop-top shouldExit
                    // check. Either way, our local frame/fd may be stale (pointing
                    // to a popped/cleared frame). Restart the loop so the top-level
                    // shouldExit handler runs and pops any remaining frames.
                    if (state->shouldExit) {
                        state->needsControlFlowHandling = 0;
                        break;
                    }

                    // Check if an error was raised during CFunction execution.
                    // IoState_error_ creates the Exception and sets errorRaised.
                    // If the error was raised outside the recursive evaluator,
                    // we got here via longjmp. If inside, we got here via the
                    // recursive evaluator's error check returning ioNil.
                    if (state->errorRaised) {
#ifdef DEBUG_EVAL_LOOP
                        fprintf(stderr, "evalLoop ACTIVATE: errorRaised, unwinding frames. frame=%p, currentFrame=%p, coro=%p\n",
                                (void*)frame, (void*)state->currentFrame, (void*)state->currentCoroutine);
                        fflush(stderr);
#endif
                        state->errorRaised = 0;

                        // Pop retain pool if ioStack hasn't been switched
                        if (state->currentIoStack == savedIoStack) {
                            IoState_popRetainPoolExceptFor_(state, state->ioNil);
                        } else {
                            IoState_dissolveOrphanedPool_(state, savedIoStack, cfunctionPool);
                        }

                        // Unwind frames, respecting nested eval boundaries.
                        // If we hit an isNestedEvalRoot, return from this eval
                        // loop with errorRaised re-set. The C caller will
                        // propagate the error to the outer eval loop.
                        if (IoState_unwindFramesForError_(state)) {
                            return state->ioNil;
                        }
                        break;  // loop restarts, frame=NULL handler takes over
                    }

#ifdef IO_CALLCC
                    // Check if a continuation was invoked (frame stack replaced)
                    if (state->continuationInvoked) {
#ifdef DEBUG_EVAL_LOOP
                        fprintf(stderr, "evalLoop ACTIVATE: continuationInvoked, breaking\n");
                        fflush(stderr);
#endif
                        state->continuationInvoked = 0;
                        break;
                    }
#endif

                    // Only pop the retain pool if the ioStack hasn't been
                    // switched by a coroutine operation. If it HAS been
                    // switched, the retain pool mark is on the OLD stack
                    // (saved coroutine) and popping from the NEW stack
                    // would corrupt it (Stack_popMark underflow).
                    if (state->currentIoStack == savedIoStack) {
                        IoState_popRetainPoolExceptFor_(state, fd->result);
                    } else {
                        IoState_dissolveOrphanedPool_(state, savedIoStack, cfunctionPool);
                    }

                    // Check if primitive set up control flow handling
                    if (state->needsControlFlowHandling) {
#ifdef DEBUG_EVAL_LOOP
                        fprintf(stderr, "evalLoop ACTIVATE: needsControlFlowHandling, breaking\n");
                        fprintf(stderr, "  old frame=%p, state->currentFrame=%p, coro=%p\n",
                                (void*)frame, (void*)state->currentFrame,
                                (void*)state->currentCoroutine);
                        fflush(stderr);
#endif
                        state->needsControlFlowHandling = 0;
                        if (state->currentIoStack == savedIoStack) {
                            IoState_recordLoopStart_(state);
                        }
                        break;
                    }

#ifdef DEBUG_EVAL_LOOP
                    fprintf(stderr, "evalLoop ACTIVATE: normal return\n");
                    fflush(stderr);
#endif

                    // Normal return, continue chain
                    fd->state = FRAME_STATE_CONTINUE_CHAIN;
                    goto continue_chain;  // Fast path: skip loop restart
                }
            } else {
                // Not activatable - just return the value
                fd->result = slotValue;
                fd->state = FRAME_STATE_CONTINUE_CHAIN;
                goto continue_chain;  // Fast path: skip loop restart
            }
#ifdef DEBUG_EVAL_LOOP
            fprintf(stderr, "evalLoop ACTIVATE: case done, frame=%p, state=%d\n",
                    (void*)frame, fd->state);
            fflush(stderr);
#endif
            break;
        }

        continue_chain:
        case FRAME_STATE_CONTINUE_CHAIN: {
            // Check for non-normal stop status (break, continue, return).
            // Stop status can be set by CFunctions like break/continue/return
            // that were called in a child frame (e.g., break inside if inside loop).
            if (state->stopStatus != MESSAGE_STOP_STATUS_NORMAL) {
                // If this frame is a block activation with passStops=false,
                // it catches the stop status here (return is contained within the block).
                if (fd->blockLocals && !fd->passStops) {
                    fd->result = state->returnValue;
                    state->stopStatus = MESSAGE_STOP_STATUS_NORMAL;
                } else {
                    // For non-catching frames, set result to returnValue.
                    // This matches the recursive evaluator behavior where
                    // IoMessage_locals_performOn_ returns state->returnValue
                    // when stopStatus is non-normal. This ensures nested eval
                    // roots and intermediate frames propagate the correct value.
                    fd->result = state->returnValue;
                }
                // Propagate upward.
                fd->state = FRAME_STATE_RETURN;
                break;
            }

            // Move to next message in chain
            IoMessage *next = IOMESSAGEDATA(fd->message)->next;

#ifdef DEBUG_EVAL_LOOP
            fprintf(stderr, "  CONTINUE_CHAIN: current=%s, next=%s\n",
                    CSTRING(IoMessage_name(fd->message)),
                    next ? CSTRING(IoMessage_name(next)) : "(null)");
            fflush(stderr);
#endif

            if (next) {
                // Update target to be the result
                fd->target = fd->result;
                fd->message = next;
                fd->state = FRAME_STATE_START;

                // Reset arg state
                if (fd->argValues) {
                    if (fd->argValues != fd->inlineArgs) {
                        io_free(fd->argValues);
                    }
                    fd->argValues = NULL;
                }
                fd->argCount = 0;
                fd->currentArgIndex = 0;
                goto start_message;  // Fast path: skip loop restart
            } else {
                // End of chain - return
                fd->state = FRAME_STATE_RETURN;
            }
            break;
        }

        case FRAME_STATE_RETURN: {
            // Pop this frame and return result to parent
            result = fd->result;
            IoEvalFrame *parent = fd->parent;
            int isNestedRoot = fd->isNestedEvalRoot;

            if (state->profilerOn && fd->call && fd->blockLocals) {
                // A method returns. What it and its callees were charged
                // is its total, and part of its caller's.
                IoEvalFrame *callerOwner;
                IoState_profilerCharge_(state, frame);
                IoState_profilerLeave_(state, frame);
                callerOwner = IoState_profilerOwner_(parent);
                if (callerOwner) FRAME_DATA(callerOwner)->profAccum += fd->profAccum;
            }

#ifdef DEBUG_EVAL_LOOP
            fprintf(stderr, "  RETURN: msg=%s, parent=%p, isNestedRoot=%d\n",
                    fd->message ? CSTRING(IoMessage_name(fd->message)) : "(null)",
                    (void*)parent, isNestedRoot);
            if (parent) {
                IoEvalFrameData *pd = FRAME_DATA(parent);
                fprintf(stderr, "  RETURN: parent msg=%s, parent state=%d\n",
                        pd->message ? CSTRING(IoMessage_name(pd->message)) : "(null)",
                        pd->state);
            }
            fflush(stderr);
#endif

            if (parent && !isNestedRoot) {
                IoEvalFrameData *pd = FRAME_DATA(parent);
                // Store result in parent's current arg slot
                if (pd->state == FRAME_STATE_EVAL_ARGS) {
                    pd->argValues[pd->currentArgIndex] = result;
                    pd->currentArgIndex++;
                }
                // If parent is waiting for a block to return, store result
                else if (pd->state == FRAME_STATE_ACTIVATE) {
                    pd->result = result;
                    pd->state = FRAME_STATE_CONTINUE_CHAIN;
                }
                // If parent is in a control flow state or waiting for result, store it
                else if (pd->state == FRAME_STATE_IF_CONVERT_BOOLEAN ||
                         pd->state == FRAME_STATE_IF_EVAL_BRANCH ||
                         pd->state == FRAME_STATE_WHILE_EVAL_CONDITION ||
                         pd->state == FRAME_STATE_WHILE_CHECK_CONDITION ||
                         pd->state == FRAME_STATE_WHILE_DECIDE ||
                         pd->state == FRAME_STATE_WHILE_EVAL_BODY ||
                         pd->state == FRAME_STATE_LOOP_EVAL_BODY ||
                         pd->state == FRAME_STATE_LOOP_AFTER_BODY ||
                         pd->state == FRAME_STATE_FOR_EVAL_SETUP ||
                         pd->state == FRAME_STATE_FOR_EVAL_BODY ||
                         pd->state == FRAME_STATE_FOR_AFTER_BODY ||
                         pd->state == FRAME_STATE_FOREACH_AFTER_BODY ||
                         pd->state == FRAME_STATE_SORT_AFTER_COMPARE ||
#ifdef IO_CALLCC
                         pd->state == FRAME_STATE_CALLCC_EVAL_BLOCK ||
#endif
                         pd->state == FRAME_STATE_DO_WAIT ||
                         pd->state == FRAME_STATE_CONTINUE_CHAIN) {
                    pd->result = result;
                    // State already set by parent before pushing child, don't change it
                }
            }

            // Mirror IoBlock_activate lines 249-252: when a block frame
            // with passStops=0 finishes, propagate per-Call stopStatus
            // back to state->stopStatus. This is how Io-level code like
            // relayStopStatus (which does call setStopStatus(ss)) gets
            // its stop status propagated to the eval loop.
            if (fd->blockLocals && !fd->passStops) {
                int callStopStatus = MESSAGE_STOP_STATUS_NORMAL;
                if (fd->call) {
                    callStopStatus = IoCall_rawStopStatus((IoCall *)fd->call);
                }
                // Also check savedCall: when in-place if optimization
                // fires and then TCO replaces fd->call, the original
                // Call (with stop status set by relayStopStatus) is here.
                if (callStopStatus == MESSAGE_STOP_STATUS_NORMAL && fd->savedCall) {
                    callStopStatus = IoCall_rawStopStatus((IoCall *)fd->savedCall);
                }
                if (callStopStatus != MESSAGE_STOP_STATUS_NORMAL) {
                    state->stopStatus = callStopStatus;
                    state->returnValue = result;
                }
            }

            // Return blockLocals to pool for reuse (before retain pool pop),
            // unless something still refers to it: a block created here
            // keeps it as its scope, a coroutine as its runLocals, a slot
            // or list may hold it (IoObject_addingRef_ records all of
            // those), or it is this frame's own result. Recycling it then
            // would wipe slots that are still in use. Locals whose proto
            // list the method changed (thisLocalContext prependProto and
            // the like) are not reused either: the next method to get
            // them would inherit from that proto.
            //
            // The Call is returned on the same terms. It used to be reused
            // regardless, so a stored Call read nil for everything once its
            // method had returned, and then showed whichever call was given
            // the object next. The methods whose tail calls led to this
            // one are returned with it.
            IoState_finishActivation_(state, fd, result, 1);

            if (fd->retainPoolMark) {
                IoState_popRetainPoolExceptFor_(state, result);
            }

            IoState_popFrame_(state);

            // If this was a nested eval root, exit the eval loop
            if (isNestedRoot) {
                return result;
            }

            // Fast path: if parent is a hot loop state, jump directly
            // to it instead of restarting the eval loop (saves frame
            // fetch, safety checks, and switch dispatch per iteration).
            frame = state->currentFrame;
            if (frame) {
                fd = FRAME_DATA(frame);
                if (fd->state == FRAME_STATE_FOR_AFTER_BODY) {
                    goto for_after_body;
                }
                if (fd->state == FRAME_STATE_FOREACH_AFTER_BODY) {
                    goto foreach_after_body;
                }
                if (fd->state == FRAME_STATE_LOOP_AFTER_BODY) {
                    goto loop_after_body;
                }
                if (fd->state == FRAME_STATE_WHILE_EVAL_BODY) {
                    goto while_eval_body;
                }
            }
            break;
        }

        case FRAME_STATE_IF_EVAL_CONDITION: {
            // Push a frame to evaluate the condition
            IoEvalFrame *condFrame = IoState_pushFrame_(state);
            IoEvalFrameData *condFd = FRAME_DATA(condFrame);
            condFd->message = fd->controlFlow.ifInfo.conditionMsg;
            condFd->target = fd->locals;
            condFd->locals = fd->locals;
            condFd->cachedTarget = fd->locals;
            condFd->state = FRAME_STATE_START;

            // When condition returns, convert it to boolean
            fd->state = FRAME_STATE_IF_CONVERT_BOOLEAN;
            break;
        }

        case FRAME_STATE_IF_CONVERT_BOOLEAN: {
            // Condition has been evaluated, now convert to boolean
            IoObject *condResult = fd->result;

            // Fast path: ioTrue, ioFalse, ioNil already are booleans.
            // Skip the asBoolean frame push for these common cases
            // (comparisons like <=, ==, != always return ioTrue/ioFalse).
            if (condResult == state->ioTrue ||
                condResult == state->ioFalse ||
                condResult == state->ioNil) {
                fd->state = FRAME_STATE_IF_EVAL_BRANCH;
                break;
            }

            // Push frame to send 'asBoolean' message to result
            IoEvalFrame *boolFrame = IoState_pushFrame_(state);
            IoEvalFrameData *boolFd = FRAME_DATA(boolFrame);
            boolFd->message = state->asBooleanMessage;
            boolFd->target = condResult;
            boolFd->locals = condResult;
            boolFd->cachedTarget = condResult;
            boolFd->state = FRAME_STATE_START;

            // When boolean conversion returns, evaluate branch
            fd->state = FRAME_STATE_IF_EVAL_BRANCH;
            break;
        }

        case FRAME_STATE_IF_EVAL_BRANCH: {
            // Boolean result is in fd->result
            int condition = ISTRUE(fd->result);

            // Store the condition result for potential use
            fd->controlFlow.ifInfo.conditionResult = condition;

            // DEBUG
            if (state->showAllMessages) {
                IoMessage *trueBr = fd->controlFlow.ifInfo.trueBranch;
                IoMessage *falseBr = fd->controlFlow.ifInfo.falseBranch;
                printf("IF_EVAL_BRANCH: condition=%d, evaluating %s branch\n",
                       condition,
                       condition ? "TRUE" : "FALSE");
                printf("  trueBranch=%s, falseBranch=%s\n",
                       trueBr ? CSTRING(IoMessage_name(trueBr)) : "NULL",
                       falseBr ? CSTRING(IoMessage_name(falseBr)) : "NULL");
            }

            // Determine which branch to take
            IoMessage *branch = condition ? fd->controlFlow.ifInfo.trueBranch
                                           : fd->controlFlow.ifInfo.falseBranch;

            if (branch) {
                // Tail position optimization: if the if() is the last
                // message in the chain, evaluate the branch directly in
                // this frame instead of pushing a child. This enables TCO
                // for the common pattern:
                //   method(n, if(n <= 0, acc, recurse(n - 1, acc)))
                if (!IOMESSAGEDATA(fd->message)->next) {
                    // Preserve original Call so RETURN can check its
                    // stop status even after TCO replaces fd->call
                    // (needed for relayStopStatus / ? operator)
                    if (fd->call) {
                        fd->savedCall = fd->call;
                    }
                    fd->message = branch;
                    fd->target = fd->locals;
                    fd->cachedTarget = fd->locals;
                    fd->state = FRAME_STATE_START;
                    if (fd->argValues) {
                        if (fd->argValues != fd->inlineArgs) {
                            io_free(fd->argValues);
                        }
                        fd->argValues = NULL;
                    }
                    fd->argCount = 0;
                    fd->currentArgIndex = 0;
                } else {
                    // Not tail position: push branch frame
                    IoEvalFrame *branchFrame = IoState_pushFrame_(state);
                    IoEvalFrameData *branchFd = FRAME_DATA(branchFrame);
                    branchFd->message = branch;
                    branchFd->target = fd->locals;
                    branchFd->locals = fd->locals;
                    branchFd->cachedTarget = fd->locals;
                    branchFd->state = FRAME_STATE_START;
                    fd->state = FRAME_STATE_CONTINUE_CHAIN;
                }
            } else {
                // No branch for this condition, return boolean
                fd->result = IOBOOL(fd->target, condition);
                fd->state = FRAME_STATE_CONTINUE_CHAIN;
            }
            break;
        }

        // ============================================================
        // WHILE LOOP STATE MACHINE
        // ============================================================

        case FRAME_STATE_WHILE_EVAL_CONDITION: {
            // Push a frame to evaluate the condition
            IoEvalFrame *condFrame = IoState_pushFrame_(state);
            IoEvalFrameData *condFd = FRAME_DATA(condFrame);
            condFd->message = fd->controlFlow.whileInfo.conditionMsg;
            condFd->target = fd->locals;
            condFd->locals = fd->locals;
            condFd->cachedTarget = fd->locals;
            condFd->state = FRAME_STATE_START;

            // When condition returns, we need to convert it to boolean
            fd->state = FRAME_STATE_WHILE_CHECK_CONDITION;
            break;
        }

        case FRAME_STATE_WHILE_CHECK_CONDITION: {
            // Condition has been evaluated, result is in fd->result
            // Now convert to boolean by sending asBoolean message
            IoObject *condResult = fd->result;

            // Fast path: skip asBoolean for true/false/nil singletons
            if (condResult == state->ioTrue ||
                condResult == state->ioFalse ||
                condResult == state->ioNil) {
                fd->state = FRAME_STATE_WHILE_DECIDE;
                break;
            }

            IoEvalFrame *boolFrame = IoState_pushFrame_(state);
            IoEvalFrameData *boolFd = FRAME_DATA(boolFrame);
            boolFd->message = state->asBooleanMessage;
            boolFd->target = condResult;
            boolFd->locals = condResult;
            boolFd->cachedTarget = condResult;
            boolFd->state = FRAME_STATE_START;

            // When boolean conversion returns, check result and maybe eval body
            fd->state = FRAME_STATE_WHILE_DECIDE;
            break;
        }

        case FRAME_STATE_WHILE_DECIDE: {
            // Boolean result is in fd->result
            int condition = ISTRUE(fd->result);

            if (state->showAllMessages) {
                printf("WHILE_DECIDE: condition=%d\n", condition);
            }

            if (!condition) {
                // Condition is false - exit loop
                // Return the last body result (stored in whileInfo) or nil
                fd->result = fd->controlFlow.whileInfo.lastResult
                    ? fd->controlFlow.whileInfo.lastResult
                    : state->ioNil;
                fd->state = FRAME_STATE_CONTINUE_CHAIN;
            } else {
                // Fast path: body is a cached literal
                if (BODY_IS_CACHED_LITERAL(fd->controlFlow.whileInfo.bodyMsg)) {
                    fd->result = CACHED_LITERAL_RESULT(fd->controlFlow.whileInfo.bodyMsg);
                    fd->state = FRAME_STATE_WHILE_EVAL_BODY;
                    break;
                }

                // Condition is true - evaluate body
                IoEvalFrame *bodyFrame = IoState_pushFrame_(state);
                IoEvalFrameData *bodyFd = FRAME_DATA(bodyFrame);
                bodyFd->message = fd->controlFlow.whileInfo.bodyMsg;
                bodyFd->target = fd->locals;
                bodyFd->locals = fd->locals;
                bodyFd->cachedTarget = fd->locals;
                bodyFd->state = FRAME_STATE_START;
                bodyFd->passStops = 1;  // Let break/continue propagate to us

                fd->state = FRAME_STATE_WHILE_EVAL_BODY;
            }
            break;
        }

        while_eval_body:
        case FRAME_STATE_WHILE_EVAL_BODY: {
            IoState_trimLoopRetains_(state, fd);
            // Body has been evaluated, result is in fd->result
            // Store the result for potential return
            fd->controlFlow.whileInfo.lastResult = fd->result;

            // Check for break/continue
            if (state->stopStatus == MESSAGE_STOP_STATUS_BREAK) {
                // Break - exit loop with break value
                IoState_resetStopStatus(state);
                fd->result = state->returnValue ? state->returnValue : state->ioNil;
                fd->state = FRAME_STATE_CONTINUE_CHAIN;
                break;
            }

            if (state->stopStatus == MESSAGE_STOP_STATUS_CONTINUE) {
                // Continue - go back to condition
                IoState_resetStopStatus(state);
                fd->state = FRAME_STATE_WHILE_EVAL_CONDITION;
                break;
            }

            if (state->stopStatus == MESSAGE_STOP_STATUS_RETURN) {
                // Return - route through CONTINUE_CHAIN so method
                // frames can catch it (sets result = returnValue)
                fd->state = FRAME_STATE_CONTINUE_CHAIN;
                break;
            }

            // Normal - loop back to condition
            fd->state = FRAME_STATE_WHILE_EVAL_CONDITION;
            break;
        }

        // ============================================================
        // LOOP (infinite) STATE MACHINE
        // ============================================================

        case FRAME_STATE_LOOP_EVAL_BODY: {
            // For first iteration, just push body frame
            // For subsequent iterations, we arrive here after body returns

            // Check if this is first iteration (lastResult is NULL)
            if (fd->controlFlow.loopInfo.lastResult == NULL) {
                // Mark that we've started (use a non-null value)
                fd->controlFlow.loopInfo.lastResult = state->ioNil;

                // Fast path: body is a cached literal
                if (BODY_IS_CACHED_LITERAL(fd->controlFlow.loopInfo.bodyMsg)) {
                    fd->result = CACHED_LITERAL_RESULT(fd->controlFlow.loopInfo.bodyMsg);
                    fd->state = FRAME_STATE_LOOP_AFTER_BODY;
                    break;
                }

                // First iteration - push body frame
                IoEvalFrame *bodyFrame = IoState_pushFrame_(state);
                IoEvalFrameData *bodyFd = FRAME_DATA(bodyFrame);
                bodyFd->message = fd->controlFlow.loopInfo.bodyMsg;
                bodyFd->target = fd->locals;
                bodyFd->locals = fd->locals;
                bodyFd->cachedTarget = fd->locals;
                bodyFd->state = FRAME_STATE_START;
                bodyFd->passStops = 1;

                fd->state = FRAME_STATE_LOOP_AFTER_BODY;
                break;
            }

            // Should not reach here - use LOOP_AFTER_BODY instead
            fd->state = FRAME_STATE_LOOP_AFTER_BODY;
            break;
        }

        loop_after_body:
        case FRAME_STATE_LOOP_AFTER_BODY: {
            IoState_trimLoopRetains_(state, fd);
            // Body has been evaluated
            fd->controlFlow.loopInfo.lastResult = fd->result;

            // Check for break
            if (state->stopStatus == MESSAGE_STOP_STATUS_BREAK) {
                IoState_resetStopStatus(state);
                fd->result = state->returnValue ? state->returnValue : state->ioNil;
                fd->state = FRAME_STATE_CONTINUE_CHAIN;
                break;
            }

            // Check for continue (just loop again)
            if (state->stopStatus == MESSAGE_STOP_STATUS_CONTINUE) {
                IoState_resetStopStatus(state);
            }

            // Check for return (propagate through CONTINUE_CHAIN)
            if (state->stopStatus == MESSAGE_STOP_STATUS_RETURN) {
                fd->state = FRAME_STATE_CONTINUE_CHAIN;
                break;
            }

            // Fast path: body is a cached literal
            if (BODY_IS_CACHED_LITERAL(fd->controlFlow.loopInfo.bodyMsg)) {
                fd->result = CACHED_LITERAL_RESULT(fd->controlFlow.loopInfo.bodyMsg);
                // Stay in LOOP_AFTER_BODY
                break;
            }

            // Loop again - push another body frame
            IoEvalFrame *bodyFrame = IoState_pushFrame_(state);
            IoEvalFrameData *bodyFd = FRAME_DATA(bodyFrame);
            bodyFd->message = fd->controlFlow.loopInfo.bodyMsg;
            bodyFd->target = fd->locals;
            bodyFd->locals = fd->locals;
            bodyFd->cachedTarget = fd->locals;
            bodyFd->state = FRAME_STATE_START;
            bodyFd->passStops = 1;

            // Stay in LOOP_AFTER_BODY to handle next iteration
            break;
        }

        // ============================================================
        // FOR LOOP STATE MACHINE
        // ============================================================

        case FRAME_STATE_FOR_EVAL_SETUP:
            // Note: Currently unused - for primitive evaluates setup synchronously
            // and jumps directly to FOR_EVAL_BODY. This case exists for potential
            // future async setup evaluation.
            fd->state = FRAME_STATE_FOR_EVAL_BODY;
            break;

        case FRAME_STATE_FOR_EVAL_BODY: {
            // Check if we need to initialize or continue
            if (!fd->controlFlow.forInfo.initialized) {
                // First time - just evaluate body for first iteration
                fd->controlFlow.forInfo.initialized = 1;

                // Check if we should even start
                double i = fd->controlFlow.forInfo.currentValue;
                double end = fd->controlFlow.forInfo.endValue;
                double incr = fd->controlFlow.forInfo.increment;

                if ((incr > 0 && i > end) || (incr < 0 && i < end)) {
                    // Range is empty, return nil
                    fd->result = state->ioNil;
                    fd->state = FRAME_STATE_CONTINUE_CHAIN;
                    break;
                }

                // Set the counter variable (`repeat` without an index has none)
                if (fd->controlFlow.forInfo.counterName) {
                int numRetains = Stack_count(state->currentIoStack);
                IoObject *num = IoState_numberWithDouble_(state, i);
#ifdef COLLECTOR_USE_REFCOUNT
                // Opt-in to RC tracking for for-loop counter Numbers
                ((CollectorMarker *)num)->refCount = 1;
#endif
                IoObject_setSlot_to_(fd->locals,
                    fd->controlFlow.forInfo.counterName, num);
                // Counter is now reachable via PHash slot; drop its retain
                IoState_dropNumberRetain_(state, num, numRetains);
                }

                // Fast path: body is a cached literal — run entire loop inline
                if (BODY_IS_CACHED_LITERAL(fd->controlFlow.forInfo.bodyMsg)) {
                    IoObject *cachedBody = CACHED_LITERAL_RESULT(fd->controlFlow.forInfo.bodyMsg);
                    if (state->hostPollCallback) {
                        // FOR_AFTER_BODY runs the rest; its loop can stop
                        // for a host poll, which this one can't.
                        fd->result = cachedBody;
                        fd->state = FRAME_STATE_FOR_AFTER_BODY;
                        break;
                    }
                    double loopIncr = fd->controlFlow.forInfo.increment;
                    double loopEnd = fd->controlFlow.forInfo.endValue;
                    IoSymbol *ctrName = fd->controlFlow.forInfo.counterName;
                    PHash *localSlots = IoObject_slots(fd->locals);
                    fd->controlFlow.forInfo.currentValue += loopIncr;
                    for (;;) {
                        double li = fd->controlFlow.forInfo.currentValue;
                        if ((loopIncr > 0 && li > loopEnd) || (loopIncr < 0 && li < loopEnd)) {
                            break;
                        }
                        if (!ctrName) {
                            fd->controlFlow.forInfo.currentValue += loopIncr;
                            continue;
                        }
#ifdef COLLECTOR_USE_REFCOUNT
                        IoObject *oldCtr1 = (IoObject *)PHash_at_(localSlots, ctrName);
#endif
                        {
                        int ctrRetains1 = Stack_count(state->currentIoStack);
                        IoObject *newCtr1 = IoState_numberWithDouble_(state, li);
#ifdef COLLECTOR_USE_REFCOUNT
                        ((CollectorMarker *)newCtr1)->refCount = 1;
#endif
                        IoObject_slots_at_put_(fd->locals, localSlots, ctrName, newCtr1);
                        // Counter is in PHash slot; drop its retain to
                        // prevent unbounded ioStack growth
                        IoState_dropNumberRetain_(state, newCtr1, ctrRetains1);
                        }
#ifdef COLLECTOR_USE_REFCOUNT
                        if (oldCtr1) {
                            Collector_value_removingRefTo_(state->collector, oldCtr1);
                            Collector_rcDrainFreeList_(state->collector);
                        }
#endif
                        fd->controlFlow.forInfo.currentValue += loopIncr;
                    }
                    fd->result = cachedBody;
                    fd->state = FRAME_STATE_CONTINUE_CHAIN;
                    break;
                }

                // Push body frame
                IoEvalFrame *bodyFrame = IoState_pushFrame_(state);
                IoEvalFrameData *bodyFd = FRAME_DATA(bodyFrame);
                bodyFd->message = fd->controlFlow.forInfo.bodyMsg;
                bodyFd->target = fd->locals;
                bodyFd->locals = fd->locals;
                bodyFd->cachedTarget = fd->locals;
                bodyFd->state = FRAME_STATE_START;
                bodyFd->passStops = 1;

                fd->state = FRAME_STATE_FOR_AFTER_BODY;
                break;
            }

            // Should not reach here
            fd->state = FRAME_STATE_FOR_AFTER_BODY;
            break;
        }

        for_after_body:
        case FRAME_STATE_FOR_AFTER_BODY: {
            IoState_trimLoopRetains_(state, fd);
            // Body has been evaluated
            fd->controlFlow.forInfo.lastResult = fd->result;

            // Check for break
            if (state->stopStatus == MESSAGE_STOP_STATUS_BREAK) {
                IoState_resetStopStatus(state);
                fd->result = state->returnValue ? state->returnValue : state->ioNil;
                fd->state = FRAME_STATE_CONTINUE_CHAIN;
                break;
            }

            // Check for continue
            if (state->stopStatus == MESSAGE_STOP_STATUS_CONTINUE) {
                IoState_resetStopStatus(state);
                // Fall through to increment and continue
            }

            // Check for return (propagate through CONTINUE_CHAIN)
            if (state->stopStatus == MESSAGE_STOP_STATUS_RETURN) {
                fd->state = FRAME_STATE_CONTINUE_CHAIN;
                break;
            }

            // Increment counter
            fd->controlFlow.forInfo.currentValue += fd->controlFlow.forInfo.increment;

            // Fast path: body is a cached literal — run remaining iterations
            // in a tight C loop, bypassing the eval loop overhead entirely.
            // This matches master's tight C for-loop performance.
            if (BODY_IS_CACHED_LITERAL(fd->controlFlow.forInfo.bodyMsg)) {
                IoObject *cachedBody = CACHED_LITERAL_RESULT(fd->controlFlow.forInfo.bodyMsg);
                double incr = fd->controlFlow.forInfo.increment;
                double end = fd->controlFlow.forInfo.endValue;
                IoSymbol *counterName = fd->controlFlow.forInfo.counterName;
                PHash *localSlots = IoObject_slots(fd->locals);

// Leave for the top of the eval loop when a host poll is due. This is
// before the increment, which is redone on the way back in.
#define FOR_LEAVE_IF_HOST_POLL_DUE() \
                    if (state->hostPollCallback && --state->hostPollCountdown <= 0) { \
                        fd->result = cachedBody; \
                        goto for_after_body_done; \
                    }

                for (;;) {
                    double i = fd->controlFlow.forInfo.currentValue;
                    if ((incr > 0 && i > end) || (incr < 0 && i < end)) {
                        fd->result = cachedBody;
                        fd->state = FRAME_STATE_CONTINUE_CHAIN;
                        goto for_after_body_done;
                    }
                    if (!counterName) {
                        FOR_LEAVE_IF_HOST_POLL_DUE();
                        fd->controlFlow.forInfo.currentValue += incr;
                        continue;
                    }
#ifdef COLLECTOR_USE_REFCOUNT
                    IoObject *oldCtr2 = (IoObject *)PHash_at_(localSlots, counterName);
#endif
                    {
                    int ctrRetains2 = Stack_count(state->currentIoStack);
                    IoObject *newCtr2 = IoState_numberWithDouble_(state, i);
#ifdef COLLECTOR_USE_REFCOUNT
                    ((CollectorMarker *)newCtr2)->refCount = 1;
#endif
                    IoObject_slots_at_put_(fd->locals, localSlots, counterName, newCtr2);
                    IoState_dropNumberRetain_(state, newCtr2, ctrRetains2);
                    }
#ifdef COLLECTOR_USE_REFCOUNT
                    if (oldCtr2) {
                        Collector_value_removingRefTo_(state->collector, oldCtr2);
                        Collector_rcDrainFreeList_(state->collector);
                    }
#endif
                    FOR_LEAVE_IF_HOST_POLL_DUE();
                    fd->controlFlow.forInfo.currentValue += incr;
                }
#undef FOR_LEAVE_IF_HOST_POLL_DUE
            }

            {
            double i = fd->controlFlow.forInfo.currentValue;
            double end = fd->controlFlow.forInfo.endValue;
            double incr = fd->controlFlow.forInfo.increment;

            // Check if we should continue
            if ((incr > 0 && i > end) || (incr < 0 && i < end)) {
                // Done - return last result
                fd->result = fd->controlFlow.forInfo.lastResult
                    ? fd->controlFlow.forInfo.lastResult
                    : state->ioNil;
                fd->state = FRAME_STATE_CONTINUE_CHAIN;
                break;
            }

            // Set the counter variable (direct PHash access since
            // slots are guaranteed to exist from for-loop setup)
            if (fd->controlFlow.forInfo.counterName) {
            int numRetains = Stack_count(state->currentIoStack);
            IoObject *num = IoState_numberWithDouble_(state, i);
#ifdef COLLECTOR_USE_REFCOUNT
            ((CollectorMarker *)num)->refCount = 1;
            IoObject *oldCtr3 = (IoObject *)PHash_at_(IoObject_slots(fd->locals),
                fd->controlFlow.forInfo.counterName);
#endif
            IoObject_slots_at_put_(fd->locals, IoObject_slots(fd->locals),
                fd->controlFlow.forInfo.counterName, num);
            // Counter is now reachable via PHash slot; drop its retain
            IoState_dropNumberRetain_(state, num, numRetains);
#ifdef COLLECTOR_USE_REFCOUNT
            if (oldCtr3) {
                Collector_value_removingRefTo_(state->collector, oldCtr3);
                Collector_rcDrainFreeList_(state->collector);
            }
#endif
            }

            // Push body frame for next iteration
            IoEvalFrame *bodyFrame = IoState_pushFrame_(state);
            IoEvalFrameData *bodyFd = FRAME_DATA(bodyFrame);
            bodyFd->message = fd->controlFlow.forInfo.bodyMsg;
            bodyFd->target = fd->locals;
            bodyFd->locals = fd->locals;
            bodyFd->cachedTarget = fd->locals;
            bodyFd->state = FRAME_STATE_START;
            bodyFd->passStops = 1;
            }

            // Stay in FOR_AFTER_BODY
            for_after_body_done:
            break;
        }

        // ============================================================
        // FOREACH STATE MACHINE (collection iteration)
        // ============================================================

        case FRAME_STATE_FOREACH_EVAL_BODY: {
            int idx = fd->controlFlow.foreachInfo.currentIndex;
            int size = fd->controlFlow.foreachInfo.collectionSize;
            int dir = fd->controlFlow.foreachInfo.direction;

            // Check bounds
            if (dir > 0 ? (idx >= size) : (idx < 0)) {
                // Done iterating
                fd->result = fd->controlFlow.foreachInfo.lastResult
                    ? fd->controlFlow.foreachInfo.lastResult
                    : state->ioNil;
                fd->state = FRAME_STATE_CONTINUE_CHAIN;
                break;
            }

            // Get element from collection
            IoObject *collection = fd->controlFlow.foreachInfo.collection;
            IoObject *mapSource = fd->controlFlow.foreachInfo.mapSource;
            IoObject *element = NULL;

            if (ISLIST(collection)) {
                List *list = IoList_rawList(collection);
                // Re-check size (list may have been mutated)
                int currentSize = (int)List_size(list);
                if (dir > 0 ? (idx >= currentSize) : (idx < 0)) {
                    fd->result = fd->controlFlow.foreachInfo.lastResult
                        ? fd->controlFlow.foreachInfo.lastResult
                        : state->ioNil;
                    fd->state = FRAME_STATE_CONTINUE_CHAIN;
                    break;
                }
                fd->controlFlow.foreachInfo.collectionSize = currentSize;

                if (mapSource) {
                    // Map iteration: keys list, look up value from map
                    IoSymbol *key = (IoSymbol *)List_at_(list, idx);
                    if (fd->controlFlow.foreachInfo.indexName) {
                        IoObject_setSlot_to_(fd->locals,
                            fd->controlFlow.foreachInfo.indexName, key);
                    }
                    element = IoMap_rawAt(mapSource, key);
                    if (!element) element = state->ioNil;
                } else {
                    element = (IoObject *)List_at_(list, idx);
                }
            } else if (ISSEQ(collection)) {
                // Sequence iteration: each element is a Number
                UArray *ua = IoSeq_rawUArray(collection);
                int currentSize = (int)UArray_size(ua);
                if (dir > 0 ? (idx >= currentSize) : (idx < 0)) {
                    fd->result = fd->controlFlow.foreachInfo.lastResult
                        ? fd->controlFlow.foreachInfo.lastResult
                        : state->ioNil;
                    fd->state = FRAME_STATE_CONTINUE_CHAIN;
                    break;
                }
                fd->controlFlow.foreachInfo.collectionSize = currentSize;
                element = UArray_isFloatType(ua)
                    ? IoState_numberWithDouble_(state, UArray_doubleAt_(ua, idx))
                    : IoState_numberWithDouble_(state, (double)UArray_longAt_(ua, idx));
            }

            if (!element) element = state->ioNil;

            // Set slot values
            if (fd->controlFlow.foreachInfo.isEach) {
                // "each" mode: send body message to element as target
            } else if (!mapSource) {
                // List/Seq iteration: set index and value slots
                if (fd->controlFlow.foreachInfo.indexName) {
                    int idxRetains = Stack_count(state->currentIoStack);
                    IoObject *idxNum = IoState_numberWithDouble_(state, idx);
                    IoObject_setSlot_to_(fd->locals,
                        fd->controlFlow.foreachInfo.indexName, idxNum);
                    IoState_dropNumberRetain_(state, idxNum, idxRetains);
                }
                if (fd->controlFlow.foreachInfo.valueName) {
                    IoObject_setSlot_to_(fd->locals,
                        fd->controlFlow.foreachInfo.valueName, element);
                }
            } else {
                // Map: value slot (indexName/key already set above)
                if (fd->controlFlow.foreachInfo.valueName) {
                    IoObject_setSlot_to_(fd->locals,
                        fd->controlFlow.foreachInfo.valueName, element);
                }
            }

            // Fast path: body is a cached literal — run remaining iterations
            // in a tight C loop for forward List iteration (not "each", not map).
            if (BODY_IS_CACHED_LITERAL(fd->controlFlow.foreachInfo.bodyMsg) &&
                ISLIST(collection) && !mapSource &&
                !fd->controlFlow.foreachInfo.isEach && dir > 0) {
                IoObject *cachedBody = CACHED_LITERAL_RESULT(fd->controlFlow.foreachInfo.bodyMsg);
                IoSymbol *indexName = fd->controlFlow.foreachInfo.indexName;
                IoSymbol *valueName = fd->controlFlow.foreachInfo.valueName;
                List *list = IoList_rawList(collection);

                // First iteration slots already set above, advance to next
                idx += dir;
                for (;;) {
                    int currentSize = (int)List_size(list);
                    if (idx >= currentSize) break;
                    IoObject *el = (IoObject *)List_at_(list, idx);
                    if (!el) el = state->ioNil;

                    if (indexName) {
                        int idxRetains2 = Stack_count(state->currentIoStack);
                        IoObject *idxNum2 = IoState_numberWithDouble_(state, idx);
                        IoObject_setSlot_to_(fd->locals, indexName, idxNum2);
                        IoState_dropNumberRetain_(state, idxNum2, idxRetains2);
                    }
                    if (valueName) {
                        IoObject_setSlot_to_(fd->locals, valueName, el);
                    }
                    idx++;
                }
                fd->controlFlow.foreachInfo.currentIndex = idx;
                fd->result = cachedBody;
                fd->state = FRAME_STATE_CONTINUE_CHAIN;
                break;
            }

            // Slower cached literal fallback (map, reverse, each)
            if (BODY_IS_CACHED_LITERAL(fd->controlFlow.foreachInfo.bodyMsg)) {
                fd->result = CACHED_LITERAL_RESULT(fd->controlFlow.foreachInfo.bodyMsg);
                fd->state = FRAME_STATE_FOREACH_AFTER_BODY;
                break;
            }

            // Push body frame
            IoEvalFrame *bodyFrame = IoState_pushFrame_(state);
            IoEvalFrameData *bodyFd = FRAME_DATA(bodyFrame);
            bodyFd->message = fd->controlFlow.foreachInfo.bodyMsg;
            if (fd->controlFlow.foreachInfo.isEach) {
                // "each": body runs with element as target
                bodyFd->target = element;
                bodyFd->locals = fd->locals;
                bodyFd->cachedTarget = element;
            } else {
                bodyFd->target = fd->locals;
                bodyFd->locals = fd->locals;
                bodyFd->cachedTarget = fd->locals;
            }
            bodyFd->state = FRAME_STATE_START;
            bodyFd->passStops = 1;

            fd->state = FRAME_STATE_FOREACH_AFTER_BODY;
            break;
        }

        foreach_after_body:
        case FRAME_STATE_FOREACH_AFTER_BODY: {
            IoState_trimLoopRetains_(state, fd);
            fd->controlFlow.foreachInfo.lastResult = fd->result;

            // Check for break
            if (state->stopStatus == MESSAGE_STOP_STATUS_BREAK) {
                IoState_resetStopStatus(state);
                fd->result = state->returnValue ? state->returnValue : state->ioNil;
                fd->state = FRAME_STATE_CONTINUE_CHAIN;
                break;
            }

            // Check for continue
            if (state->stopStatus == MESSAGE_STOP_STATUS_CONTINUE) {
                IoState_resetStopStatus(state);
                // Fall through to increment
            }

            // Check for return (propagate through CONTINUE_CHAIN)
            if (state->stopStatus == MESSAGE_STOP_STATUS_RETURN) {
                fd->state = FRAME_STATE_CONTINUE_CHAIN;
                break;
            }

            // Increment/decrement index
            fd->controlFlow.foreachInfo.currentIndex +=
                fd->controlFlow.foreachInfo.direction;

            // Go back to EVAL_BODY (checks bounds at top)
            fd->state = FRAME_STATE_FOREACH_EVAL_BODY;
            break;
        }

        // ============================================================
        // SORT STATES (List sortInPlaceBy)
        // ============================================================
        //
        // A bottom-up merge sort, set up by IoList_sortInPlaceBy. The
        // merge runs here until it needs to know which of two items goes
        // first, pushes a frame that calls the block with them, and takes
        // the answer up in SORT_AFTER_COMPARE. Since each comparison is an
        // ordinary frame, the block can wait, as any Io code can. The
        // list itself is written only at the end, so a block that raises
        // leaves it as it was.

        case FRAME_STATE_SORT_STEP: {
            List *src = IoList_rawList(fd->controlFlow.sortInfo.src);
            List *dst = IoList_rawList(fd->controlFlow.sortInfo.dst);
            int n = fd->controlFlow.sortInfo.n;
            int needCompare = 0;

            for (;;) {
                if (!fd->controlFlow.sortInfo.inPair) {
                    int lo = fd->controlFlow.sortInfo.lo;
                    int width = fd->controlFlow.sortInfo.width;

                    if (lo >= n) {
                        // The pass is over: what was written is the next source
                        IoObject *t = fd->controlFlow.sortInfo.src;
                        fd->controlFlow.sortInfo.src = fd->controlFlow.sortInfo.dst;
                        fd->controlFlow.sortInfo.dst = t;
                        src = IoList_rawList(fd->controlFlow.sortInfo.src);
                        dst = IoList_rawList(fd->controlFlow.sortInfo.dst);
                        // (doubling stops at n, which fits in an int)
                        width = width > n / 2 ? n : width * 2;
                        fd->controlFlow.sortInfo.width = width;
                        fd->controlFlow.sortInfo.lo = lo = 0;
                    }
                    if (width >= n) break;   // one run: sorted

                    fd->controlFlow.sortInfo.mid = lo + width < n ? lo + width : n;
                    fd->controlFlow.sortInfo.hi =
                        fd->controlFlow.sortInfo.mid + width < n
                            ? fd->controlFlow.sortInfo.mid + width : n;
                    fd->controlFlow.sortInfo.l = lo;
                    fd->controlFlow.sortInfo.r = fd->controlFlow.sortInfo.mid;
                    fd->controlFlow.sortInfo.k = lo;
                    fd->controlFlow.sortInfo.inPair = 1;
                }

                if (fd->controlFlow.sortInfo.l < fd->controlFlow.sortInfo.mid &&
                    fd->controlFlow.sortInfo.r < fd->controlFlow.sortInfo.hi) {
                    needCompare = 1;
                    break;
                }

                // One run is used up: the rest of the other follows as it is
                while (fd->controlFlow.sortInfo.l < fd->controlFlow.sortInfo.mid) {
                    List_at_put_(dst, fd->controlFlow.sortInfo.k++,
                                 List_at_(src, fd->controlFlow.sortInfo.l++));
                }
                while (fd->controlFlow.sortInfo.r < fd->controlFlow.sortInfo.hi) {
                    List_at_put_(dst, fd->controlFlow.sortInfo.k++,
                                 List_at_(src, fd->controlFlow.sortInfo.r++));
                }
                fd->controlFlow.sortInfo.lo = fd->controlFlow.sortInfo.hi;
                fd->controlFlow.sortInfo.inPair = 0;
            }

            if (!needCompare) {
                // Sorted, in src. The list is written here and nowhere
                // else: whatever happened to it meanwhile is replaced.
                IoObject *list = fd->controlFlow.sortInfo.list;
                List_copy_(IoList_rawList(list), src);
                IoObject_isDirty_(list, 1);
                fd->result = list;
                fd->state = FRAME_STATE_CONTINUE_CHAIN;
                break;
            }

            // Ask the block whether the right item goes before the left
            // one. Asked that way round, items the block does not order
            // stay in the order they were in.
            {
                IoMessage *callMsg = fd->controlFlow.sortInfo.callMsg;
                IoObject *block = fd->controlFlow.sortInfo.block;
                IoEvalFrame *cmpFrame;
                IoEvalFrameData *cmpFd;

                IoMessage_rawSetCachedResult_(IoMessage_rawArgAt_(callMsg, 0),
                    (IoObject *)List_at_(src, fd->controlFlow.sortInfo.r));
                IoMessage_rawSetCachedResult_(IoMessage_rawArgAt_(callMsg, 1),
                    (IoObject *)List_at_(src, fd->controlFlow.sortInfo.l));

                cmpFrame = IoState_pushFrame_(state);
                cmpFd = FRAME_DATA(cmpFrame);
                cmpFd->message = callMsg;
                cmpFd->target = block;
                cmpFd->locals = fd->locals;
                cmpFd->cachedTarget = block;
                cmpFd->state = FRAME_STATE_START;

                fd->state = FRAME_STATE_SORT_AFTER_COMPARE;
            }
            break;
        }

        case FRAME_STATE_SORT_AFTER_COMPARE: {
            List *src = IoList_rawList(fd->controlFlow.sortInfo.src);
            List *dst = IoList_rawList(fd->controlFlow.sortInfo.dst);
            IoObject *answer = fd->result;

            IoState_trimLoopRetains_(state, fd);

            if (answer && !ISFALSE(answer)) {
                List_at_put_(dst, fd->controlFlow.sortInfo.k++,
                             List_at_(src, fd->controlFlow.sortInfo.r++));
            } else {
                List_at_put_(dst, fd->controlFlow.sortInfo.k++,
                             List_at_(src, fd->controlFlow.sortInfo.l++));
            }
            fd->state = FRAME_STATE_SORT_STEP;
            break;
        }

#ifdef IO_CALLCC
        case FRAME_STATE_CALLCC_EVAL_BLOCK: {
            // Block body has finished evaluating
            // The result is in fd->result (set by RETURN handler)
            // This is the "normal return" path - continuation was not invoked

            // Move to continue chain
            fd->state = FRAME_STATE_CONTINUE_CHAIN;
            break;
        }
#endif

        // ============================================================
        // COROUTINE STATES
        // ============================================================

        case FRAME_STATE_CORO_WAIT_CHILD: {
            // Waiting for a child coroutine to complete.
            // When we get here, the child has finished and set fd->result.
            // Just continue the chain.
            fd->state = FRAME_STATE_CONTINUE_CHAIN;
            break;
        }

        case FRAME_STATE_CORO_YIELDED: {
            // Resumed after yield/resume. Continue where we left off.
            fd->state = FRAME_STATE_CONTINUE_CHAIN;
            break;
        }

        // ============================================================
        // DO STRING/MESSAGE/FILE STATE MACHINE (Phase 1: C stack elimination)
        // ============================================================

        case FRAME_STATE_DO_EVAL: {
            // Push frame to evaluate the compiled code
            IoEvalFrame *childFrame = IoState_pushFrame_(state);
            IoEvalFrameData *childFd = FRAME_DATA(childFrame);
            childFd->message = fd->controlFlow.doInfo.codeMessage;
            childFd->target = fd->controlFlow.doInfo.evalTarget;
            childFd->locals = fd->controlFlow.doInfo.evalLocals;
            childFd->cachedTarget = fd->controlFlow.doInfo.evalTarget;
            childFd->state = FRAME_STATE_START;

            fd->state = FRAME_STATE_DO_WAIT;
            break;
        }

        case FRAME_STATE_DO_WAIT: {
            // Child frame has returned, result is in fd->result
            // (set by RETURN handler when child completes)
            // Continue to next message in chain
            if (fd->controlFlow.doInfo.fixedResult) {
                fd->result = fd->controlFlow.doInfo.fixedResult;
            }
            if (fd->controlFlow.doInfo.removeProtoAfter) {
                IoObject_rawRemoveProto_(
                    fd->controlFlow.doInfo.evalTarget,
                    fd->controlFlow.doInfo.removeProtoAfter);
                fd->controlFlow.doInfo.removeProtoAfter = NULL;
            }
            fd->state = FRAME_STATE_CONTINUE_CHAIN;
            break;
        }

        } // end switch
    } // end while (unreachable due to while(1) and returns)

    return result;
}

/*cdoc State IoState_evalInFrame_(state, m, code, target, locals, fixedResult)
Lets a CFunction that has to evaluate Io code do it as an ordinary frame
rather than in a nested C eval loop, so the code can switch coroutines
(wait, yield, await). Only possible when the CFunction was activated
straight from the eval loop for message m; then the current frame is
turned into a DO_EVAL frame for code, and 1 is returned. The caller must
return immediately. The message's result is the code's result, or
fixedResult if one is given (`clone` returning the new object after its
init runs, `do` returning self).
*/
int IoState_evalInFrame_(IoState *state, IoMessage *m, IoMessage *code,
                         IoObject *target, IoObject *locals,
                         IoObject *fixedResult) {
    IoEvalFrame *frame = state->currentFrame;
    IoEvalFrameData *fd;

    if (!frame) return 0;
    fd = FRAME_DATA(frame);
    if (fd->message != m) return 0;

    fd->controlFlow.doInfo.codeMessage = code;
    fd->controlFlow.doInfo.evalTarget = target;
    fd->controlFlow.doInfo.evalLocals = locals;
    fd->controlFlow.doInfo.fixedResult = fixedResult;
    fd->controlFlow.doInfo.removeProtoAfter = NULL;
    fd->state = FRAME_STATE_DO_EVAL;
    state->needsControlFlowHandling = 1;
    return 1;
}

/*cdoc State IoState_isEvalLoopRunning_(state, m)
True if the eval loop's current frame is running `m`, i.e. the CFunction
asking was called directly from the loop and may use IoState_evalInFrame_.
*/
int IoState_isEvalLoopRunning_(IoState *state, IoMessage *m) {
    IoEvalFrame *frame = state->currentFrame;
    return frame && FRAME_DATA(frame)->message == m;
}

/*cdoc State IoState_evalInFrame_removingProto_(state, m, code, target, locals, fixedResult, proto)
IoState_evalInFrame_, and when the code is done, takes `proto` off
`target`'s protos. The proto is also removed if an error unwinds the
frame first. For lexicalDo, which lends the receiver the caller's scope
only while its code runs.
*/
int IoState_evalInFrame_removingProto_(IoState *state, IoMessage *m,
                                       IoMessage *code, IoObject *target,
                                       IoObject *locals, IoObject *fixedResult,
                                       IoObject *proto) {
    if (!IoState_evalInFrame_(state, m, code, target, locals, fixedResult)) {
        return 0;
    }
    FRAME_DATA(state->currentFrame)->controlFlow.doInfo.removeProtoAfter =
        proto;
    return 1;
}

/*cdoc State IoState_activateBlock_(state, callerFrame)
Activates a Block by building its locals + Call object and pushing a
new frame for the body. Block locals and Call are drawn from per-VM
pools to avoid per-call allocation, with ioStack retention around the
pool pop so a GC triggered before attachment can't sweep the fresh
object. A retain-pool mark is recorded on the new frame so every
temporary created during body execution is released when the block
returns, keeping long-running methods from leaking work buffers.

Argument binding uses pre-evaluated values from callerFd->argValues
when available (the common fast path); otherwise it falls back to
IoMessage_locals_valueArgAt_ in the sender's context, which does a
recursive eval — not stackless, but only taken for edge cases where
pre-eval was skipped (e.g. rest args, oddly-shaped special forms).
*/
static void IoState_activateBlock_(IoState *state, IoEvalFrame *callerFrame) {
    IoEvalFrameData *callerFd = FRAME_DATA(callerFrame);
    IoBlock *block = (IoBlock *)callerFd->slotValue;
    IoBlockData *blockData = (IoBlockData *)IoObject_dataPointer(block);

    if (state->profilerOn) {
        IoState_profilerEnter_(state, callerFrame, block, callerFd->message);
    }

    // DEBUG
    if (state->showAllMessages) {
        printf("ACTIVATING BLOCK (method call), body message: %s\n",
               blockData->message ? CSTRING(IoMessage_name(blockData->message)) : "NULL");
        if (blockData->message && IOMESSAGEDATA(blockData->message)->next) {
            printf("  ... with next: %s\n", CSTRING(IoMessage_name(IOMESSAGEDATA(blockData->message)->next)));
        }
    }

    // Push retain pool BEFORE creating block locals/call objects.
    // Everything created during block activation and body execution
    // lands above this mark. When the block returns, the pool is
    // popped (keeping only the result), releasing temporaries from
    // the ioStack so GC can collect unreferenced objects.
    uintptr_t retainPoolMark = IoState_pushRetainPool(state);

    // Create or reuse block locals
    IoObject *blockLocals;
    PHash *bslots;
    if (state->blockLocalsPoolSize > 0) {
        // Reuse pooled blockLocals (already has PHash allocated)
        blockLocals = state->blockLocalsPool[--state->blockLocalsPoolSize];
        IoObject_localsEscaped_(blockLocals, 0);
        // Push onto ioStack so GC can reach it. Without this,
        // the blockLocals is unreachable between pool removal and
        // frame attachment — any GC triggered by IoCall_with or
        // argument evaluation would sweep it.
        IoState_stackRetain_(state, blockLocals);
        bslots = IoObject_slots(blockLocals);
        PHash_clean(bslots);
    } else {
        blockLocals = IOCLONE(state->localsProto);
        IoObject_isLocals_(blockLocals, 1);
        IoObject_localsEscaped_(blockLocals, 0);
        IoObject_createSlotsIfNeeded(blockLocals);
        bslots = IoObject_slots(blockLocals);
    }


    // Determine scope
    IoObject *scope =
        blockData->scope ? blockData->scope : callerFd->target;

    // Create or reuse Call object
    IoCall *callObject;
    if (state->callPoolSize > 0) {
        // Reuse pooled Call (already a valid collector object with
        // allocated IoCallData). Just reset the fields.
        callObject = state->callPool[--state->callPoolSize];
        IoState_stackRetain_(state, callObject);
    } else {
        // Allocate new Call via IOCLONE
        callObject = IOCLONE(state->callProto);
    }
    {
        IoCallData *cd = (IoCallData *)IoObject_dataPointer(callObject);
        cd->sender = callerFd->locals;
        cd->target = callerFd->target;
        cd->message = callerFd->message;
        cd->slotContext = callerFd->slotContext;
        cd->activated = block;
        cd->coroutine = state->currentCoroutine;
        cd->stopStatus = MESSAGE_STOP_STATUS_NORMAL;
        cd->senderMadeTailCall = 0;
    }

    PHash_at_put_(bslots, state->callSymbol, callObject);
    PHash_at_put_(bslots, state->selfSymbol, scope);
    PHash_at_put_(bslots, state->updateSlotSymbol,
                  state->localsUpdateSlotCFunc);


    // Bind arguments
    // Named formal parameters are pre-evaluated by the eval loop
    // (stored in callerFd->argValues). This eliminates C stack
    // re-entrancy for the common case.
    List *argNames = blockData->argNames;
    IoMessage *m = callerFd->message;
    int argCount = IoMessage_argCount(m);

    LIST_FOREACH(argNames, i, name,
                 IoObject *arg;
                 if ((int)i < argCount) {
                     // Use pre-evaluated value if available
                     if (callerFd->argValues &&
                         (int)i < callerFd->argCount &&
                         callerFd->argValues[(int)i] != NULL) {
                         arg = callerFd->argValues[(int)i];
                     } else {
                         // Fallback: evaluate in sender's context (recursive)
                         arg = IoMessage_locals_valueArgAt_(
                             m, callerFd->locals, (int)i);
                     }
                 } else {
                     // Unbound params (fewer args than params) default to nil
                     arg = state->ioNil;
                 }
                 IoObject_setSlot_to_(blockLocals, name, arg););

    // Mark these as unreferenced for potential recycling
    IoObject_isReferenced_(blockLocals, 0);
    IoObject_isReferenced_(callObject, 0);

    // Push new frame for block body evaluation
    IoEvalFrame *blockFrame = IoState_pushFrame_(state);
    IoEvalFrameData *blockFd = FRAME_DATA(blockFrame);
    blockFd->message = blockData->message;
    blockFd->target = blockLocals;
    blockFd->locals = blockLocals;
    blockFd->cachedTarget = blockLocals;
    blockFd->state = FRAME_STATE_START;
    blockFd->call = callObject;
    blockFd->blockLocals = blockLocals;
    blockFd->passStops = blockData->passStops;
    blockFd->retainPoolMark = retainPoolMark;

    // Caller frame will wait for block frame to return
    // Keep callerFrame in ACTIVATE state - when blockFrame returns,
    // the RETURN handler will move callerFrame to CONTINUE_CHAIN
}

/*cdoc State IoState_activateBlockTCO_(state, blockFrame)
Tail-call variant of activateBlock_ that rebinds the current block's
frame in place instead of pushing a new one. This is what keeps
tail-recursive Io code from growing the frame chain — factorial in
accumulator style runs at constant frame depth regardless of input.

The locals of the method making the call are not returned to the pool
here: they are the new Call's sender (the `?` operator's "m" slot on
the sender is read during relayStopStatus, and a method evaluates its
own arguments there), and pooling would clear them. They are released
at the next tail call in this frame or when the frame returns, by
IoState_releaseTailCallers_; what this function releases is the caller
before that one, if there is one. Leaves the frame in
FRAME_STATE_START; the caller restarts the eval loop on it.
*/
static void IoState_activateBlockTCO_(IoState *state, IoEvalFrame *blockFrame) {
    IoEvalFrameData *blockFd = FRAME_DATA(blockFrame);
    IoBlock *block = (IoBlock *)blockFd->slotValue;
    IoBlockData *blockData = (IoBlockData *)IoObject_dataPointer(block);

    if (state->profilerOn) {
        // The frame still holds the Call of the method making the tail
        // call: charge it, and close its total, before the new one starts
        IoState_profilerEnter_(state, blockFrame, block, blockFd->message);
        IoState_profilerLeave_(state, blockFrame);
    }

    // The locals of the method making the call (blockFd->blockLocals)
    // stay as they are: the new Call below has them as its sender.

    // Create or reuse block locals for the tail-called block
    IoObject *blockLocals;
    PHash *bslots;
    if (state->blockLocalsPoolSize > 0) {
        blockLocals = state->blockLocalsPool[--state->blockLocalsPoolSize];
        IoObject_localsEscaped_(blockLocals, 0);
        IoState_stackRetain_(state, blockLocals);
        bslots = IoObject_slots(blockLocals);
        PHash_clean(bslots);
    } else {
        blockLocals = IOCLONE(state->localsProto);
        IoObject_isLocals_(blockLocals, 1);
        IoObject_localsEscaped_(blockLocals, 0);
        IoObject_createSlotsIfNeeded(blockLocals);
        bslots = IoObject_slots(blockLocals);
    }

    // Determine scope
    IoObject *scope =
        blockData->scope ? blockData->scope : blockFd->target;

    // Create or reuse Call object
    IoCall *callObject;
    if (state->callPoolSize > 0) {
        callObject = state->callPool[--state->callPoolSize];
        IoState_stackRetain_(state, callObject);
    } else {
        callObject = IOCLONE(state->callProto);
    }
    {
        IoCallData *cd = (IoCallData *)IoObject_dataPointer(callObject);
        cd->sender = blockFd->locals;
        cd->target = blockFd->target;
        cd->message = blockFd->message;
        cd->slotContext = blockFd->slotContext;
        cd->activated = block;
        cd->coroutine = state->currentCoroutine;
        cd->stopStatus = MESSAGE_STOP_STATUS_NORMAL;
        // The sender is finished once this call is made: see
        // IoState_releaseTailCallers_
        cd->senderMadeTailCall = (blockFd->locals == blockFd->blockLocals);
    }

    PHash_at_put_(bslots, state->callSymbol, callObject);
    PHash_at_put_(bslots, state->selfSymbol, scope);
    PHash_at_put_(bslots, state->updateSlotSymbol,
                  state->localsUpdateSlotCFunc);

    // Bind arguments (same as activateBlock_)
    List *argNames = blockData->argNames;
    IoMessage *m = blockFd->message;
    int argCount = IoMessage_argCount(m);

    LIST_FOREACH(argNames, i, name,
                 IoObject *arg;
                 if ((int)i < argCount) {
                     if (blockFd->argValues &&
                         (int)i < blockFd->argCount &&
                         blockFd->argValues[(int)i] != NULL) {
                         arg = blockFd->argValues[(int)i];
                     } else {
                         arg = IoMessage_locals_valueArgAt_(
                             m, blockFd->locals, (int)i);
                     }
                 } else {
                     // Unbound params (fewer args than params) default to nil
                     arg = state->ioNil;
                 }
                 IoObject_setSlot_to_(blockLocals, name, arg););

    IoObject_isReferenced_(blockLocals, 0);
    IoObject_isReferenced_(callObject, 0);

    // The method making this tail call may itself have been reached by a
    // tail call. The method that made that one has then nothing left to
    // do, and is reachable only as the sender of this method's Call.
    // Release it, and make this method's sender the nearest method still
    // waiting for a result. Without this a tail-recursive method kept
    // every one of its activations (see IoState_releaseTailCallers_).
    //
    // Only when nothing can look at this method's Call from here on,
    // since its sender is what changes:
    // - nothing kept a reference to the Call or to this method's locals;
    // - neither is the target of the call (Call delegateTo and
    //   delegateToMethod are methods of the Call, and read its sender);
    // - the method called can't reach it as `call sender call`, which is
    //   how resend, super and relayStopStatus find the call before
    //   theirs, nor evaluate an argument of this message, which may use
    //   `call` (a method passing its own arguments on). It can do neither
    //   without the word call in its code: IoState_blockReachesCall_;
    // - no argument of this message uses `call` either. resend and super,
    //   called by the method called, send this message again, which
    //   evaluates its arguments again in this method's locals.
    // What is left: a method that one calls in the ordinary way can walk
    // three senders up (`call sender call sender call sender`), and will
    // not find the released callers there.
    if (blockFd->call) {
        IoCallData *ocd = (IoCallData *)IoObject_dataPointer(blockFd->call);
        if (ocd->senderMadeTailCall &&
            !IoObject_localsEscaped(blockFd->call) &&
            blockFd->blockLocals &&
            !IoObject_localsEscaped(blockFd->blockLocals) &&
            blockFd->target != (IoObject *)blockFd->call &&
            blockFd->target != blockFd->blockLocals &&
            !IoState_blockReachesCall_(state, block) &&
            !IoState_argsReachCall_(state, m)) {
            int madeTailCall = ocd->senderMadeTailCall;
            // Kept: the target of this call (the new self), and the Call
            // whose stop status the frame reads when it returns
            ocd->sender = IoState_releaseTailCallers_(
                state, ocd->sender, &madeTailCall, blockFd->target, scope,
                (IoObject *)blockFd->savedCall);
            ocd->senderMadeTailCall = madeTailCall;
        }
    }

    // REUSE the current frame: replace context with the tail-called block
    blockFd->message = blockData->message;
    blockFd->target = blockLocals;
    blockFd->locals = blockLocals;
    blockFd->cachedTarget = blockLocals;
    blockFd->state = FRAME_STATE_START;
    blockFd->call = callObject;
    blockFd->blockLocals = blockLocals;
    blockFd->passStops = blockData->passStops;

    // Free pre-evaluated args from the previous call
    if (blockFd->argValues) {
        if (blockFd->argValues != blockFd->inlineArgs) {
            io_free(blockFd->argValues);
        }
        blockFd->argValues = NULL;
    }
    blockFd->argCount = 0;
    blockFd->currentArgIndex = 0;
    blockFd->result = NULL;
    blockFd->slotValue = NULL;
    blockFd->slotContext = NULL;

    // Everything the tail-called method needs is now reachable from the
    // frame: its locals (with its arguments), and its Call (with the
    // sender, the target and the block). Drop what the method that made
    // the call left on the retain stack, as its return would have. A
    // tail-recursive method otherwise kept every value it ever computed
    // there until the last call returned.
    {
        Stack *stack = state->currentIoStack;
        if (blockFd->retainPoolMark &&
            stack->lastMark == (intptr_t)blockFd->retainPoolMark) {
            Stack_clearTop(stack);
        }
    }

    // The frame is now in FRAME_STATE_START, and the caller (the ACTIVATE
    // case of the eval loop) breaks out and restarts on it. Don't set
    // state->needsControlFlowHandling here: that flag is for a CFunction
    // telling the loop it rearranged frames, and the loop clears it only
    // after a CFunction returns. Left set, it made the loop treat the
    // first CFunction of the tail-called body as having done that, so it
    // discarded the result and ran the CFunction a second time (#568).
}

/*cdoc State IoMessage_locals_performOn_iterative(self, locals, target)
Re-entrant entry point used when a CFunction (control flow primitive,
continuation invoke, etc.) needs to evaluate a sub-expression while
the outer eval loop is already running. Pushes a frame marked
isNestedEvalRoot, bumps state->nestedEvalDepth, and runs the eval
loop until that boundary frame finishes. The nested-root flag is
what IoState_unwindFramesForError_ and the empty-chain handlers key
off of to return control here rather than exiting the whole VM on
error or coroutine-stack exhaustion inside a nested eval.
*/
IoObject *IoMessage_locals_performOn_iterative(IoMessage *self,
                                               IoObject *locals,
                                               IoObject *target) {
    IoState *state = IOSTATE;

    // Io code that recurses through a C function (a sortInPlaceBy
    // comparison block that sorts again, say) nests an eval loop on the
    // C stack each time round. Frame depth doesn't catch it: the C stack
    // runs out long before maxFrameDepth frames, and that is a trap, not
    // an Io exception. Raising the error builds the exception in C, so
    // it does not come back through here.
    if (state->nestedEvalDepth >= state->maxNestedEvalDepth) {
        IoState_error_(state, self,
                       "Stack overflow: Io code called from C is nested more than %d deep",
                       state->maxNestedEvalDepth);
        return state->ioNil;
    }

    // Push initial frame
    IoEvalFrame *frame = IoState_pushFrame_(state);
    IoEvalFrameData *fd = FRAME_DATA(frame);
    fd->message = self;
    fd->target = target;
    fd->locals = locals;
    fd->cachedTarget = target;
    fd->state = FRAME_STATE_START;
    fd->isNestedEvalRoot = 1;  // Mark this frame as a nested eval boundary

    // Profiler: entered from the host with no eval loop running, so the
    // time since the last one ended was the host's
    if (state->profilerOn && state->nestedEvalDepth == 0) {
        IoState_profilerSkip_(state);
    }

    // Track nested eval depth so the eval loop knows to return when
    // hitting an isNestedEvalRoot boundary during stop-status unwinding
    state->nestedEvalDepth++;

    // Run evaluation loop - it will return when this frame (or the coroutine) completes
    IoObject *result = IoState_evalLoop_(state);

    state->nestedEvalDepth--;

    return result;
}
