//--metadoc State copyright Steve Dekorte 2002
//--metadoc State license BSD revised

/*cmetadoc State description
Glue between IoState and the currently-running coroutine. Only three
responsibilities live here: track which IoCoroutine is "current",
swap the retain stack to match, and expose an IoState_yield entry
point that evaluates the cached yield message. Under the stackless
design coroutine switches do not swap C stacks — the switch is
expressed as a frame transition in IoState_iterative.c — but the
retain-stack pointer still has to move so each coroutine has its own
GC root set.
*/

#include "IoState.h"
#include "IoObject.h"
#include "IoCoroutine.h"
#include "IoEvalFrame.h"

/*cdoc State IoState_regrayCoroutine_(self, coroutine, frame)
For incremental collection. The evaluator changes a coroutine and its
frames (which frame is on top, what each holds) without the write
barrier, so a coroutine that runs while a cycle is marking has to be
traversed again before the cycle frees anything. Grays the coroutine
and every frame from frame down its parent chain, black or not.
*/
static void IoState_regrayCoroutine_(IoState *self, IoObject *coroutine,
                                     IoObject *frame) {
    Collector *collector = self->collector;
    Collector_regray_(collector, coroutine);
    while (frame) {
        Collector_regray_(collector, frame);
        frame = FRAME_DATA(frame)->parent;
    }
}

/*cdoc State IoState_collectorRescan_(state)
The collector's rescanFunc: called when a cycle starts and before it
frees anything. Grays the running coroutine and its frames again.
Coroutines that ran earlier in the cycle were grayed when they stopped
running (IoState_setCurrentCoroutine_).
*/
void IoState_collectorRescan_(void *state) {
    IoState *self = (IoState *)state;
    IoObject *coroutine = self->currentCoroutine;
    if (!coroutine) return;
    IoState_regrayCoroutine_(self, coroutine,
                             self->currentFrame
                                 ? self->currentFrame
                                 : IoCoroutine_rawFrameStack(coroutine));
}

IoObject *IoState_currentCoroutine(IoState *self) {
    return self->currentCoroutine;
}

/*cdoc State IoState_collectorMissed_(parent, child)
The collector's missedFunc, called in check mode (Collector setChecking)
for each object the collector would have freed though a traversed
object still refers to it: a store the write barrier missed. Writes
the two kinds of object to stderr, which is enough to find the
primitive or evaluator path that made the store.
*/
void IoState_collectorMissed_(void *parent, void *child) {
    IoObject *p = (IoObject *)parent;
    IoObject *c = (IoObject *)child;
    fprintf(stderr, "Collector check: a %s refers to a %s it had not marked\n",
            IoObject_tag(p) ? IoTag_name(IoObject_tag(p)) : "?",
            IoObject_tag(c) ? IoTag_name(IoObject_tag(c)) : "?");
}

/*cdoc State IoState_setCurrentCoroutine_(self, coroutine)
Switches the VM's active coroutine: points state->currentCoroutine at
it, swaps state->currentIoStack to the coroutine's retain stack so
subsequent stackRetain calls protect that coroutine's locals, and
tells the collector which marker to use as a GC root before sweeping.
Must be called every time the iterative evaluator transitions from
one coroutine's frame chain to another's.
*/
void IoState_setCurrentCoroutine_(IoState *self, IoObject *coroutine) {
    // Profiler: what ran up to here belongs to the coroutine being left
    if (self->profilerOn) IoState_profilerCharge_(self, self->currentFrame);
    // A cycle in progress may have traversed the coroutine being left,
    // and the frames it changed since: traverse them again.
    if (self->currentCoroutine && Collector_isMarking(self->collector)) {
        IoObject *leaving = self->currentCoroutine;
        IoState_regrayCoroutine_(self, leaving, self->currentFrame);
        IoState_regrayCoroutine_(self, leaving,
                                 IoCoroutine_rawFrameStack(leaving));
    }
    self->currentCoroutine = coroutine;
    self->currentIoStack = IoCoroutine_rawIoStack(coroutine);
    Collector_setMarkBeforeSweepValue_(self->collector, coroutine);
}

/*cdoc State IoState_yield(self)
Sends the cached yield message to the lobby, which bottoms out in the
coroutine yield primitive that parks the current coroutine and resumes
another. Called from C hosts that want to cooperatively pump the Io
scheduler between native callbacks.
*/
void IoState_yield(IoState *self) {
    IoMessage_locals_performOn_(self->yieldMessage, self->lobby, self->lobby);
}
