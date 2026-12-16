
// metadoc State copyright Steve Dekorte 2002
// metadoc State license BSD revised

#ifndef IOSTATE_DEFINED
#define IOSTATE_DEFINED 1

#include "IoVMApi.h"

//#include "Collector.h"
#include "Stack.h"
#include "PointerHash.h"
#include "CHash.h"
#include "MainArgs.h"
#include "IoObject_struct.h"
#include "RandomGen.h"
#define COLLECTOROBJECTTYPE IoObjectData

#include "Collector.h"

#include "IoSeq.h"
#include "IoCoroutine.h"

#define IOMESSAGE_INLINE_PERFORM 1
//#define IO_BLOCK_LOCALS_RECYCLING 1
//#define IOSTATE_RECYCLING_ON 1
#define IOSTATE_DEFAULT_MAX_RECYCLED_OBJECTS 1000

#ifdef __cplusplus
extern "C" {
#endif

typedef struct IoState IoState;

#include "IoState_callbacks.h"

typedef IoObject *(IoStateProtoFunc)(void *);

struct IoState {
    RandomGen *randomGen;
    PointerHash *primitives;
    CHash *symbols;

    // coroutines

    IoObject *objectProto;
    IoObject *mainCoroutine;    // the object that represents the main "thread"
    IoObject *currentCoroutine; // the object whose coroutine is active
    Stack *currentIoStack;      // quick access to current coro's retain stack

    // quick access objects

    IoSymbol *activateSymbol;
    IoSymbol *callSymbol;
    IoSymbol *forwardSymbol;
    IoSymbol *noShufflingSymbol;
    IoSymbol *opShuffleSymbol;
    // IoSymbol *performSymbol;
    // IoSymbol *referenceIdSymbol;
    IoSymbol *semicolonSymbol;
    IoSymbol *selfSymbol;
    IoSymbol *setSlotSymbol;
    IoSymbol *setSlotWithTypeSymbol;
    IoSymbol *stackSizeSymbol;
    IoSymbol *typeSymbol;
    IoSymbol *updateSlotSymbol;



    IoSymbol *runTargetSymbol;
    IoSymbol *runMessageSymbol;
    IoSymbol *runLocalsSymbol;
    IoSymbol *parentCoroutineSymbol;
    IoSymbol *resultSymbol;
    IoSymbol *exceptionSymbol;

    IoObject *setSlotBlock;
    IoObject *localsUpdateSlotCFunc;
    IoObject *localsProto;

    IoMessage *asStringMessage;
    IoMessage *collectedLinkMessage;
    IoMessage *compareMessage;
    // IoMessage *doStringMessage;
    IoMessage *initMessage;
    IoMessage *mainMessage;
    IoMessage *nilMessage;
    IoMessage *opShuffleMessage;
    IoMessage *printMessage;
    IoMessage *referenceIdForObjectMessage;
    IoMessage *objectForReferenceIdMessage;
    IoMessage *runMessage;
    IoMessage *willFreeMessage;
    IoMessage *yieldMessage;
    IoMessage *didFinishMessage;
    IoMessage *asBooleanMessage;

    List *cachedNumbers;

    // Fast Number allocation: cached tag/proto + data block freelist
    IoTag *numberTag;
    IoObject *numberProto;
    #define NUMBER_DATA_POOL_MAX 512
    void *numberDataFreeList;
    int numberDataFreeListSize;

    // Block activation pools: pre-built blockLocals and Call objects
    // retained so GC won't collect them. Returned to pool on block return.
    #define BLOCK_LOCALS_POOL_MAX 256
    IoObject *blockLocalsPool[BLOCK_LOCALS_POOL_MAX];
    int blockLocalsPoolSize;

    // Cached Call tag/proto for inline allocation
    IoTag *callTag;
    IoObject *callProto;

    // Call object pool: reuses GC-managed Call objects across block activations
    #define CALL_POOL_MAX 256
    IoObject *callPool[CALL_POOL_MAX];
    int callPoolSize;

    // singletons

    IoObject *ioNil;
    IoObject *ioTrue;
    IoObject *ioFalse;

    // Flow control singletons

    IoObject *ioNormal;
    IoObject *ioBreak;
    IoObject *ioContinue;
    IoObject *ioReturn;
    IoObject *ioEol;

    // garbage collection

    Collector *collector;
    IoObject *lobby;
    IoObject *core;

    // recycling

    List *recycledObjects;
    size_t maxRecycledObjects;

    // startup environment

    MainArgs *mainArgs;

    // current execution state

    int stopStatus;
    void *returnValue;

    // iterative evaluation frame stack (for continuations)
    // IoEvalFrame is typedef IoObject, so this is IoObject *
    IoObject *currentFrame;            // Top of the evaluation frame stack
    int frameDepth;                    // Current frame depth
    int maxFrameDepth;                 // Maximum allowed frame depth

    // Frame object pool — reuses GC-managed IoEvalFrame objects
    // Pooled frames remain valid collector objects, just parked for reuse.
    #define FRAME_POOL_SIZE 256
    #define IOSTATE_HOST_POLL_INTERVAL 1024
    #define IOSTATE_SANDBOX_TIME 1
    #define IOSTATE_SANDBOX_MESSAGES 2
    IoObject *framePool[FRAME_POOL_SIZE];
    int framePoolCount;

    // Control flow handling flag (for non-reentrant primitives)
    int needsControlFlowHandling;      // Set by primitives that modify frame state
#ifdef IO_CALLCC
    int continuationInvoked;           // Set when a continuation replaces the frame stack
#endif
    int nestedEvalDepth;               // Depth of nested eval loops (for IoCoroutine_try)
    int maxNestedEvalDepth;            // Most eval loops that may be nested on the C stack

    // Slot mutation counter for inline cache invalidation.
    // Incremented whenever what a slot lookup finds could change: a slot
    // is added to or removed from an object that is some object's proto,
    // a proto list changes, or an object becomes another (see
    // IoObject_lookupChanged). Changing the value of an existing slot
    // doesn't count. The lookup cache on a message stores the version it
    // was filled at; a mismatch means the entry can't be trusted.
    uint64_t slotVersion;

    // Error handling flag - set when IoState_error_ is called.
    // Helper functions check this and return early. The eval loop
    // checks it after CFunction returns and unwinds frames.
    int errorRaised;

    // embedding

    void *callbackContext;
    IoStateBindingsInitCallback *bindingsInitCallback;
    IoStatePrintCallback *printCallback;
    IoStateExceptionCallback *exceptionCallback;
    IoStateExitCallback *exitCallback;
    IoStateActiveCoroCallback *activeCoroCallback;

    // debugger

    int debugOn;
    IoObject *debugger;
    IoMessage *vmWillSendMessage;

    // SandBox limits

    int messageCountLimit;
    int messageCount;
    double timeLimit;
    double endTime;
    int sandboxExceeded;   // 0, or IOSTATE_SANDBOX_TIME / _MESSAGES once a limit is hit
    int sandboxPollSpan;   // steps counted off at the next host poll

    // exiting

    int shouldExit;
    int exitResult;

    int receivedSignal;
    int showAllMessages;

    // Host poll: when hostPollCallback is set, the eval loop calls it
    // between steps, every IOSTATE_HOST_POLL_INTERVAL steps (the callback
    // may lower hostPollCountdown to be called sooner). It may raise an
    // error or switch the current coroutine. The browser host uses it to
    // give the page a turn during long-running code, and to interrupt it.
    // A callback that parks the running coroutine wherever it stands should
    // ask IoState_isInNoSliceMethod first (IoState_eval.h).
    void (*hostPollCallback)(struct IoState *);
    int hostPollCountdown;
    // Profiler (IoProfiler.c). While profilerOn, the eval loop charges the
    // time and the steps since the last charge to the method that was
    // running, at each method call, each return and each coroutine switch.
    int profilerOn;
    double profilerLastTime;
    unsigned long long profilerSteps;     // eval loop steps, counted always
    unsigned long long profilerLastSteps;
    double profilerTopTime;               // charged outside any method
    unsigned long long profilerTopSteps;
    double profilerFreedTime;             // charged to Blocks since collected
    unsigned long long profilerFreedSteps;
    double profilerIdleTime;              // asleep, or outside the eval loop
    double profilerCollectTime;           // spent collecting garbage
    double profilerLastCollect;           // the collector's own total at the last charge
    double profilerClockCost;             // what one reading of the clock takes
    unsigned long long profilerCharges;   // readings taken

    // Counts Coroutine resume: a host can tell whether the running
    // coroutine has switched of its own accord since it last looked.
    unsigned int coroutineResumeCount;

    // CHash *profiler;
};

#define IOSTATE_STRUCT_DEFINED

// setup

IOVM_API IoState *IoState_new(void);
IOVM_API void IoState_new_atAddress(void *address);
IOVM_API void IoState_init(IoState *self);

void IoState_setupQuickAccessSymbols(IoState *self);
void IoState_setupCachedMessages(IoState *self);
void IoState_setupSingletons(IoState *self);
void IoState_registerProtoWithFunc_(IoState *self, IoObject *proto,
                                    const char *v);

// setup tags

IOVM_API void IoState_registerProtoWithId_(IoState *self, IoObject *proto,
                                           const char *v);
IOVM_API IoObject *IoState_protoWithId_(IoState *self, const char *v);

IOVM_API IoObject *IoState_protoWithName_(IoState *self, const char *name);

IOVM_API void IoState_done(IoState *self);
IOVM_API void IoState_free(IoState *self);

// lobby

IOVM_API IoObject *IoState_lobby(IoState *self);
IOVM_API void IoState_setLobby_(IoState *self, IoObject *obj);

// command line

IOVM_API void IoState_argc_argv_(IoState *self, int argc, const char *argv[]);
IOVM_API void IoState_runCLI(IoState *self);

// store

IOVM_API IoObject *IoState_objectWithPid_(IoState *self, PID_TYPE pid);
IOVM_API int IoState_exitResult(IoState *self);

// Check for pre-evaluated argument in the current eval frame.
// Returns the pre-evaluated value if available, NULL otherwise.
// Defined in IoState_iterative.c to avoid circular IoEvalFrame.h include.
IOVM_API IoObject *IoState_preEvalArgAt_(IoState *self, IoMessage *msg, int n);

#include "IoState_coros.h"
#include "IoState_debug.h"
#include "IoState_eval.h"
#include "IoState_symbols.h"
#include "IoState_exceptions.h"
#include "IoState_inline.h"

#ifdef __cplusplus
}
#endif
#endif
