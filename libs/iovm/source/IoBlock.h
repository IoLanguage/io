// metadoc Block copyright Steve Dekorte 2002
// metadoc Block license BSD revised

#ifndef IOBLOCK_DEFINED
#define IOBLOCK_DEFINED 1

#include "Common.h"
#include "List.h"
#include "IoObject.h"
#include "IoState.h"
#include "IoCall.h"
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ISBLOCK(self)                                                          \
    IoObject_hasCloneFunc_(self, (IoTagCloneFunc *)IoBlock_rawClone)

typedef IoObject IoBlock;

typedef struct {
    IoMessage *message;
    List *argNames;
    IoObject *scope; // if 0x0, then use target as the locals proto
    int passStops;
    int noSlice; // see Block setNoSlice
    // Whether the code can get at its own Call or locals as objects: 0 not
    // looked at yet, 1 no, 2 yes. See IoState_blockReachesCall_.
    int reachesCall;
    // Profiler (IoProfiler.c)
    double profSelfTime;          // seconds running its own code
    double profTotalTime;         // that, plus the methods it called
    unsigned long long profSteps; // eval loop steps in its own code
    unsigned long profCalls;
    IoSymbol *profName;           // the name it was last called by
} IoBlockData;

IoBlock *IoBlock_proto(void *state);
IoBlock *IoBlock_rawClone(IoBlock *self);
IoBlock *IoBlock_new(IoState *state);
void IoBlock_mark(IoBlock *self);
void IoBlock_free(IoBlock *self);
void IoBlock_message_(IoBlock *self, IoMessage *m);

// void IoBlock_writeToStream_(IoBlock *self, BStream *stream);
// void IoBlock_readFromStream_(IoBlock *self, BStream *stream);

// calling

IOVM_API IoObject *IoBlock_activate(IoBlock *self, IoObject *target,
                                    IoObject *locals, IoMessage *m,
                                    IoObject *slotContext);
IO_METHOD(IoBlock, print);

UArray *IoBlock_justCode(IoBlock *self);
IO_METHOD(IoBlock, code);
IO_METHOD(IoBlock, code_);

IO_METHOD(IoBlock, message);
IO_METHOD(IoBlock, setMessage);

IO_METHOD(IoBlock, argumentNames);
IO_METHOD(IoBlock, argumentNames_);

IO_METHOD(IoBlock, setScope_);
IO_METHOD(IoBlock, scope);

IO_METHOD(IoBlock, setPassStops_);
IO_METHOD(IoBlock, passStops);
IO_METHOD(IoBlock, noSlice);
IO_METHOD(IoBlock, setNoSlice_);
int IoBlock_rawNoSlice(IoBlock *self);

IO_METHOD(IoBlock, setProfilerOn);
IO_METHOD(IoBlock, profilerTime);
IO_METHOD(IoBlock, profilerTotalTime);
IO_METHOD(IoBlock, profilerCalls);
IO_METHOD(IoBlock, profilerSteps);
IO_METHOD(IoBlock, profilerName);
void IoBlock_rawResetProfilerTime(IoBlock *self);
int IoBlock_rawWasProfiled(IoBlock *self);

// lobby methods

IoObject *IoBlock_method(IoObject *target, IoObject *locals, IoMessage *m);
IoObject *IoObject_block(IoObject *target, IoObject *locals, IoMessage *m);

IO_METHOD(IoBlock, performOn);
IO_METHOD(IoBlock, call);

#ifdef __cplusplus
}
#endif
#endif
