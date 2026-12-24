#define COLLECTOR_C
#include "Collector.h"
#undef COLLECTOR_C

#include <assert.h>
#include <time.h>

#ifdef COLLECTOR_TIMER_ON
#define BEGIN_TIMER self->clocksUsed -= clock();
#define END_TIMER self->clocksUsed += clock();
#else
#define BEGIN_TIMER
#define END_TIMER
#endif

Collector *Collector_new(void) {
    Collector *self = (Collector *)io_calloc(1, sizeof(Collector));

    self->retainedValues = List_new();

    self->whites = CollectorMarker_new();
    self->grays = CollectorMarker_new();
    self->blacks = CollectorMarker_new();
    self->freed = CollectorMarker_new();

    CollectorMarker_loop(self->whites);
    CollectorMarker_removeIfNeededAndInsertAfter_(self->grays, self->whites);
    CollectorMarker_removeIfNeededAndInsertAfter_(self->blacks, self->grays);
    CollectorMarker_removeIfNeededAndInsertAfter_(self->freed, self->blacks);

    // important to set colors *after* inserts, since inserts set colors
    CollectorMarker_setColor_(self->whites, COLLECTOR_INITIAL_WHITE);
    CollectorMarker_setColor_(self->blacks, COLLECTOR_INITIAL_BLACK);
    CollectorMarker_setColor_(self->grays, COLLECTOR_GRAY);
    CollectorMarker_setColor_(self->freed, COLLECTOR_FREE);

    Collector_setSafeModeOn_(self, 1);
    self->allocated = 0;

    self->allocatedSweepLevel = 3000;
    self->allocatedStep = 1.1f;
    self->marksPerAlloc = 2;

    self->allocsPerSweep = 10000;
    self->liveAfterSweep = 0;

    self->clocksUsed = 0;
    self->timeCollections = 0;
    self->collectSeconds = 0;

#ifdef COLLECTOR_USE_REFCOUNT
    self->rcFreeList = NULL;
    self->rcFreeCount = 0;
    self->rcFreeCapacity = 0;
    self->inSweep = 0;
#endif

    Collector_check(self);

    return self;
}

void Collector_check(Collector *self) {
    CollectorMarker *w = self->whites;
    CollectorMarker *g = self->grays;
    CollectorMarker *b = self->blacks;

    // colors are different
    assert(w->color != g->color);
    assert(w->color != b->color);
    assert(g->color != b->color);

    // prev color is different
    assert(w->prev->color != w->color);
    assert(g->prev->color != g->color);
    assert(b->prev->color != b->color);

    CollectorMarker_check(w);
}

size_t CollectorMarker_checkObjectPointer(CollectorMarker *marker) {
    if (marker->object == NULL) {
        printf("WARNING: Collector found a null object pointer on marker %p! "
               "Memory is likely hosed.\n",
               (void *)marker);
        exit(-1);
        return 1;
    } else {
        // read a word of memory to check for bad pointers
        uintptr_t p = *(uintptr_t *)(marker->object);
        return p - p; // so compiler doesn't complain about unused variable
    }

    return 0;
}

void Collector_checkObjectPointers(Collector *self) {
    COLLECTMARKER_FOREACH(self->blacks, v,
                          CollectorMarker_checkObjectPointer(v););
    COLLECTMARKER_FOREACH(self->grays, v,
                          CollectorMarker_checkObjectPointer(v););
    COLLECTMARKER_FOREACH(self->whites, v,
                          CollectorMarker_checkObjectPointer(v););
}

void Collector_checkObjectsWith_(Collector *self, CollectorCheckFunc *func) {
    COLLECTMARKER_FOREACH(self->blacks, v, func(v););
    COLLECTMARKER_FOREACH(self->grays, v, func(v););
    COLLECTMARKER_FOREACH(self->whites, v, func(v););
}

