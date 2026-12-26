
// metadoc Collector copyright Steve Dekorte 2002
// metadoc Collector license BSD revised
// metadoc Collector category Core
/*metadoc Collector description
A singleton containing methods related to Io's garbage collector.
Io uses a non-moving, incremental mark and sweep collector based on the
tri-color (black/gray/white) algorithm. A cycle marks every object
reachable from the roots and frees the rest, but the marking is done a
little at a time as the program allocates, so the program is not
stopped while everything alive is marked. Only the end of a cycle,
which frees what was not marked, is done all at once.
<p>
A cycle starts once the number of objects allocated since the last one
exceeds both allocsPerSweep and half the number of objects that were
alive after the last one. So the heap grows to about twice what is
alive, and the time spent collecting stays about the same per
allocation however much is alive. <tt>Collector collect</tt> finishes
a cycle at once.
<p>
setTimesPauses and longestPause measure how long the program is
stopped. setChecking turns on a check that the collector frees nothing
still in use, for tests.
*/

/*cmetadoc Collector description
Thin Io-facing wrapper around the underlying C Collector (see
basekit/source/Collector.c). There is no dedicated IoCollector struct —
the proto is just an IoObject carrying a method table; every method
forwards to Collector_* on IOSTATE->collector. Because of that, the
file has no tag/newTag/rawClone/free/mark functions: lifecycle of the
collector itself is owned by IoState. The Io-level methods exposed
here (collect, setMarksPerAlloc, allObjects, dirtyObjects, etc.) let
scripts tune and inspect the incremental tri-color mark-sweep at
runtime (COLLECTOR_USE_NONINCREMENTAL_MARK_SWEEP in Collector.h turns
incremental marking off, to tell whether a bug comes from it). COLLECTOR_FOREACH iterates every live marker and is used by
the introspection methods.
*/

#include "IoCollector.h"
#include "IoNumber.h"
#include "IoList.h"
#include "IoBlock.h"

// static const char *protoId = "IoCollector";

typedef IoObject IoCollector;

IO_METHOD(IoCollector, collect) {
    /*doc Collector collect
    Runs garbage collector. Returns the number of items collected.
    */

    size_t count = Collector_collect(IOSTATE->collector);
    // io_show_mem("after Collector collect");
    return IONUMBER(count);
}

IO_METHOD(IoCollector, showStats) {
    /*doc Collector showStats
    Prints the collector's stats to standard output.
    */
#ifdef IO_CHECK_ALLOC
    io_show_mem("IoCollector_showStats");
#endif
    printf("marksPerAlloc       %g\n",
           Collector_marksPerAlloc(IOSTATE->collector));
    printf("allocatedStep       %g\n",
           Collector_allocatedStep(IOSTATE->collector));
    return self;
}

IO_METHOD(IoCollector, maxAllocatedBytes) {
    /*doc Collector maxAllocatedBytes
    Returns the maximum number of bytes allocated by the collector.
    */

    return IONUMBER(io_maxAllocatedBytes());
}

IO_METHOD(IoCollector, resetMaxAllocatedBytes) {
    /*doc Collector resetMaxAllocatedBytes
    Resets maximum number of bytes allocated by the collector. Returns self.
    */

    io_resetMaxAllocatedBytes();
    return self;
}

IO_METHOD(IoCollector, setDebug) {
    /*doc Collector setDebug(aBool)
    Turns on/off printing of collector debugging messages. Returns self.
    */

    IoObject *aBool = IoMessage_locals_valueArgAt_(m, locals, 0);

    Collector_setDebug_(IOSTATE->collector, ISTRUE(aBool));
    return self;
}

IO_METHOD(IoCollector, setMarksPerAlloc) {
    /*doc Collector setMarksPerAlloc(aNumber)
    Sets the number of incremental collector marks per object
    allocation (can be fractional). Returns self.
    */

    float n = IoMessage_locals_floatArgAt_(m, locals, 0);
    if (IOSTATE->errorRaised) return IONIL(self);

    Collector_setMarksPerAlloc_(IOSTATE->collector, n);
    return self;
}

IO_METHOD(IoCollector, marksPerAlloc) {
    /*doc Collector marksPerAlloc
    Return the number of allocations per collector mark pass.
    */

    return IONUMBER(Collector_marksPerAlloc(IOSTATE->collector));
}

IO_METHOD(IoCollector, setAllocatedStep) {
    /*doc Collector setAllocatedStep(aNumber)
    Sets the allocatedStep (can have a fractional component, but must be
    larger than 1). It has no effect: the collector it tuned was
    replaced. It is kept so that code which sets it still runs.
    Returns self.
    */

    float n = IoMessage_locals_floatArgAt_(m, locals, 0);
    if (IOSTATE->errorRaised) return IONIL(self);
    IOASSERT(n > 1.0, "allocatedStep must be larger than 1");
    Collector_setAllocatedStep_(IOSTATE->collector, n);
    return self;
}

