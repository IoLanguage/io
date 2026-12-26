// metadoc Profiler category Debug
// metadoc Profiler copyright Steve Dekorte 2002
// metadoc Profiler license BSD revised
/*metadoc Profiler description
Shows where a program's time goes, method by method.
<pre>
Profiler profile(doFile("slow.io"))
</pre>
prints each method that ran with the time spent in its own code, the
time including the methods it called, how often it was called and how
many evaluator steps it took, then the primitives by number of calls.
<tt>start</tt>, <tt>stop</tt> and <tt>show</tt> do the same in pieces, and
<tt>entries</tt> returns what <tt>show</tt> prints, as objects.
<br/>
What the numbers mean:
<ul>
<li>A method's own time ("self") is the time its code was running. It
includes the primitives the method called: those are counted and not
timed, since timing each would cost more than most of them take.</li>
<li>Its total adds the methods it called, in the same coroutine. Time
spent waiting is in neither, and neither is code it started in another
coroutine, which the body of a <tt>try</tt> is.</li>
<li>A method whose last message calls another method hands its frame
over to it (a tail call), and its total ends there. A method that calls
itself is counted once for each call on the stack. A method that has not
returned has no total.</li>
<li>Steps are steps of the evaluator, about one for each message. They
do not depend on the clock, so they are the same from run to run.</li>
<li>Garbage collection, time asleep waiting for a timer, and time the
host spent outside Io are reported apart and are in no method's time.</li>
<li>Blocks made from the same code share a line. A block that has been
collected by the time of the report is no longer listed; what it was
charged is reported as one sum.</li>
</ul>
The clock is read at each method call, return and coroutine switch. What
a reading costs is measured at <tt>start</tt> and taken out of each
interval, so the times are close to what the code takes when it is not
being profiled. Under a JavaScript host a reading costs about as much as
a small method takes, and the times of small methods are rough there;
calls and steps are exact everywhere.
*/

/*cmetadoc Profiler description
The Profiler object's primitives. The measuring is in the eval loop
(IoState_iterative.c, "Profiler"): while state->profilerOn, it charges
time and steps to the Block that is running. What is gathered lives on
each Block (and a call count on each CFunction), so reset and
timedObjects walk the heap.
*/

#include "IoProfiler.h"
#include "IoNumber.h"
#include "IoList.h"
#include "IoBlock.h"
#include "IoCFunction.h"
#include <time.h>

typedef IoObject IoProfiler;