void Collector_free(Collector *self) {
    List_free(self->retainedValues);
    CollectorMarker_free(self->whites);
    CollectorMarker_free(self->grays);
    CollectorMarker_free(self->blacks);
    CollectorMarker_free(self->freed);
#ifdef COLLECTOR_USE_REFCOUNT
    if (self->rcFreeList) {
        io_free(self->rcFreeList);
    }
#endif
    io_free(self);
}

void Collector_setMarkBeforeSweepValue_(Collector *self, void *v) {
    self->markBeforeSweepValue = v;
}

// callbacks

void Collector_setFreeFunc_(Collector *self, CollectorFreeFunc *func) {
    self->freeFunc = func;
}

void Collector_setWillFreeFunc_(Collector *self, CollectorWillFreeFunc *func) {
    self->willFreeFunc = func;
}

void Collector_setMarkFunc_(Collector *self, CollectorMarkFunc *func) {
    self->markFunc = func;
}

// marks per alloc

void Collector_setMarksPerAlloc_(Collector *self, float n) {
    self->marksPerAlloc = n;
}

float Collector_marksPerAlloc(Collector *self) { return self->marksPerAlloc; }

// allocated step

void Collector_setAllocatedStep_(Collector *self, float n) {
    self->allocatedStep = n;
}

float Collector_allocatedStep(Collector *self) { return self->allocatedStep; }

void Collector_setDebug_(Collector *self, int b) { self->debugOn = b ? 1 : 0; }

void Collector_setSafeModeOn_(Collector *self, int b) {
    self->safeMode = b ? 1 : 0;
}

// retain/release --------------------------------------------

void *Collector_retain_(Collector *self, void *v) {
    List_append_(self->retainedValues, v);
    CollectorMarker_removeIfNeededAndInsertAfter_(v, self->grays);
    return v;
}

void Collector_stopRetaining_(Collector *self, void *v) {
    List_removeLast_(self->retainedValues, v);
}

void Collector_removeAllRetainedValues(Collector *self) {
    List_removeAll(self->retainedValues);
}

// pausing -------------------------------------------------------------------

int Collector_isPaused(Collector *self) { return (self->pauseCount != 0); }

/*cdoc Collector Collector_shouldCollect_(self, least)
Whether enough has been allocated since the last collection to start
another: more than least, and more than there were objects alive after
the last one. A collection marks every live object, so its cost grows
with the live set; tying the interval to the live set keeps the cost of
collecting per allocation about the same however much is alive, and
lets the heap reach about twice the live set between collections. With
a fixed interval of 10,000, a program with 300,000 objects alive marked
all of them every 10,000 allocations and spent three quarters of its
time doing it.
*/
static int Collector_shouldCollect_(Collector *self, size_t least) {
    size_t n = (size_t)self->newMarkerCount;
    return n > least && n > self->liveAfterSweep;
}

static double Collector_monotonicSeconds(void);
void Collector_markGraysMax_(Collector *self, size_t max);
void Collector_markGrays(Collector *self);

static int Collector_isTiming_(Collector *self) {
    return self->timeCollections || self->timePauses;
}

static void Collector_timed_(Collector *self, double startedAt) {
    double took = Collector_monotonicSeconds() - startedAt;
    if (took <= 0) return;
    if (self->timeCollections) self->collectSeconds += took;
    if (self->timePauses && took > self->longestPause) {
        self->longestPause = took;
    }
}

/*cdoc Collector Collector_collectAutomatically_(self)
A whole collection the collector starts itself: one sweepPhase, which
grays the roots again, marks everything left to mark and frees the
rest. Collector_collect, which a program calls, makes two.
*/
static void Collector_collectAutomatically_(Collector *self) {
    double startedAt =
        Collector_isTiming_(self) ? Collector_monotonicSeconds() : 0;

    self->newMarkerCount = 0;
    Collector_sweepPhase(self);
    if (Collector_isTiming_(self)) Collector_timed_(self, startedAt);
}

