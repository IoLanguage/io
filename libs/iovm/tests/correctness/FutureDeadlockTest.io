FutureDeadlockTest := UnitTest clone do(
	// A coroutine that waits on a Future is checked first: if the actor
	// that will run the message can't get to it until this wait is over,
	// the wait raises instead of parking. Io had this until the actors
	// were rewritten in Io in 2005; since then such a wait parked for
	// good, and the program ended with "nothing left to resume".

	isDeadlock := method(e,
		e isNil not and(e isKindOf(Future Deadlock)) and(e error beginsWithSeq("Future deadlock"))
	)

	testAnActorWaitingOnItsOwnLaterMessage := method(
		a := Object clone
		a second := method(2)
		a first := method(
			self later := self futureSend(second)
			later + 1
		)
		f := a futureSend(first)
		e := try(f + 0)
		assertTrue(isDeadlock(e))
		assertTrue(e error containsSeq("'second'"))
		assertEquals("rejected", f _future state)
		// The wait failed, not the message it waited for: the actor
		// goes on to it
		assertEquals(2, a later + 0)
	)

	testTwoActorsWaitingOnEachOther := method(
		a := Object clone
		b := Object clone
		a ask := method(other, other futureSend(answer(self)) + 1)
		a extra := method(10)
		b answer := method(other, other futureSend(extra) + 1)
		f := a futureSend(ask(b))
		e := try(f + 0)
		// Raised in b, where the wait would have closed the circle. That
		// fails b's message, so a's wait on it raises the same exception.
		assertTrue(isDeadlock(e))
		assertTrue(e error containsSeq("'extra'"))
	)

	testThreeActorsInACircle := method(
		a := Object clone
		b := Object clone
		c := Object clone
		a start := method(b, c, b futureSend(middle(self, c)) + 1)
		a extra := method(10)
		b middle := method(a, c, c futureSend(last(a)) + 1)
		c last := method(a, a futureSend(extra) + 1)
		e := try(a futureSend(start(b, c)) + 0)
		assertTrue(isDeadlock(e))
		assertTrue(e error containsSeq("'extra'"))
	)

	testTheCircleCanCloseAtEitherEnd := method(
		// b parks on a's later message while a is on a timer, which is
		// not a deadlock yet. It becomes one when a then waits on b.
		a := Object clone
		b := Object clone
		a first := method(other,
			self fromB := other futureSend(answer(self))
			wait(0.02)
			fromB + 1
		)
		a extra := method(10)
		b answer := method(other, other futureSend(extra) + 1)
		f := a futureSend(first(b))
		e := try(f + 0)
		assertTrue(isDeadlock(e))
		assertTrue(e error containsSeq("'answer'"))
		// a's wait failed, so a went on to extra, and b's wait ended
		assertEquals(11, a fromB + 0)
	)

	testACaughtDeadlockLetsTheMessageCarryOn := method(
		// try runs its code in a coroutine of its own. The actor's
		// coroutine waits for that one, so it counts as waiting too.
		a := Object clone
		a second := method(2)
		a first := method(
			later := self futureSend(second)
			e := try(later + 1)
			if(e, "caught", "no exception")
		)
		assertEquals("caught", a futureSend(first) asString)
	)

	testCatchTellsADeadlockFromOtherFailures := method(
		a := Object clone
		a second := method(2)
		a first := method(
			later := self futureSend(second)
			caught := "nothing"
			e := try(later + 1)
			e catch(Future Deadlock, caught = "deadlock")
			e = try(Exception raise("something else"))
			rest := e catch(Future Deadlock, caught = "wrong")
			list(caught, rest isNil)
		)
		r := a futureSend(first)
		assertEquals("deadlock", r first)
		assertFalse(r last)
	)

	testAChainThatEndsIsNotADeadlock := method(
		a := Object clone
		b := Object clone
		c := Object clone
		a start := method(b, c, b futureSend(middle(c)) + 1)
		b middle := method(c, c futureSend(last) + 1)
		c last := method(wait(0.01); 40)
		assertEquals(42, a futureSend(start(b, c)) + 0)
	)

	testTwoPathsToOneActorAreNotADeadlock := method(
		a := Object clone
		b := Object clone
		c := Object clone
		d := Object clone
		a start := method(b, c, d,
			x := b futureSend(ask(d))
			y := c futureSend(ask(d))
			x + y
		)
		b ask := method(d, d futureSend(value) + 1)
		c ask := method(d, d futureSend(value) + 2)
		d value := method(wait(0.01); 10)
		assertEquals(23, a futureSend(start(b, c, d)) + 0)
	)

	testAnActorCanWaitOnMessagesItSendsBackAndForth := method(
		// a waits on b, and b sends to a without waiting for the answer
		a := Object clone
		b := Object clone
		a got := list()
		a note := method(v, got append(v); v)
		a start := method(b, b futureSend(work(self)) + 1)
		b work := method(a, a asyncSend(note("from b")); 41)
		assertEquals(42, a futureSend(start(b)) + 0)
		while(a got isEmpty, yield)
		assertEquals(list("from b"), a got)
	)

	testAPlainCallIsNotOnTheActorsCoroutine := method(
		// The same method that deadlocks as a queued message is fine when
		// it is called directly: the caller's coroutine waits, and the
		// actor's own is free to run the message.
		a := Object clone
		a second := method(2)
		a first := method(self futureSend(second) + 1)
		assertEquals(3, a first)
	)

	testOnlyACoroutineParkedOnTheFutureCounts := method(
		f := Future clone
		assertEquals(list(), f parkedCoros)

		done := Coroutine clone
		done setRunTarget(Object) setRunLocals(Object) setRunMessage(message(nil))
		done run
		assertTrue(done isFinished)
		done setSlot("waitingFuture", f)

		elsewhere := Coroutine clone
		f setWaitingCoros(list(done, elsewhere))
		// One has finished and the other isn't waiting on f
		assertEquals(list(), f parkedCoros)

		elsewhere setSlot("waitingFuture", f)
		assertEquals(1, f parkedCoros size)
		f stopWaiting(elsewhere)
		assertEquals(list(), f parkedCoros)
		assertNil(elsewhere waitingFuture)
		assertEquals(1, f waitingCoros size)
	)

	testACoroutineNothingWaitsForIsAnsweredAtOnce := method(
		// Not an actor's coroutine, and not inside a try: wouldDeadlock
		// answers without walking anything
		f := Future clone
		assertFalse(f wouldDeadlock(Coroutine clone))
		a := Object clone
		a second := method(2)
		g := a futureSend(second)
		assertFalse(g _future wouldDeadlock(Coroutine clone))
		assertEquals(2, g + 0)
	)

	testAWaitThatEndsClearsWhatItRecorded := method(
		a := Object clone
		a slow := method(wait(0.01); 5)
		f := a futureSend(slow)
		coro := Coroutine currentCoroutine
		assertEquals(6, f + 1)
		assertNil(coro waitingFuture)
	)
)
