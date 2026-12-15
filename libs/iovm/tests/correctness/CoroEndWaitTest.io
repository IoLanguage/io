CoroEndWaitTest := UnitTest clone do(
	// Coroutine endWaitWith(anException) ends the wait a coroutine is in:
	// the exception is raised in that coroutine where it waits. It is what
	// cancelling a call and timing one out are to be built on.

	stop := method(text, Exception clone setError(text))

	// coroDoLater runs its code with the receiver as self, so each test
	// puts the code in a method of an object made for it
	worker := method(
		o := Object clone
		o log := list()
		o note := method(e, log append(if(e, e error, "no exception")))
		o
	)

	testAWaitOnATimerIsEnded := method(
		o := worker
		o run := method(note(try(wait(10))))
		c := o coroDoLater(run)
		yield
		assertEquals(1, Scheduler timers size)
		c endWaitWith(stop("stop waiting"))
		assertEquals(list(), o log)
		yield
		assertEquals(list("stop waiting"), o log)
		// The wait's timer went with it
		assertEquals(0, Scheduler timers size)
		assertTrue(c isFinished)
	)

	testAPauseIsEnded := method(
		o := worker
		o run := method(note(try(pause)))
		c := o coroDoLater(run)
		yield
		c endWaitWith(stop("stop pausing"))
		yield
		assertEquals(list("stop pausing"), o log)
	)

	testAYieldIsEnded := method(
		o := worker
		o run := method(note(try(loop(yield))))
		c := o coroDoLater(run)
		yield
		c endWaitWith(stop("stop yielding"))
		yield
		assertEquals(list("stop yielding"), o log)
	)

	testAWaitOnAFutureIsEndedAndTheFutureIsNot := method(
		a := Object clone
		a slow := method(wait(0.02); 7)
		f := a futureSend(slow)
		o := worker
		o f := f
		o run := method(note(try(self getSlot("f") + 1)))
		c := o coroDoLater(run)
		yield
		assertEquals(1, f _future parkedCoros size)
		c endWaitWith(stop("give up"))
		yield
		assertEquals(list("give up"), o log)
		// Only that coroutine's wait ended. The message runs on, and
		// anything else that uses the result gets it.
		assertEquals("pending", f _future state)
		assertEquals(0, f _future parkedCoros size)
		assertNil(c waitingFuture)
		assertEquals(8, f + 1)
	)

	testTheCodeCanCatchItAndCarryOn := method(
		o := worker
		o run := method(
			note(try(wait(10)))
			wait(0.01)
			log append("carried on")
		)
		c := o coroDoLater(run)
		yield
		c endWaitWith(stop("first wait only"))
		while(c isFinished not, yield)
		assertEquals(list("first wait only", "carried on"), o log)
	)

	testUncaughtItEndsTheCoroutine := method(
		o := worker
		o run := method(wait(10); log append("never"))
		c := o coroDoLater(run)
		c setSlot("handleException", method(e, self seen := e error))
		yield
		c endWaitWith(stop("uncaught"))
		yield
		assertTrue(c isFinished)
		assertEquals("uncaught", c seen)
		assertEquals(list(), o log)
		assertEquals("uncaught", c exception error)
	)

	testItIsRaisedInTheCoroutineOfTheInnermostTry := method(
		o := worker
		o run := method(
			outer := try(
				inner := try(wait(10))
				log append("inner: " .. if(inner, inner error, "none"))
				wait(10)
			)
			log append("outer: " .. if(outer, outer error, "none"))
		)
		c := o coroDoLater(run)
		yield
		// c is waiting for the outer try's coroutine, which is waiting
		// for the inner one's, which is the one on the timer
		assertFalse(c innermost isIdenticalTo(c))
		assertTrue(c runningChild runningChild isIdenticalTo(c innermost))
		assertNil(c innermost runningChild)
		c endWaitWith(stop("one"))
		yield
		assertEquals(list("inner: one"), o log)
		assertTrue(c runningChild isIdenticalTo(c innermost))
		c endWaitWith(stop("two"))
		yield
		assertEquals(list("inner: one", "outer: two"), o log)
		assertTrue(c isFinished)
	)

	testACoroutineThatIsNotWaitingGetsItAtItsNextWait := method(
		o := worker
		o run := method(
			log append("started")
			n := 0
			1000 repeat(n = n + 1)
			log append(n)
			note(try(yield))
		)
		c := o coroDoLater(run)
		// It has not run yet
		c endWaitWith(stop("early"))
		yield; yield
		// Code that does not wait is not interrupted
		assertEquals(list("started", 1000, "early"), o log)
	)

	testOneLeftForTheCurrentCoroutineIsRaisedAtItsNextWait := method(
		Coroutine currentCoroutine endWaitWith(stop("mine"))
		e := try(wait(0.01))
		assertEquals("mine", e error)
		assertNil(Coroutine currentCoroutine waitException)
		// and only once
		assertNil(try(wait(0.01)))
	)

	testOneATryNeverCameToIsForTheNextWaitAfterIt := method(
		Coroutine currentCoroutine endWaitWith(stop("later"))
		// This try's code does not wait
		assertNil(try(1 + 1))
		e := try(yield; wait(0.01))
		assertEquals("later", e error)
	)

	testTheLastOneReplacesTheOneBefore := method(
		o := worker
		o run := method(note(try(wait(10))))
		c := o coroDoLater(run)
		yield
		c endWaitWith(stop("first"))
		c endWaitWith(stop("second"))
		yield
		assertEquals(list("second"), o log)
	)

	testAFinishedCoroutineIsLeftAlone := method(
		c := coroDoLater(1)
		yield
		assertTrue(c isFinished)
		assertTrue(c endWaitWith(stop("too late")) isIdenticalTo(c))
		assertNil(c waitException)
	)

	testTheCurrentCoroutineIsRunningNoChild := method(
		assertNil(Coroutine currentCoroutine runningChild)
		assertTrue(Coroutine currentCoroutine innermost isIdenticalTo(Coroutine currentCoroutine))
		inTry := nil
		try(inTry = Coroutine currentCoroutine tryCaller runningChild isNil)
		// Seen from the body, the coroutine around the try is waiting
		// for the body's coroutine, which is the current one
		assertFalse(inTry)
	)

	testAnActorsMessageIsEndedAndTheActorGoesOn := method(
		a := Object clone
		a slow := method(wait(10); "slept")
		a quick := method("quick")
		f := a futureSend(slow)
		g := a futureSend(quick)
		yield; yield
		// The message is waiting in the coroutine of the actor loop's try
		a actorCoroutine endWaitWith(stop("cancelled"))
		e := try(f + "")
		assertEquals("cancelled", e error)
		assertEquals("rejected", f _future state)
		assertEquals("quick", g .. "")
	)

	testTheExceptionShowsWhereTheWaitWas := method(
		o := worker
		// (not as the method's last message: a tail call leaves no frame)
		o run := method(wait(10); nil)
		c := o coroDoLater(run)
		c setSlot("handleException", method(e, self trace := e backTraceString))
		yield
		c endWaitWith(stop("where"))
		yield
		assertTrue(c trace containsSeq("where"))
		assertTrue(c trace containsSeq("wait"))
	)
)