#ifdef COLLECTOR_USE_NONINCREMENTAL_MARK_SWEEP

static void Collector_stepAfterPause_(Collector *self) {
    if (Collector_shouldCollect_(self, (size_t)self->allocsPerSweep)) {
        if (self->debugOn) {
            printf("\n  newMarkerCount %i\n", (int)self->newMarkerCount);
        }
        Collector_collectAutomatically_(self);
    }
}

#else

// The least number of marks one step does. Marks are owed at
// marksPerAlloc for each allocation; paying them in steps of this size
// keeps the cost of starting a step small beside the marking.
#define COLLECTOR_MARK_STEP 256

// Ending a cycle: how many marks one try may make after graying the
// running frames again, and how many tries before the cycle is ended
// whatever is left to mark.
#define COLLECTOR_FINISH_MARKS 4096
#define COLLECTOR_FINISH_ATTEMPTS 16

/*cdoc Collector Collector_stepAfterPause_(self)
Incremental marking, run when the pause count drops to zero. Between
cycles it starts one once Collector_shouldCollect_ says so, by graying
the roots. During a cycle it marks as many objects as allocation has
paid for since the last step.

When nothing gray is left it tries to end the cycle. Objects made
during a cycle are white, and the ones the program keeps are reached
through its frames, which change without the write barrier; so it
grays the running frames again and marks what they reach, up to
COLLECTOR_FINISH_MARKS. If that finishes, sweepPhase frees the rest.
If not, marking carries on in later steps and the next try comes when
gray runs out again: a program building a large structure has it
marked a step at a time, not all in the pause that ends the cycle.
After COLLECTOR_FINISH_ATTEMPTS tries the cycle ends anyway.
*/
static void Collector_stepAfterPause_(Collector *self) {
    double startedAt;

    if (self->sweeping) return;

    if (!self->marking) {
        // Start when half as many objects have been made as were alive
        // after the last cycle: marking them takes about as many
        // allocations again at marksPerAlloc 2, so the heap peaks near
        // twice the live set, as with marking all at once.
        size_t n = (size_t)self->newMarkerCount;
        if (n <= (size_t)self->allocsPerSweep || n <= self->liveAfterSweep / 2) {
            return;
        }
        startedAt = Collector_isTiming_(self) ? Collector_monotonicSeconds() : 0;
        self->marking = 1;
        self->newMarkerCount = 0;
        self->queuedMarks = 0;
        if (self->rescanFunc) self->rescanFunc(self->rescanContext);
        if (self->markBeforeSweepValue) {
            Collector_makeGray_(self, self->markBeforeSweepValue);
        }
        if (Collector_isTiming_(self)) Collector_timed_(self, startedAt);
        return;
    }

    if (self->queuedMarks < COLLECTOR_MARK_STEP) return;

    startedAt = Collector_isTiming_(self) ? Collector_monotonicSeconds() : 0;
    Collector_markGraysMax_(self, (size_t)self->queuedMarks);
    if (CollectorMarker_colorSetIsEmpty(self->grays)) {
        if (self->rescanFunc) self->rescanFunc(self->rescanContext);
        Collector_markGraysMax_(self, COLLECTOR_FINISH_MARKS);
        self->finishAttempts++;
        if (CollectorMarker_colorSetIsEmpty(self->grays) ||
            self->finishAttempts >= COLLECTOR_FINISH_ATTEMPTS) {
            self->newMarkerCount = 0;
            Collector_sweepPhase(self);
        }
    }
    if (Collector_isTiming_(self)) Collector_timed_(self, startedAt);
}

#endif

/*cdoc Collector Collector_allocating_(self)
Called on each allocation made while the pause count is zero. Some
allocations (Numbers made by IoState_numberWithDouble_) never push and
pop a pause, so a program making only those would never reach
Collector_stepAfterPause_. When fifty times allocsPerSweep have been
made since the last collection, and more than were alive after it, this
does a whole collection. It never does a marking step: an allocation is
a riskier place than a pause ending to look at other objects.
*/
static void Collector_allocating_(Collector *self) {
    if (Collector_shouldCollect_(self, (size_t)self->allocsPerSweep * 50)) {
        Collector_collectAutomatically_(self);
    }
}

