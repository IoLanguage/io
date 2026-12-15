NoSliceTest := UnitTest clone do(
	// Coroutines switch only where code waits or yields. A host that runs
	// Io in time slices (the browser and Node build) can park a coroutine
	// anywhere else, except in a method marked with setNoSlice. The VM's
	// bookkeeping for coroutines, Futures and actors is marked. What a
	// slice then does is tested from the host: browser/test/vm.test.mjs.

	testAMethodIsNotMarkedUnlessAsked := method(
		m := method(1)
		assertFalse(getSlot("m") noSlice)
		assertTrue(getSlot("m") setNoSlice(true) noSlice)
		assertFalse(getSlot("m") setNoSlice(false) noSlice)
	)

	testSetNoSliceReturnsTheMethod := method(
		m := method(1)
		assertTrue(getSlot("m") setNoSlice(true) isIdenticalTo(getSlot("m")))
	)

	testACloneKeepsTheMark := method(
		m := method(1) setNoSlice(true)
		assertTrue(getSlot("m") clone noSlice)
	)

	testAMarkedMethodRunsAsBefore := method(
		o := Object clone
		o twice := method(n, n * 2) setNoSlice(true)
		assertEquals(42, o twice(21))
	)

	marked := method(proto, names,
		names select(name, proto getSlot(name) noSlice not)
	)

	testTheSchedulersBookkeepingIsMarked := method(
		assertEquals(list(), marked(Scheduler,
			list("addTimerAt", "addTimer", "removeTimerFor", "wakeExpiredTimers", "idleUntilNextTimer")))
		assertEquals(list(), marked(Coroutine, list("yield", "pause", "resumeLater")))
		assertEquals(list(), marked(Object, list("wait", "coroDo")))
	)

	testTheFutureAndActorBookkeepingIsMarked := method(
		assertEquals(list(), marked(Future,
			list("setResult", "setError", "wakeWaiters", "waitOnResult", "stopWaiting")))
		assertEquals(list(), marked(Object,
			list("actorRun", "actorStart", "actorEnqueue", "actorWaitForMessage", "actorTakeOver")))
	)

	testWhatRunsAMessagesCodeIsNotMarked := method(
		// Marked, these would keep a slice from ending for as long as the
		// code they run took: an actor's message, a try's body, the
		// arguments of a send.
		names := list("actorProcessQueue", "actorPerform", "actorReport", "actorFailed",
			"actorSend", "actorFutureFor", "actorSendForProxy", "futureSend", "asyncSend", "try", "coroDoLater")
		assertEquals(names, marked(Object, names))
	)

	testTheProxyIsMadeBeforeTheMessageIsQueued := method(
		// From the moment the message is on the queue the actor can run
		// it, and a result that arrives before there is a proxy has
		// nothing to become.
		a := Object clone
		a seen := list()
		a actorEnqueue := method(f, seen append(f hasLocalSlot("proxy")); resend)
		a two := method(2)
		assertEquals(3, a futureSend(two) + 1)
		a asyncSend(two)
		assertEquals(list(true, false), a seen)
	)

	testAProxyForASettledFutureSendsOnToTheResult := method(
		// It has not become the result, and never will. The message goes
		// to the result all the same, and does not come back to the proxy.
		f := Future clone
		f setResult(5)
		p := f futureProxy
		assertEquals(6, p + 1)
		assertEquals(7, p + 2)
	)

	testAProxyForAFailedFutureRaisesEachTime := method(
		f := Future clone
		f setError(Exception clone setError("no good"))
		p := f futureProxy
		e := try(p + 1)
		assertEquals("no good", e error)
		e = try(p + 1)
		assertEquals("no good", e error)
	)

	testAnActorSleepsOnlyOnAnEmptyQueue := method(
		a := Object clone
		a got := list()
		a note := method(v, got append(v); v)
		assertEquals(1, a futureSend(note(1)) + 0)
		// Its coroutine is paused in actorWaitForMessage now. With a
		// message on the queue it does not pause.
		a actorQueue append(Future clone)
		assertTrue(a actorWaitForMessage isIdenticalTo(a))
		a actorQueue removeFirst
		assertEquals(2, a futureSend(note(2)) + 0)
		assertEquals(list(1, 2), a got)
	)
)
