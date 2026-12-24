// metadoc State copyright Steve Dekorte 2002, 2025
// metadoc State license BSD revised
/*cmetadoc State description
The eval loop's frame states for if, while, loop, for, foreach and
List sortInPlaceBy (IoState_iterative.c dispatches them here). Each
family is one function that takes the frame one step: it pushes a frame
for a condition or a body, or reads what that frame returned and moves
on. A loop's frame stays until the loop ends, so a long loop runs at
constant depth, and its retains are trimmed each iteration (below).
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
#include "IoState_controlFlow.h"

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
void IoState_recordLoopStart_(IoState *state) {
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

/*cdoc State IoState_stepIf_(state, fd)
The frame states of if: evaluate the condition, turn it into a boolean
if it is not one already, then evaluate the branch it chooses. When the
if ends its message chain, the branch replaces the if in this frame
instead of getting a frame of its own, so a method whose last message is
an if can still make a tail call from a branch.
*/
IOSTEP void IoState_stepIf_(IoState *state, IoEvalFrameData *fd) {
    switch (fd->state) {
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
    default:
        break;
    }
}

/*cdoc State IoState_stepWhile_(state, fd)
The frame states of while: evaluate the condition, turn it into a
boolean, and either evaluate the body and go round again or finish with
the last value of the body. break, continue and return stop or skip as
they do in Io.
*/
IOSTEP void IoState_stepWhile_(IoState *state, IoEvalFrameData *fd) {
    switch (fd->state) {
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
    default:
        break;
    }
}

/*cdoc State IoState_stepLoop_(state, fd)
The frame states of loop: evaluate the body again and again, until a
break or a return.
*/
IOSTEP void IoState_stepLoop_(IoState *state, IoEvalFrameData *fd) {
    switch (fd->state) {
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
    default:
        break;
    }
}

/*cdoc State IoState_stepFor_(state, fd)
The frame states of for: set the counter and evaluate the body for each
value of the range. A body that is a cached literal is not evaluated at
all, only the counter is stepped.
*/
IOSTEP void IoState_stepFor_(IoState *state, IoEvalFrameData *fd) {
    switch (fd->state) {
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
                    {
                    int ctrRetains1 = Stack_count(state->currentIoStack);
                    IoObject *newCtr1 = IoState_numberWithDouble_(state, li);
                    IoObject_slots_at_put_(fd->locals, localSlots, ctrName, newCtr1);
                    // Counter is in PHash slot; drop its retain to
                    // prevent unbounded ioStack growth
                    IoState_dropNumberRetain_(state, newCtr1, ctrRetains1);
                    }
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
                {
                int ctrRetains2 = Stack_count(state->currentIoStack);
                IoObject *newCtr2 = IoState_numberWithDouble_(state, i);
                IoObject_slots_at_put_(fd->locals, localSlots, counterName, newCtr2);
                IoState_dropNumberRetain_(state, newCtr2, ctrRetains2);
                }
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
        IoObject_slots_at_put_(fd->locals, IoObject_slots(fd->locals),
            fd->controlFlow.forInfo.counterName, num);
        // Counter is now reachable via PHash slot; drop its retain
        IoState_dropNumberRetain_(state, num, numRetains);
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
    default:
        break;
    }
}

/*cdoc State IoState_stepForeach_(state, fd)
The frame states of foreach over a List, a Map or a Sequence: set the
index and value slots and evaluate the body for each item.
*/
IOSTEP void IoState_stepForeach_(IoState *state, IoEvalFrameData *fd) {
    switch (fd->state) {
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
    default:
        break;
    }
}

/*cdoc State IoState_stepSort_(state, fd)
The frame states of List sortInPlaceBy: a bottom-up merge sort, set up
by IoList_sortInPlaceBy. The merge runs here until it needs to know
which of two items goes first, pushes a frame that calls the block with
them, and takes the answer up in SORT_AFTER_COMPARE. Since each
comparison is an ordinary frame, the block can wait, as any Io code
can. The list itself is written only at the end, so a block that raises
leaves it as it was.
*/
IOSTEP void IoState_stepSort_(IoState *state, IoEvalFrameData *fd) {
    switch (fd->state) {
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
    default:
        break;
    }
}