/*cdoc Collector Collector_checkForMissedReferences_(self)
Check mode. Called when marking is done and before the whites are
freed, so every object still reachable should be black. Traverses each
black object again: a white object it reaches was stored without the
write barrier and would otherwise be freed while still in use. Each one
is reported through missedFunc, counted in missedCount, and kept.
*/
static void Collector_checkForMissedReferences_(Collector *self) {
    CollectorMarkFunc *markFunc = self->markFunc;

    COLLECTMARKER_FOREACH(self->blacks, v,
        (*markFunc)(v);
        if (!CollectorMarker_isEmpty(self->grays)) {
            CollectorMarker *g = self->grays->next;
            while (g->color == COLLECTOR_GRAY) {
                self->missedCount++;
                if (self->missedFunc) self->missedFunc(v, g);
                g = g->next;
            }
            while (!CollectorMarker_isEmpty(self->grays)) {
                Collector_markGrays(self);
            }
        }
    );
}

void Collector_setRescanFunc_(Collector *self, CollectorDoFunc *func,
                              void *context) {
    self->rescanFunc = func;
    self->rescanContext = context;
}

void Collector_setMissedFunc_(Collector *self, CollectorMissedFunc *func) {
    self->missedFunc = func;
}

int Collector_isMarking(Collector *self) { return self->marking; }

void Collector_setChecking_(Collector *self, int b) {
    self->checking = b ? 1 : 0;
}

size_t Collector_missedCount(Collector *self) { return self->missedCount; }

void Collector_setTimesPauses_(Collector *self, int b) {
    self->timePauses = b ? 1 : 0;
}

double Collector_longestPause(Collector *self) { return self->longestPause; }

void Collector_resetLongestPause(Collector *self) { self->longestPause = 0; }

void Collector_pushPause(Collector *self) { self->pauseCount++; }

void Collector_popPause(Collector *self) {
    assert(self->pauseCount > 0);

    self->pauseCount--;

    if (self->pauseCount == 0) {
        Collector_stepAfterPause_(self);
    }
}

void Collector_setAllocsPerSweep_(Collector *self, int n) {
    self->allocsPerSweep = n;
}

float Collector_allocsPerSweep(Collector *self) { return self->allocsPerSweep; }

// adding ------------------------------------------------

CollectorMarker *Collector_newMarker(Collector *self) {
    CollectorMarker *m;
    BEGIN_TIMER

    // Paths that bypass pushPause/popPause (e.g. IoState_numberWithDouble_)
    // never trigger GC via popPause, so dead objects can accumulate without
    // bound.  Collect here before allocating the new marker to bound memory
    // growth.  The 50x multiplier amortizes the O(live_set) sweep cost:
    // ~1 sweep per 500K allocations, or per live set if that is larger.
    if (self->pauseCount == 0) {
        Collector_allocating_(self);
    }

    m = self->freed->next;

    if (m->color != self->freed->color) {
        m = CollectorMarker_new();
        // printf("new marker\n");
    } else {
        // printf("using recycled marker\n");
#ifdef COLLECTOR_USE_REFCOUNT
        m->refCount = 0;
#endif
    }

    self->allocated++;

    Collector_addValue_(self, m);
    END_TIMER
    return m;
}

void Collector_addValue_(Collector *self, void *v) {
    CollectorMarker_removeIfNeededAndInsertAfter_(v, self->whites);

    self->queuedMarks += self->marksPerAlloc;
    self->newMarkerCount++;
}

// collection ------------------------------------------------