IO_METHOD(IoCollector, allocatedStep) {
    /*doc Collector allocatedStep
    Return the allocation step value as a Number.
    */

    return IONUMBER(Collector_allocatedStep(IOSTATE->collector));
}

IO_METHOD(IoCollector, timeUsed) {
    /*doc Collector timeUsed
    Returns the seconds the collector has spent collecting while its
    time was being measured: while the Profiler runs, or after
    setTimesPauses(true).
    */

    return IONUMBER(Collector_timeUsed(IOSTATE->collector));
}

IO_METHOD(IoCollector, allObjects) {
    /*doc Collector allObjects
    Returns a List containing all objects known to the collector.
    */

    IoList *results = IoList_new(IOSTATE);
    Collector *collector = IOSTATE->collector;

    // no barrier: it could gray v, moving it to a list the walk has yet to
    // reach, which would add it twice; results is regrayed once filled
    COLLECTOR_FOREACH(collector, v,
                      List_append_(IoList_rawList(results), (void *)v));
    Collector_regrayIfMarking_(collector, results);
    return results;
}

IO_METHOD(IoCollector, dirtyObjects) {
    /*doc Collector dirtyObjects
    Returns a List containing all dirty objects known to the collector.
    */

    IoList *results = IoList_new(IOSTATE);
    Collector *collector = IOSTATE->collector;

    COLLECTOR_FOREACH(
        collector, v, if (IoObject_isDirty(v)) {
            // no barrier: as in allObjects
            List_append_(IoList_rawList(results), (void *)v);
        });
    Collector_regrayIfMarking_(collector, results);

    return results;
}

IO_METHOD(IoCollector, cleanAllObjects) {
    /*doc Collector cleanAllObjects
    Sets all objects as clean. Returns self.
    */

    Collector *collector = IOSTATE->collector;

    COLLECTOR_FOREACH(collector, v, IoObject_protoClean(v););
    return self;
}

IO_METHOD(IoCollector, objectWithUniqueId) {
    /*doc Collector objectWithUniqueId(aNumber)
    Returns an object whose uniqueId is aNumber or nil if no match is found.
    Warning: This lookup currently scans all objects, so it is not efficient,
    though it should handle thousands of lookups per second.
    */

    double n = IoMessage_locals_doubleArgAt_(m, locals, 0);
    if (IOSTATE->errorRaised) return IONIL(self);
    Collector *collector = IOSTATE->collector;

    COLLECTOR_FOREACH(
        collector, v,
        if (n == ((double)((size_t)IoObject_deref((IoObject *)v)))) {
            return (IoObject *)v;
        });

    return IONIL(self);
}

/*cdoc Collector IoCollector_checkMemory(self, locals, m)
Debug aid: runs Collector_check and then walks every live object
invoking IoObject_rawCheckMemory on it, which touches the IoObjectData
struct to trip an access violation if any object's memory is corrupt.
Intentionally has no /doc comment — this is an unadvertised debugging
entry point.
*/
IO_METHOD(IoCollector, checkMemory) {
    Collector *collector = IOSTATE->collector;
    Collector_check(collector);
    // Collector_checkObjectPointers(collector);
    Collector_checkObjectsWith_(collector,
                                (CollectorCheckFunc *)IoObject_rawCheckMemory);
    return self;
}

/*cdoc Collector IoCollector_setSafeModeOn(self, locals, m)
Toggles the collector's "safe mode" — a conservative mode used during
bootstrap / shutdown when object graphs may be in a transient state.
Undocumented at the Io level on purpose; scripts should not normally
touch it.
*/
IO_METHOD(IoCollector, setSafeModeOn) {
    IoObject *aBool = IoMessage_locals_valueArgAt_(m, locals, 0);
    Collector_setSafeModeOn_(IOSTATE->collector, ISTRUE(aBool));
    return self;
}

/*cdoc Collector IoCollector_check(self, locals, m)
Runs the collector's internal self-check (mark-color invariants, free
list consistency). Available for test suites that want a hard abort
on corruption rather than waiting for a sweep to stumble into it.
*/
IO_METHOD(IoCollector, check) {
    Collector_check(IOSTATE->collector);
    return self;
}

/*cdoc Collector IoCollector_checkObjectPointers(self, locals, m)
Debug aid that validates every object pointer tracked by the collector.
Used alongside checkMemory when hunting double-frees or stale pointer
regressions in primitive free functions.
*/
IO_METHOD(IoCollector, checkObjectPointers) {
    Collector_checkObjectPointers(IOSTATE->collector);
    return self;
}

IO_METHOD(IoCollector, setAllocsPerSweep) {
    /*doc Collector setAllocsPerSweep(aNumber)
    Sets the least number of allocations between two collections the
    collector starts by itself (10000 to begin with). When more objects
    than that were alive after the last collection, the next waits for
    that many allocations instead. Returns self.
    */
    int n = IoMessage_locals_intArgAt_(m, locals, 0);
    if (IOSTATE->errorRaised) return IONIL(self);
    // With a negative count every allocation starts a collection,
    // including the ones a collection makes, and it never ends.
    IOASSERT(n >= 0, "allocsPerSweep must not be negative");
    Collector_setAllocsPerSweep_(IOSTATE->collector, n);
    return self;
}

