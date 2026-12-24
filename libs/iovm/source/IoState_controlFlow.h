// metadoc State copyright Steve Dekorte 2002, 2025
// metadoc State license BSD revised

// The frame states of control flow (IoState_controlFlow.c), for the
// eval loop in IoState_iterative.c.

#ifndef IOSTATE_CONTROLFLOW_DEFINED
#define IOSTATE_CONTROLFLOW_DEFINED 1

#include "IoState.h"
#include "IoEvalFrame.h"

void IoState_recordLoopStart_(IoState *state);

// The eval loop runs these on every step of a loop. Link-time
// optimisation inlines them there, as when they were cases of its switch:
// called, they made while and foreach about 10% slower.
#define IOSTEP __attribute__((always_inline))

IOSTEP void IoState_stepIf_(IoState *state, IoEvalFrameData *fd);
IOSTEP void IoState_stepWhile_(IoState *state, IoEvalFrameData *fd);
IOSTEP void IoState_stepLoop_(IoState *state, IoEvalFrameData *fd);
IOSTEP void IoState_stepFor_(IoState *state, IoEvalFrameData *fd);
IOSTEP void IoState_stepForeach_(IoState *state, IoEvalFrameData *fd);
IOSTEP void IoState_stepSort_(IoState *state, IoEvalFrameData *fd);

#endif