void Collector_markGrays(Collector *self) {
    CollectorMarkFunc *markFunc = self->markFunc;

    COLLECTMARKER_FOREACH(self->grays, v,
                          //(*markFunc)(v); Collector_makeBlack_(self, v);
                          if ((*markFunc)(v)) Collector_makeBlack_(self, v);
                          // count ++;
    );
    self->queuedMarks = 0;
}

void Collector_markGraysMax_(Collector *self, size_t max) {
    CollectorMarkFunc *markFunc = self->markFunc;

    if (!max)
        return;

    COLLECTMARKER_FOREACH(self->grays, v,
                          //(*markFunc)(v); Collector_makeBlack_(self, v);
                          if ((*markFunc)(v)) Collector_makeBlack_(self, v);
                          max--; if (0 == max) break;);

    self->queuedMarks = 0;
}

void Collector_sendWillFreeCallbacks(Collector *self) {
    CollectorWillFreeFunc *willFreeFunc = self->willFreeFunc;

    if (willFreeFunc) {
        Collector_pushPause(self); // since the callback may create new objects
        COLLECTMARKER_FOREACH(self->whites, v, (*willFreeFunc)(v));
        Collector_popPause(self);
    }
}

size_t Collector_freeWhites(Collector *self) {
    size_t count = 0;
    CollectorFreeFunc *freeFunc = self->freeFunc;

    COLLECTMARKER_FOREACH(self->whites, v, (*freeFunc)(v);
                          // v->object = 0x0;
                          Collector_makeFree_(self, v); count++;);

    self->allocated -= count;

    return count;
}

// ---------------------

void Collector_initPhase(Collector *self) {
    LIST_FOREACH(self->retainedValues, i, v, Collector_makeGray_(self, v));
}

void Collector_markForTimePeriod_(Collector *self, double seconds) {
    clock_t until = clock() + seconds * CLOCKS_PER_SEC;

    for (;;) {
        if (until < clock())
            return;

        if (CollectorMarker_colorSetIsEmpty(self->grays)) {
            Collector_sweep(self);
            return;
        }

        Collector_markGrays(self);
    }
}

void Collector_markPhase(Collector *self) {
    if (self->allocated > self->allocatedSweepLevel) {
        Collector_sweep(self);
    } else {
        Collector_markGraysMax_(self, self->queuedMarks);
    }

    if (CollectorMarker_isEmpty(self->grays)) {
        Collector_freeWhites(self);
        // Collector_sweepPhase(self);
    }
}

size_t Collector_sweep(Collector *self) {
    size_t freedCount = Collector_sweepPhase(self);

    /*
    if (self->debugOn)
    {
            size_t freedCount2 = Collector_sweepPhase(self);
            return freedCount + freedCount2;
    }
    */

    return freedCount;
}

size_t Collector_sweepPhase(Collector *self) {
    size_t freedCount = 0;

    self->newMarkerCount = 0;
    self->sweeping = 1;

    if (self->debugOn) {
        printf("Collector_sweepPhase()\n");
        // printf("  newMarkerCount %i\n", (int)self->newMarkerCount);
        printf("  allocsPerSweep %i\n", (int)self->allocsPerSweep);
        printf("  allocated %i\n", (int)self->allocated);
        printf("  allocatedSweepLevel %i\n", (int)self->allocatedSweepLevel);
    }

    // Gray again what the program changed without the write barrier
    // since the cycle started. Between cycles nothing is black, and this
    // only grays the roots.
    if (self->rescanFunc) {
        self->rescanFunc(self->rescanContext);
    }
    if (self->markBeforeSweepValue) {
        Collector_makeGray_(self, self->markBeforeSweepValue);
    }

    while (!CollectorMarker_isEmpty(self->grays)) {
        do {
            Collector_markGrays(self);
        } while (!CollectorMarker_isEmpty(self->grays));

        Collector_sendWillFreeCallbacks(self);
    }

    if (self->checking) {
        Collector_checkForMissedReferences_(self);
    }

#ifdef COLLECTOR_USE_REFCOUNT
    self->inSweep = 1;
#endif
    freedCount = Collector_freeWhites(self);
#ifdef COLLECTOR_USE_REFCOUNT
    self->inSweep = 0;
#endif
    self->sweepCount++;
    // printf("whites freed %i\n", (int)freedCount);

    {
        CollectorMarker *b = self->blacks;
        self->blacks = self->whites;
        self->whites = b;
    }

    Collector_initPhase(self);

    self->allocatedSweepLevel = self->allocated * self->allocatedStep;
    self->liveAfterSweep = self->allocated;
    self->marking = 0;
    self->finishAttempts = 0;
    self->queuedMarks = 0;
    self->sweeping = 0;

    return freedCount;
}