IO_METHOD(IoCollector, allocsPerSweep) {
    /*doc Collector allocsPerSweep
    Returns the least number of allocations between two collections the
    collector starts by itself. See setAllocsPerSweep.
    */
    return IONUMBER(Collector_allocsPerSweep(IOSTATE->collector));
}

IO_METHOD(IoCollector, setChecking) {
    /*doc Collector setChecking(aBool)
    Turns check mode on or off. In check mode, before each collection
    frees anything, the collector traverses every object it has marked
    again, looking for a reference to an object it was about to free:
    one stored without telling the collector, which would otherwise
    leave the program holding freed memory. Each one found is kept,
    reported on standard error and counted in missedCount. It makes
    every collection as long as marking everything alive; it is for
    tests. Returns self.
    */
    IoObject *aBool = IoMessage_locals_valueArgAt_(m, locals, 0);
    if (IOSTATE->errorRaised) return IONIL(self);
    Collector_setChecking_(IOSTATE->collector, ISTRUE(aBool));
    return self;
}

IO_METHOD(IoCollector, isChecking) {
    /*doc Collector isChecking
    Returns true if check mode is on. See setChecking.
    */
    return IOBOOL(self, Collector_isChecking(IOSTATE->collector));
}

IO_METHOD(IoCollector, missedCount) {
    /*doc Collector missedCount
    Returns how many objects check mode has found that the collector
    would have freed while still referred to. See setChecking.
    */
    return IONUMBER((double)Collector_missedCount(IOSTATE->collector));
}

IO_METHOD(IoCollector, setTimesPauses) {
    /*doc Collector setTimesPauses(aBool)
    Turns on or off timing of the collector's pauses: each time the
    collector runs between two steps of the program, how long it took.
    See longestPause. Returns self.
    */
    IoObject *aBool = IoMessage_locals_valueArgAt_(m, locals, 0);
    if (IOSTATE->errorRaised) return IONIL(self);
    Collector_setTimesPauses_(IOSTATE->collector, ISTRUE(aBool));
    return self;
}

IO_METHOD(IoCollector, longestPause) {
    /*doc Collector longestPause
    Returns the longest pause, in seconds, since timing was turned on
    with setTimesPauses or since resetLongestPause. A collection the
    program asks for with collect is not counted.
    */
    return IONUMBER(Collector_longestPause(IOSTATE->collector));
}

IO_METHOD(IoCollector, resetLongestPause) {
    /*doc Collector resetLongestPause
    Sets longestPause back to zero. Returns self.
    */
    Collector_resetLongestPause(IOSTATE->collector);
    return self;
}

/*cdoc Collector IoCollector_proto(state)
Builds the Collector singleton: a plain IoObject with a "type" slot of
"Collector" and a method table that forwards to the underlying C
Collector. Called once during IoState init. Unlike other protos, there
is no tag of its own — the object behaves as an ordinary Object and
the collector itself is owned by state->collector.
*/
IoObject *IoCollector_proto(void *state) {
    IoMethodTable methodTable[] = {
        {"check", IoCollector_check},
        {"checkObjectPointers", IoCollector_checkObjectPointers},
        {"setDebug", IoCollector_setDebug},
        {"collect", IoCollector_collect},

        {"setMarksPerAlloc", IoCollector_setMarksPerAlloc},
        {"marksPerAlloc", IoCollector_marksPerAlloc},

        {"setAllocatedStep", IoCollector_setAllocatedStep},
        {"allocatedStep", IoCollector_allocatedStep},

        {"allObjects", IoCollector_allObjects},
        {"showStats", IoCollector_showStats},
        {"maxAllocatedBytes", IoCollector_maxAllocatedBytes},
        {"resetMaxAllocatedBytes", IoCollector_resetMaxAllocatedBytes},
        {"timeUsed", IoCollector_timeUsed},

        {"objectWithUniqueId", IoCollector_objectWithUniqueId},
        {"dirtyObjects", IoCollector_dirtyObjects},
        {"cleanAllObjects", IoCollector_cleanAllObjects},
        {"checkMemory", IoCollector_checkMemory},
        {"setSafeModeOn", IoCollector_setSafeModeOn},
        {"setAllocsPerSweep", IoCollector_setAllocsPerSweep},
        {"allocsPerSweep", IoCollector_allocsPerSweep},
        {"setChecking", IoCollector_setChecking},
        {"isChecking", IoCollector_isChecking},
        {"missedCount", IoCollector_missedCount},
        {"setTimesPauses", IoCollector_setTimesPauses},
        {"longestPause", IoCollector_longestPause},
        {"resetLongestPause", IoCollector_resetLongestPause},
        {NULL, NULL},
    };

    IoObject *self = IoObject_new(state);
    IoObject_setSlot_to_(self, IOSYMBOL("type"), IOSYMBOL("Collector"));
    IoObject_addMethodTable_(self, methodTable);
    return self;
}
