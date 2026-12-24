// metadoc Collector copyright Steve Dekorte 2002
// metadoc Collector license BSD revised

#ifdef COLLECTOR_C
#define IO_IN_C_FILE
#endif
#include "Common_inline.h"
#ifdef IO_DECLARE_INLINES

// inspecting markers -------------------

IOINLINE int Collector_markerIsWhite_(Collector *self, CollectorMarker *m) {
    return (self->whites->color == m->color);
}

IOINLINE int Collector_markerIsGray_(Collector *self, CollectorMarker *m) {
    return (COLLECTOR_GRAY == m->color);
}

IOINLINE int Collector_markerIsBlack_(Collector *self, CollectorMarker *m) {
    return (self->blacks->color == m->color);
}

// changing marker colors -------------------

IOINLINE void Collector_makeFree_(Collector *self, CollectorMarker *v) {
#ifdef COLLECTOR_RECYCLE_FREED
    CollectorMarker_removeAndInsertAfter_((CollectorMarker *)v, self->freed);
#else
    CollectorMarker_remove(v);
    CollectorMarker_free(v);
#endif
}

IOINLINE void Collector_makeWhite_(Collector *self, CollectorMarker *v) {
    CollectorMarker_removeAndInsertAfter_((CollectorMarker *)v, self->whites);
}

IOINLINE void Collector_makeGray_(Collector *self, CollectorMarker *v) {
    CollectorMarker_removeAndInsertAfter_((CollectorMarker *)v, self->grays);
}

IOINLINE void Collector_makeBlack_(Collector *self, CollectorMarker *v) {
    CollectorMarker_removeAndInsertAfter_((CollectorMarker *)v, self->blacks);
}

IOINLINE void Collector_makeGrayIfWhite_(Collector *self, void *v) {
    if (Collector_markerIsWhite_(self, (CollectorMarker *)v)) {
        Collector_makeGray_(self, (CollectorMarker *)v);
    }
}

// Gray v even if it is already black, so that it is traversed again:
// for an object whose references changed without the write barrier.
// Leaves a gray or freed marker alone.
IOINLINE void Collector_regray_(Collector *self, void *v) {
    CollectorMarker *m = (CollectorMarker *)v;
    if (m && m->color != COLLECTOR_GRAY && m->color != self->freed->color) {
        Collector_makeGray_(self, m);
    }
}

IOINLINE void Collector_regrayIfMarking_(Collector *self, void *v) {
    if (self->marking) Collector_regray_(self, v);
}

/*
IOINLINE void Collector_makeFreed_(Collector *self, void *v)
{
        CollectorMarker_removeAndInsertAfter_(v, self->freed);
}
*/
#ifdef COLLECTOR_USE_REFCOUNT

IOINLINE void Collector_value_addingRefTo_(Collector *self, void *v,
                                           void *ref) {
    (void)self;
    (void)v;
    if (ref) {
        ((CollectorMarker *)ref)->refCount++;
    }
}

IOINLINE void Collector_value_removingRefTo_(Collector *self, void *ref) {
    if (!ref) return;
    CollectorMarker *m = (CollectorMarker *)ref;
    if (m->refCount > 0) {
        m->refCount--;
        if (m->refCount == 0 && !self->inSweep) {
            Collector_rcEnqueue_(self, m);
        }
    }
}

#elif defined(COLLECTOR_USE_NONINCREMENTAL_MARK_SWEEP)

#define Collector_value_addingRefTo_(self, v, ref)
#define Collector_value_removingRefTo_(self, ref)

#else

IOINLINE void *Collector_value_addingRefTo_(Collector *self, void *v,
                                            void *ref) {
    // The write barrier: a black object has been traversed already, so
    // a white object stored into it would be freed though reachable.
    if (ref && Collector_markerIsBlack_(self, (CollectorMarker *)v) &&
        Collector_markerIsWhite_(self, (CollectorMarker *)ref))
    {
        Collector_makeGray_(self, (CollectorMarker *)ref);
    }

    return ref;
}

#define Collector_value_removingRefTo_(self, ref)

#endif

// The write barrier alone, for a store that is not also a reference
// to count: nothing unless marking is incremental.
#if !defined(COLLECTOR_USE_REFCOUNT) && \
    !defined(COLLECTOR_USE_NONINCREMENTAL_MARK_SWEEP)
#define Collector_barrier_(self, v, ref)                                       \
    Collector_value_addingRefTo_(self, v, ref)
#else
#define Collector_barrier_(self, v, ref)
#endif

#undef IO_IN_C_FILE
#endif
