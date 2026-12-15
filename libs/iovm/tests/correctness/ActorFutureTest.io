ActorFutureTest := UnitTest clone do(
	// A message sent with futureSend that raised never settled its Future:
	// the actor printed the stack and whatever waited on the result waited
	// for good. The Future now holds the exception, and a coroutine that
	// waits on the result has it raised where it waits.

	// Its showStack records instead of printing
	QuietError := Exception clone do(
		shown := list()
		showStack := method(shown append(error); nil)
	)

	newActor := method(
		o := Object clone
		o double := method(n, n * 2)
		o fails := method(ActorFutureTest QuietError raise("boom"))
		o slowFails := method(wait(0.01); ActorFutureTest QuietError raise("slow boom"))
		o
	)

	setUp := method(QuietError shown empty)

	testAResultStillBecomesTheProxy := method(
		o := newActor
		f := o futureSend(double(2))
		future := f _future
		assertEquals("pending", future state)
		assertFalse(future isReady)
		assertEquals(5, f + 1)
		assertEquals("Number", f type)
		assertEquals("resolved", future state)
		assertTrue(future isReady)
		assertEquals(4, future result)
		assertNil(future error)
	)

	testAFailureIsRaisedWhereTheResultIsUsed := method(
		o := newActor
		f := o futureSend(fails)
		e := try(f + 1)
		assertEquals("boom", e error)
		// The waiter has it, so nothing is printed
		assertEquals(list(), QuietError shown)
	)

	testAFailedProxyRaisesEachTimeItIsUsed := method(
		o := newActor
		f := o futureSend(fails)
		e1 := try(f + 1)
		e2 := try(f asString)
		assertEquals("boom", e2 error)
		assertTrue(e1 == e2)
		// It has no result to become
		assertEquals("FutureProxy", f type)
		assertEquals("rejected", f _future state)
		assertTrue(f _future error == e1)
		assertNil(f _future result)
	)

	testAFailureAfterAWaitReachesTheWaiter := method(
		o := newActor
		f := o futureSend(slowFails)
		e := try(f + 1)
		assertEquals("slow boom", e error)
	)

	testEveryWaiterGetsTheFailure := method(
		o := newActor
		f := o futureSend(slowFails)
		user := Object clone
		user use := method(f, e := try(f + 1); e error)
		a := user clone futureSend(use(f))
		b := user clone futureSend(use(f))
		assertEquals("slow boom", a asString)
		assertEquals("slow boom", b asString)
		assertEquals("slow boom", try(f + 1) error)
	)

	testTheActorGoesOnAfterAFailure := method(
		o := newActor
		f := o futureSend(fails)
		g := o futureSend(double(4))
		assertEquals(9, g + 1)
		assertEquals("boom", try(f + 1) error)
		assertEquals(3, o futureSend(double(1)) + 1)
	)

	testWaitOnResultReturnsTheResult := method(
		o := newActor
		f := o futureSend(double(3))
		future := f _future
		assertEquals(6, future waitOnResult)
		// Already settled: it answers at once
		assertEquals(6, future waitOnResult)
	)

	testWaitOnResultRaisesTheFailure := method(
		o := newActor
		future := o futureSend(fails) _future
		assertEquals("boom", try(future waitOnResult) error)
		assertEquals("boom", try(future waitOnResult) error)
	)

	testAFutureSettlesOnce := method(
		future := Future clone
		future setResult(1)
		future setError(QuietError clone setError("late"))
		future setResult(2)
		assertEquals("resolved", future state)
		assertEquals(1, future result)
		assertNil(future error)
	)

	testAResultThatIsABlockIsNotCalled := method(
		o := newActor
		o count := 0
		o maker := method(block(count = count + 1))
		future := o futureSend(maker) _future
		r := future waitOnResult
		assertEquals("Block", getSlot("r") type)
		assertEquals(0, o count)
	)

	// ---- handleActorException ----

	testAnAsyncSendThatFailsIsPrinted := method(
		o := newActor
		o asyncSend(fails)
		yield; yield
		assertEquals(list("boom"), QuietError shown)
	)

	testTheHandlerIsSentTheExceptionAndTheFuture := method(
		o := newActor
		o seen := list()
		o handleActorException := method(e, future,
			seen append(list(e error, future state, future hasLocalSlot("proxy")))
		)
		f := o futureSend(fails)
		assertEquals("boom", try(f + 1) error)
		o asyncSend(fails)
		yield; yield
		assertEquals(list(list("boom", "rejected", true), list("boom", "rejected", false)), o seen)
		assertEquals(list(), QuietError shown)
	)

	testAHandlerWithOneArgumentStillWorks := method(
		o := newActor
		o seen := list()
		o handleActorException := method(e, seen append(e error))
		o asyncSend(fails)
		yield; yield
		assertEquals(list("boom"), o seen)
	)

	testAHandlerThatRaisesDoesNotStopTheActor := method(
		o := newActor
		o handleActorException := method(e, ActorFutureTest QuietError raise("handler failed"))
		f := o futureSend(fails)
		assertEquals("boom", try(f + 1) error)
		assertEquals(list("handler failed"), QuietError shown)
		assertEquals(5, o futureSend(double(2)) + 1)
	)

	// ---- an actor whose coroutine has been ended ----
	// A host can end a coroutine that is running (the browser build's
	// interruptBackground does). The object still held the finished
	// coroutine, so it never ran another message.

	testTheNextMessageWaitsForTheHandler := method(
		// A message that arrived while the handler was waiting found the
		// queue empty and woke the actor's coroutine out of the handler:
		// the message ran before the handler had finished.
		o := newActor
		o order := list()
		o hello := method(order append("hello"); 1)
		o handleActorException := method(e, future,
			order append("handler starts")
			wait(0.02)
			order append("handler ends")
		)
		o asyncSend(fails)
		while(o order isEmpty, yield)
		f := o futureSend(hello)
		assertEquals(2, f + 1)
		assertEquals(list("handler starts", "handler ends", "hello"), o order)
	)

	testAnActorWhoseCoroutineHasFinishedStartsAnother := method(
		o := newActor
		assertEquals(3, o futureSend(double(1)) + 1)
		c := Coroutine clone
		c setRunTarget(Lobby) setRunLocals(Lobby) setRunMessage(message(nil))
		c run
		assertTrue(c isFinished)
		o actorCoroutine := c
		assertEquals(5, o futureSend(double(2)) + 1)
		assertFalse(o actorCoroutine == c)
	)

	// An actor coroutine for `o` that is ended by an exception while it
	// has `future` in hand
	endedCoroFor := method(o, future,
		c := Coroutine clone
		c setRunTarget(o) setRunLocals(o) setRunMessage(message(ActorFutureTest QuietError raise("ended")))
		c setSlot("actorFuture", future)
		c setSlot("handleException", Future getSlot("actorCoroutineEnded"))
		o actorCoroutine := c
		c
	)

	testAnEndedCoroutineFailsTheMessageItHadInHand := method(
		o := newActor
		running := o actorSend(message(double(1)), self)
		p := running futureProxy
		next := o futureSend(double(5))
		// Take the actor's own coroutine off the run queue, and end one
		// in its place
		o actorCoroutine pause
		endedCoroFor(o, running) run
		assertEquals("rejected", running state)
		assertEquals("ended", try(p + 1) error)
		// The waiter has it, so nothing was printed
		assertEquals(list(), QuietError shown)
		// A new coroutine has the rest of the queue
		assertEquals(11, next + 1)
		assertEquals(3, o futureSend(double(1)) + 1)
	)

	testAnEndedCoroutineWithNothingInHandIsPrinted := method(
		o := newActor
		assertEquals(3, o futureSend(double(1)) + 1)
		endedCoroFor(o, nil) run
		assertEquals(list("ended"), QuietError shown)
		assertFalse(o hasLocalSlot("actorCoroutine"))
		assertEquals(5, o futureSend(double(2)) + 1)
	)

	testAnEndedCoroutineLeavesASettledMessageAlone := method(
		o := newActor
		f := o futureSend(double(1))
		assertEquals(3, f + 1)
		future := Future clone setResult(7)
		endedCoroFor(o, future) run
		assertEquals("resolved", future state)
		assertEquals(list("ended"), QuietError shown)
	)

	// ---- code a message carries ----

	testAReturnInCodeArgumentsEndsTheMessageOnly := method(
		// The return used to end the actor's loop, and with it the actor
		r := list(1, 2, 3) futureSend(foreach(v, if(v == 2, return v)))
		assertEquals(3, r + 1)
		l := list(1, 2, 3)
		a := l futureSend(foreach(v, if(v == 2, return v)))
		b := l futureSend(size)
		assertEquals(3, a + 1)
		assertEquals(4, b + 1)
	)

	// ---- the @ and @@ operators ----

	testTheSymbolsWarnOnceForEachPlace := method(
		o := newActor
		seen := list()
		old := Future getSlot("symbolWarning")
		Future warningsSeen := seen
		Future symbolWarning := method(text, warningsSeen append(text); self)
		results := list()
		2 repeat(f := o @double(2); results append(f + 1))
		2 repeat(o @@double(3); yield)
		Future setSlot("symbolWarning", getSlot("old"))
		Future removeSlot("warningsSeen")
		assertEquals(list(5, 5), results)
		assertEquals(2, seen size)
		assertTrue(seen at(0) containsSeq("'@' is deprecated"))
		assertTrue(seen at(0) containsSeq("futureSend"))
		assertTrue(seen at(0) containsSeq("ActorFutureTest.io"))
		assertTrue(seen at(1) containsSeq("'@@' is deprecated"))
		assertTrue(seen at(1) containsSeq("asyncSend"))
	)

	testTheWordsDoNotWarn := method(
		o := newActor
		seen := list()
		old := Future getSlot("symbolWarning")
		Future warningsSeen := seen
		Future symbolWarning := method(text, warningsSeen append(text); self)
		f := o futureSend(double(2))
		f + 1
		o asyncSend(double(3)); yield
		Future setSlot("symbolWarning", getSlot("old"))
		Future removeSlot("warningsSeen")
		assertEquals(list(), seen)
	)
)