static double Collector_monotonicSeconds(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

void Collector_setTimesCollections_(Collector *self, int b) {
    self->timeCollections = b ? 1 : 0;
}

double Collector_collectSeconds(Collector *self) {
    return self->collectSeconds;
}

size_t Collector_collect(Collector *self) {
    size_t result;
    double startedAt = self->timeCollections ? Collector_monotonicSeconds() : 0;

    BEGIN_TIMER
    if (self->pauseCount) {
        printf("Collector warning: attempt to force collection while pause "
               "count = %i\n",
               self->pauseCount);
        result = 0;
    } else {
        // collect twice to ensure that any now unreachable blacks get collected
        result = Collector_sweepPhase(self) + Collector_sweepPhase(self);
    }
    END_TIMER
    if (self->timeCollections) {
        double took = Collector_monotonicSeconds() - startedAt;
        if (took > 0) self->collectSeconds += took;
    }
    return result;
}

size_t Collector_freeAllValues(Collector *self) {
    size_t count = 0;
    CollectorFreeFunc *freeFunc = self->freeFunc;
    COLLECTOR_FOREACH(self, v, (*freeFunc)(v); CollectorMarker_free(v);
                      count++;);
    self->allocated -= count;
    COLLECTMARKER_FOREACH(self->freed, v, CollectorMarker_free(v); count++;);
    return count;
}

// helpers
// ----------------------------------------------------------------------------

void Collector_show(Collector *self) {
    printf("black: %i\n", (int)CollectorMarker_count(self->blacks));
    printf("gray:  %i\n", (int)CollectorMarker_count(self->grays));
    printf("white: %i\n", (int)CollectorMarker_count(self->whites));
}

char *Collector_colorNameFor_(Collector *self, void *v) {
    if (self->whites->color == MARKER(v)->color)
        return "white";
    if (self->grays->color == MARKER(v)->color)
        return "gray";
    if (self->blacks->color == MARKER(v)->color)
        return "black";
    return "off-white";
}

double Collector_timeUsed(Collector *self) {
    return (double)self->clocksUsed / (double)CLOCKS_PER_SEC;
}

#ifdef COLLECTOR_USE_REFCOUNT

void Collector_rcEnqueue_(Collector *self, CollectorMarker *m) {
    if (self->rcFreeCount >= self->rcFreeCapacity) {
        self->rcFreeCapacity = self->rcFreeCapacity ? self->rcFreeCapacity * 2 : 64;
        self->rcFreeList = (CollectorMarker **)io_realloc(self->rcFreeList,
            self->rcFreeCapacity * sizeof(CollectorMarker *));
    }
    self->rcFreeList[self->rcFreeCount++] = m;
}

void Collector_rcDrainFreeList_(Collector *self) {
    while (self->rcFreeCount > 0) {
        CollectorMarker *m = self->rcFreeList[--self->rcFreeCount];
        if (m->refCount != 0) continue;
        if (m->color == self->freed->color) continue;
        if (m->color != self->whites->color) continue;
        if (self->freeFunc) self->freeFunc(m);
        Collector_makeFree_(self, m);
        self->allocated--;
    }
}

#endif
