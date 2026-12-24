// metadoc Collector copyright Steve Dekorte, 2006
// metadoc Collector license BSD revised
// metadoc Collector description A tricolor collector using a Baker treadmill.

#ifndef Collector_DEFINED
#define Collector_DEFINED 1

#include "CollectorMarker.h"

#ifdef __cplusplus
extern "C" {
#endif

#define COLLECTOR_FOREACH(self, v, code)                                       \
    COLLECTMARKER_FOREACH(self->whites, v, code;);                             \
    COLLECTMARKER_FOREACH(self->grays, v, code;);                              \
    COLLECTMARKER_FOREACH(self->blacks, v, code;);

#define COLLECTOR_RECYCLE_FREED 1
// The collector is incremental: it marks a little at a time as the
// program allocates, so no single pause has to mark everything alive.
// Define this to go back to marking everything at once, for instance
// to tell whether a bug comes from incremental marking.
// #define COLLECTOR_USE_NONINCREMENTAL_MARK_SWEEP 1

typedef enum {
    COLLECTOR_INITIAL_WHITE,
    COLLECTOR_GRAY,
    COLLECTOR_INITIAL_BLACK,
    COLLECTOR_FREE
} CollectorColor;

typedef int(CollectorMarkFunc)(void *);
typedef void(CollectorWillFreeFunc)(void *);
typedef void(CollectorFreeFunc)(void *);
typedef int(CollectorCheckFunc)(void *);
typedef void(CollectorMissedFunc)(void *parent, void *child);

typedef struct {
    List *retainedValues;
    void *markBeforeSweepValue;

    int pauseCount;

    CollectorMarker *blacks;
    CollectorMarker *grays;
    CollectorMarker *whites;
    CollectorMarker *freed;

    float marksPerAlloc;
    float queuedMarks;

    size_t allocated;
    size_t allocatedSweepLevel;
    float allocatedStep;

    CollectorMarkFunc *markFunc;
    CollectorWillFreeFunc *willFreeFunc;
    CollectorFreeFunc *freeFunc;

    long clocksUsed;
    // Seconds spent in Collector_collect while timeCollections was set.
    // The Io Profiler sets it, to report collection apart from the code
    // that happened to be allocating when one ran.
    int timeCollections;
    double collectSeconds;
    size_t sweepCount;
    int debugOn;
    int safeMode;

    // Allocations since the last collection, and the least number that
    // starts the next one. The number that does is the larger of
    // allocsPerSweep and liveAfterSweep: see Collector_shouldCollect_.
    int newMarkerCount;
    int allocsPerSweep;
    size_t liveAfterSweep; // objects alive after the last collection

    // Incremental marking. marking is set while a cycle is in progress:
    // between its start and the sweep that ends it, black objects exist
    // and a reference stored into one must go through the write barrier
    // (Collector_value_addingRefTo_). rescanFunc is called with
    // rescanContext when a cycle starts and before it ends, to gray
    // again what the program changes without the barrier: for Io, the
    // running coroutines and their frames.
    int marking;
    int sweeping; // in sweepPhase, whose callbacks pop pauses
    int finishAttempts; // tries to end this cycle within a step
    CollectorDoFunc *rescanFunc;
    void *rescanContext;

    // Check mode (Collector setChecking): before freeing, look at every
    // black object for a reference to a white one, which would mean a
    // store the write barrier missed. Such objects are kept, counted and
    // reported. Slow: it marks everything alive again.
    int checking;
    size_t missedCount;
    CollectorMissedFunc *missedFunc;

    // Pause timing (Collector setTimesPauses): the longest time spent in
    // one call into the collector from the program.
    int timePauses;
    double longestPause;

#ifdef COLLECTOR_USE_REFCOUNT
    CollectorMarker **rcFreeList;
    size_t rcFreeCount;
    size_t rcFreeCapacity;
    int inSweep;
#endif
} Collector;

COLLECTOR_API Collector *Collector_new(void);
COLLECTOR_API void Collector_free(Collector *self);

COLLECTOR_API void Collector_check(Collector *self);
COLLECTOR_API void Collector_checkObjectPointers(
    Collector *self); // if not 0, then memory is hosed
COLLECTOR_API void Collector_checkObjectsWith_(Collector *self,
                                               CollectorCheckFunc *func);

COLLECTOR_API void Collector_setMarkBeforeSweepValue_(Collector *self, void *v);

// callbacks

COLLECTOR_API void Collector_setMarkFunc_(Collector *self,
                                          CollectorMarkFunc *func);
COLLECTOR_API void Collector_setWillFreeFunc_(Collector *self,
                                              CollectorWillFreeFunc *func);
COLLECTOR_API void Collector_setFreeFunc_(Collector *self,
                                          CollectorFreeFunc *func);

// marks per alloc

COLLECTOR_API void Collector_setMarksPerAlloc_(Collector *self, float n);
COLLECTOR_API float Collector_marksPerAlloc(Collector *self);

// marks per sweep

COLLECTOR_API void Collector_setAllocatedStep_(Collector *self, float n);
COLLECTOR_API float Collector_allocatedStep(Collector *self);

COLLECTOR_API void Collector_setAllocsPerSweep_(Collector *self, int n);
COLLECTOR_API float Collector_allocsPerSweep(Collector *self);

// incremental marking

COLLECTOR_API void Collector_setRescanFunc_(Collector *self,
                                            CollectorDoFunc *func,
                                            void *context);
COLLECTOR_API int Collector_isMarking(Collector *self);
COLLECTOR_API void Collector_setMissedFunc_(Collector *self,
                                            CollectorMissedFunc *func);
COLLECTOR_API void Collector_setChecking_(Collector *self, int b);
COLLECTOR_API size_t Collector_missedCount(Collector *self);
COLLECTOR_API void Collector_setTimesPauses_(Collector *self, int b);
COLLECTOR_API double Collector_longestPause(Collector *self);
COLLECTOR_API void Collector_resetLongestPause(Collector *self);

// debug

COLLECTOR_API void Collector_setDebug_(Collector *self, int b);
COLLECTOR_API void Collector_setSafeModeOn_(Collector *self, int b);

// retaining

COLLECTOR_API void *Collector_retain_(Collector *self, void *v);
COLLECTOR_API void Collector_stopRetaining_(Collector *self, void *v);
COLLECTOR_API void Collector_removeAllRetainedValues(Collector *self);

// adding

COLLECTOR_API CollectorMarker *Collector_newMarker(Collector *self);
COLLECTOR_API void Collector_addValue_(Collector *self, void *v);

// collection

COLLECTOR_API void Collector_initPhase(Collector *self);
COLLECTOR_API size_t Collector_sweep(Collector *self);
COLLECTOR_API size_t Collector_sweepPhase(Collector *self);
COLLECTOR_API void Collector_markPhase(Collector *self);

COLLECTOR_API size_t Collector_collect(Collector *self);
COLLECTOR_API size_t Collector_freeAllValues(Collector *self);

// changing colors

#define Collector_shouldMark_(self, v) Collector_makeGrayIfWhite_(self, v)
// void Collector_makeGrayIfWhite_(Collector *self, void *v);

// void Collector_makeWhite_(Collector *self, CollectorMarker *v);
// void Collector_makeGray_(Collector *self, CollectorMarker *v);
// void Collector_makeBlack_(Collector *self, CollectorMarker *v);

// int Collector_markerIsWhite_(Collector *self, CollectorMarker *m);
// int Collector_markerIsGray_(Collector *self, CollectorMarker *m);
// int Collector_markerIsBlack_(Collector *self, CollectorMarker *m);

COLLECTOR_API char *Collector_colorNameFor_(Collector *self, void *v);

// void *Collector_value_addingRefTo_(Collector *self, void *v, void *ref);

// pause/resume stack

COLLECTOR_API void Collector_pushPause(Collector *self);
COLLECTOR_API void Collector_popPause(Collector *self);
COLLECTOR_API int Collector_isPaused(Collector *self);
COLLECTOR_API double Collector_timeUsed(Collector *self);
COLLECTOR_API void Collector_setTimesCollections_(Collector *self, int b);
COLLECTOR_API double Collector_collectSeconds(Collector *self);

#ifdef COLLECTOR_USE_REFCOUNT
COLLECTOR_API void Collector_rcEnqueue_(Collector *self, CollectorMarker *m);
COLLECTOR_API void Collector_rcDrainFreeList_(Collector *self);
#endif

#include "Collector_inline.h"

#ifdef __cplusplus
}
#endif
#endif
