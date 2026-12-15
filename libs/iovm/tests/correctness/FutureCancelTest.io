FutureCancelTest := UnitTest clone do(
	// Future cancel ends one call and nothing else. A message that has
	// not started is taken off the queue; one that is running has a Future
	// Cancelled raised where it waits. Future timeout is a cancel made by
	// a timer, with a Future Timeout.

	actor := method(
		a := Object clone
		a log := list()
		a slow := method(n, log append("start " .. n); wait(10); log append("end " .. n); n)
		a quick := method(n, log append("quick " .. n); n)
		a
	)

	// The exception that using the result raises, or nil
	failure := method(p, try(p + 0))

	testARunningMessageIsCancelledAndTheActorGoesOn := method(
		a := actor
		f := a futureSend(slow(1))
		g := a futureSend(quick(2))
		yield; yield
		assertEquals(list("start 1"), a log)
		assertTrue(f _future cancel isIdenticalTo(f _future))
		e := failure(f)
		assertTrue(e isKindOf(Future Cancelled))
		assertEquals("Future cancelled: 'slow' was cancelled before it finished.", e error)
		assertEquals("rejected", f _future state)
		assertEquals(2, g + 0)
		assertEquals(list("start 1", "quick 2"), a log)
		assertEquals(0, Scheduler timers size)
	)

	testAMessageThatHasNotStartedNeverRuns := method(
		a := actor
		f := a futureSend(slow(1))
		g := a futureSend(quick(2))
		h := a futureSend(quick(3))
		yield; yield
		g _future cancel
		// It fails at once, with the first message still running
		assertEquals("rejected", g _future state)
		assertTrue(failure(g) isKindOf(Future Cancelled))
		assertEquals(2, a actorQueue size)
		f _future cancel
		assertEquals(3, h + 0)
		assertEquals(list("start 1", "quick 3"), a log)
	)

	testCancellingTheOnlyMessageBeforeTheActorHasRun := method(
		a := actor
		f := a futureSend(quick(1))
		f _future cancel
		assertTrue(failure(f) isKindOf(Future Cancelled))
		assertEquals(2, a futureSend(quick(2)) + 0)
		assertEquals(list("quick 2"), a log)
	)

	testAMethodThatCatchesItHasStillBeenCancelled := method(
		a := actor
		a stubborn := method(
			e := try(wait(10))
			log append("caught " .. e type)
			"returned anyway"
		)
		f := a futureSend(stubborn)
		yield; yield
		f _future cancel
		assertTrue(failure(f) isKindOf(Future Cancelled))
		// Its own handler ran first
		assertEquals(list("caught Cancelled"), a log)
	)

	testAMethodThatThenRaisesSomethingElseHasStillBeenCancelled := method(
		a := actor
		a angry := method(
			e := try(wait(10))
			Exception raise("something else")
		)
		a handleActorException := method(e, future, log append(e type))
		f := a futureSend(angry)
		yield; yield
		f _future cancel
		e := failure(f)
		assertTrue(e isKindOf(Future Cancelled))
		assertEquals(list("Cancelled"), a log)
	)

	testCodeThatNeverWaitsAgainRunsToItsEndAndItsResultIsDropped := method(
		a := actor
		a mine := nil
		a heedless := method(
			mine cancel
			x := 0
			100 repeat(x = x + 1)
			log append("ran on to " .. x)
			x
		)
		f := a futureSend(heedless)
		a mine = f _future
		g := a futureSend(slow(2))
		assertTrue(failure(f) isKindOf(Future Cancelled))
		assertEquals(list("ran on to 100"), a log)
		// The exception it never came to is not raised in the next
		// message's wait
		yield; yield
		assertEquals(list("ran on to 100", "start 2"), a log)
		assertNil(a actorCoroutine waitException)
		assertNil(a actorCoroutine innermost waitException)
		g _future cancel
		assertTrue(failure(g) isKindOf(Future Cancelled))
	)

	testEveryWaiterGetsTheCancel := method(
		a := actor
		f := a futureSend(slow(1))
		o := Object clone
		o f := f
		o got := list()
		o run := method(e := try(self getSlot("f") + 0); got append(e type))
		o coroDoLater(run)
		o coroDoLater(run)
		yield; yield
		assertEquals(2, f _future parkedCoros size)
		f _future cancel
		yield; yield
		assertEquals(list("Cancelled", "Cancelled"), o got)
		// and anything that uses it later
		assertTrue(failure(f) isKindOf(Future Cancelled))
		assertTrue(failure(f) isKindOf(Future Cancelled))
	)

	testACancelIsNotPassedOn := method(
		// a's message is waiting on b's. Cancelling a's leaves b's alone.
		a := actor
		b := actor
		b steady := method(wait(0.02); log append("b done"); 5)
		a ask := method(other, self inner := other futureSend(steady); inner + 1)
		f := a futureSend(ask(b))
		yield; yield; yield
		f _future cancel
		assertTrue(failure(f) isKindOf(Future Cancelled))
		assertEquals("pending", a inner _future state)
		assertEquals(5, a inner + 0)
		assertEquals(list("b done"), b log)
	)

	testCancelDoesNothingToASettledFuture := method(
		a := actor
		f := a futureSend(quick(1))
		assertEquals(1, f + 0)
		done := Future clone setResult(3)
		assertTrue(done cancel isIdenticalTo(done))
		assertEquals("resolved", done state)
		assertEquals(3, done waitOnResult)
		failed := Future clone setError(Exception clone setError("first"))
		failed cancel
		assertEquals("first", failed error error)
	)

	testCancellingTwiceIsCancellingOnce := method(
		a := actor
		f := a futureSend(slow(1))
		yield; yield
		f _future cancel
		first := f _future cancelledWith
		assertTrue(first isKindOf(Future Cancelled))
		f _future cancelWith(Exception clone setError("another"))
		assertTrue(f _future cancelledWith isIdenticalTo(first))
		assertTrue(failure(f) isIdenticalTo(first))
	)

	testAFutureWithNoMessage := method(
		f := Future clone
		f cancel
		assertEquals("rejected", f state)
		assertEquals("Future cancelled: the Future was cancelled before it finished.", f error error)
		e := try(f waitOnResult)
		assertTrue(e isKindOf(Future Cancelled))
	)

	testCatchTellsACancelFromOtherFailures := method(
		a := actor
		f := a futureSend(slow(1))
		yield; yield
		f _future cancel
		caught := "nothing"
		e := failure(f)
		e catch(Future Deadlock, caught = "wrong") catch(Future Cancelled, caught = "cancelled")
		assertEquals("cancelled", caught)
		assertFalse(e isKindOf(Future Timeout))
	)

	testATimeoutCancelsWithATimeout := method(
		a := actor
		f := a futureSend(slow(1))
		g := a futureSend(quick(2))
		assertTrue(f _future timeout(0.02) isIdenticalTo(f _future))
		e := failure(f)
		assertTrue(e isKindOf(Future Timeout))
		// which is a cancel
		assertTrue(e isKindOf(Future Cancelled))
		assertEquals("Future timeout: 'slow' did not finish within 0.02 seconds.", e error)
		assertEquals(2, g + 0)
		assertEquals(list("start 1", "quick 2"), a log)
		assertNil(f _future timeoutCoro)
	)

	testATimeoutThatIsNotNeededLeavesNothingBehind := method(
		a := actor
		f := a futureSend(quick(1))
		f _future timeout(30)
		future := f _future
		assertEquals(1, f + 0)
		assertNil(future timeoutCoro)
		// Its timer would have kept the program from ending for 30 seconds
		assertEquals(0, Scheduler timers size)
		yield; yield
		assertEquals("resolved", future state)
	)

	testATimeoutStoppedBeforeItsCoroutineRan := method(
		f := Future clone
		f timeout(30)
		c := f timeoutCoro
		f stopTimeout
		assertNil(f timeoutCoro)
		yield; yield
		assertEquals(0, Scheduler timers size)
		assertEquals("pending", f state)
		assertFalse(Scheduler yieldingCoros contains(c))
	)

	testTheTimeCountsTheWaitInTheQueue := method(
		a := actor
		f := a futureSend(slow(1))
		g := a futureSend(quick(2))
		g _future timeout(0.02)
		e := failure(g)
		assertTrue(e isKindOf(Future Timeout))
		// It never ran
		assertEquals(list("start 1"), a log)
		f _future cancel
		failure(f)
	)

	testALaterTimeoutReplacesTheOneBefore := method(
		a := actor
		f := a futureSend(slow(1))
		f _future timeout(30)
		f _future timeout(0.02)
		e := failure(f)
		assertEquals("Future timeout: 'slow' did not finish within 0.02 seconds.", e error)
		assertEquals(0, Scheduler timers size)
	)

	testATimeoutOnASettledFutureDoesNothing := method(
		f := Future clone setResult(1)
		f timeout(0.01)
		assertNil(f timeoutCoro)
		wait(0.03)
		assertEquals("resolved", f state)
	)

	testTheHandlerIsToldAndTheDefaultPrintsNothing := method(
		a := actor
		a told := list()
		a handleActorException := method(e, future, told append(e type); resend)
		f := a actorSend(message(slow(1)), thisContext)
		yield; yield
		f cancel
		yield; yield
		assertEquals("rejected", f state)
		assertEquals(list("Cancelled"), a told)
	)
)