/*cdoc Profiler IoProfiler_now()
Seconds on a clock that does not go backwards, for measuring intervals.
*/
double IoProfiler_now(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void IoProfiler_rawReset(IoState *state) {
    Collector *collector = state->collector;
    COLLECTOR_FOREACH(
        collector, v,
        if (ISBLOCK(v)) { IoBlock_rawResetProfilerTime(v); }
        else if (ISCFUNCTION(v)) { IoCFunction_rawResetProfilerCalls(v); }
    );
    state->profilerTopTime = 0;
    state->profilerTopSteps = 0;
    state->profilerFreedTime = 0;
    state->profilerFreedSteps = 0;
    state->profilerCharges = 0;
    state->profilerCollectTime = 0;
    state->profilerIdleTime = 0;
    state->profilerLastCollect = Collector_collectSeconds(state->collector);
    // What reading the clock costs here, to take out of each interval.
    // The least of several runs, after some readings to warm up: under a
    // JS host a reading is a call out to JS, which is slow until the host
    // has compiled it, and taking out too much would leave small methods
    // with no time at all.
    {
        int i, run, n = 1000;
        double best = -1;
        for (i = 0; i < 4000; i++) (void)IoProfiler_now();
        for (run = 0; run < 6; run++) {
            double t0 = IoProfiler_now(), t1 = t0;
            for (i = 0; i < n; i++) t1 = IoProfiler_now();
            if (t1 > t0 && (best < 0 || (t1 - t0) / n < best)) best = (t1 - t0) / n;
        }
        state->profilerClockCost = best > 0 ? best : 0;
    }
    state->profilerLastTime = IoProfiler_now();
    state->profilerLastSteps = state->profilerSteps;
}

IO_METHOD(IoProfiler, reset) {
    /*doc Profiler reset
    Forgets everything gathered so far. Returns self.
    */

    IoProfiler_rawReset(IOSTATE);
    return self;
}

IO_METHOD(IoProfiler, start) {
    /*doc Profiler start
    Forgets what was gathered before and starts measuring. Returns self.
    */

    IoProfiler_rawReset(IOSTATE);
    Collector_setTimesCollections_(IOSTATE->collector, 1);
    IOSTATE->profilerOn = 1;
    return self;
}

IO_METHOD(IoProfiler, stop) {
    /*doc Profiler stop
    Stops measuring. What was gathered is kept until the next start or
    reset. Returns self.
    */

    if (IOSTATE->profilerOn) {
        IoState_profilerCharge_(IOSTATE, IOSTATE->currentFrame);
        IOSTATE->profilerOn = 0;
        Collector_setTimesCollections_(IOSTATE->collector, 0);
    }
    return self;
}

IO_METHOD(IoProfiler, isOn) {
    //doc Profiler isOn Returns true while the profiler is measuring.

    return IOBOOL(self, IOSTATE->profilerOn);
}

IO_METHOD(IoProfiler, timedObjects) {
    /*doc Profiler timedObjects
    Returns a list of the methods (Blocks) and primitives (CFunctions) that
    ran while the profiler was on.
    */

    Collector *collector = IOSTATE->collector;
    IoList *results = IoList_new(IOSTATE);
    COLLECTOR_FOREACH(
        collector, v,
        if ((ISBLOCK(v) && IoBlock_rawWasProfiled(v)) ||
            (ISCFUNCTION(v) && IoCFunction_rawProfilerCalls(v))) {
            // no barrier: it could gray v, moving it to a list the walk has
            // yet to reach, which would add it twice; results is regrayed
            // once filled
            List_append_(IoList_rawList(results), (void *)v);
        }
    );
    Collector_regrayIfMarking_(collector, results);
    return results;
}

IO_METHOD(IoProfiler, topLevelTime) {
    /*doc Profiler topLevelTime
    Returns the seconds charged to code that is in no method: a script's
    own statements, and the code a coroutine was started with.
    */

    return IONUMBER(IOSTATE->profilerTopTime);
}

IO_METHOD(IoProfiler, topLevelSteps) {
    //doc Profiler topLevelSteps Returns the evaluator steps charged to code that is in no method.

    return IONUMBER((double)IOSTATE->profilerTopSteps);
}

IO_METHOD(IoProfiler, collectingTime) {
    /*doc Profiler collectingTime
    Returns the seconds spent collecting garbage while the profiler was
    on. They are not in any method's time: a collection runs when some
    allocation tips it over, whichever method made it.
    */

    return IONUMBER(IOSTATE->profilerCollectTime);
}

IO_METHOD(IoProfiler, idleTime) {
    /*doc Profiler idleTime
    Returns the seconds the program was asleep waiting for a timer, or the
    host was running its own code between calls into Io, while the
    profiler was on. They are in no method's time.
    */

    return IONUMBER(IOSTATE->profilerIdleTime);
}

IO_METHOD(IoProfiler, measuringTime) {
    /*doc Profiler measuringTime
    Returns the seconds that reading the clock took, by the profiler's
    own estimate. They have been taken out of the times it reports, and
    are how much longer the code ran for being profiled, at the least.
    */

    return IONUMBER(IOSTATE->profilerClockCost * (double)IOSTATE->profilerCharges);
}

IO_METHOD(IoProfiler, collectedTime) {
    /*doc Profiler collectedTime
    Returns the seconds charged to blocks that the collector has since
    freed, which entries can no longer list: blocks made for one use, such
    as the one each future's proxy has.
    */

    return IONUMBER(IOSTATE->profilerFreedTime);
}

IO_METHOD(IoProfiler, collectedSteps) {
    //doc Profiler collectedSteps Returns the evaluator steps charged to blocks that have since been freed.

    return IONUMBER((double)IOSTATE->profilerFreedSteps);
}

/*cdoc Profiler IoProfiler_proto(state)
Creates the Profiler singleton: an IoObject with a `type` slot and its
method table. It is reached by name from the lobby, and there is nothing
to clone: what is gathered lives on each Block and in the IoState.
*/
IoObject *IoProfiler_proto(void *state) {
    IoMethodTable methodTable[] = {
        {"reset", IoProfiler_reset},
        {"start", IoProfiler_start},
        {"stop", IoProfiler_stop},
        {"isOn", IoProfiler_isOn},
        {"timedObjects", IoProfiler_timedObjects},
        {"topLevelTime", IoProfiler_topLevelTime},
        {"topLevelSteps", IoProfiler_topLevelSteps},
        {"collectedTime", IoProfiler_collectedTime},
        {"measuringTime", IoProfiler_measuringTime},
        {"idleTime", IoProfiler_idleTime},
        {"collectingTime", IoProfiler_collectingTime},
        {"collectedSteps", IoProfiler_collectedSteps},
        {NULL, NULL},
    };

    IoObject *self = IoObject_new(state);
    IoObject_setSlot_to_(self, IOSYMBOL("type"), IOSYMBOL("Profiler"));
    IoObject_addMethodTable_(self, methodTable);
    return self;
}
