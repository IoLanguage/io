CoroFinishTest := UnitTest clone do(
	// Where control goes when a coroutine runs to its end.
	//
	// It used to go to the coroutine that first started it, wherever that
	// one was by then. A coroutine starts another by switching to it from
	// yield or pause, so the starter was on the run queue, or waiting on a
	// timer or a Future, or inside a try whose body was waiting. It was
	// resumed there, and after a yield its entry stayed on the run queue to
	// resume it once more at some later wait.
	//
	// Now control goes back to the coroutine that switched to the finished
	// one, if it is still parked in that switch, and that coroutine's yield
	// or pause carries on with the run queue.

	me := method(Coroutine currentCoroutine)

	testYieldLeavesNoEntryBehind := method(
		coroDoLater(1)
		yield
		assertFalse(Scheduler yieldingCoros contains(me))
		assertEquals(0, Scheduler yieldingCoros size)
	)

	testATryWhoseBodyWaitsKeepsItsException := method(
		// The entry left behind resumed this coroutine while the try's
		// body was waiting: try returned nil and the exception was lost.
		coroDoLater(1)
		yield
		e := try(wait(0.01); Exception raise("after the wait"))
		assertEquals("after the wait", e ?error)
	)

	testACoroutineFinishingDoesNotEndItsStartersTry := method(
		// The coroutine started here finishes while this one is inside a
		// try whose body is waiting.
		s := Sequence clone
		c := coroFor(wait(0.02); s appendSeq("c."))
		Scheduler yieldingCoros atInsert(0, c)
		yield
		e := try(wait(0.06); s appendSeq("body."); Exception raise("after the wait"))
		assertEquals("after the wait", e ?error)
		assertEquals("c.body.", s asString)
	)

	testACoroutineWhoseTryWaitedFinishes := method(
		// c is waiting for the coroutine of its try, and it is that one
		// which is resumed when the timer runs out. When c then finishes,
		// control goes back to the coroutine that made that switch.
		s := Sequence clone
		c := coroFor(try(wait(0.02)); s appendSeq("c."))
		Scheduler yieldingCoros atInsert(0, c)
		yield
		e := try(wait(0.06); s appendSeq("body."); Exception raise("after the wait"))
		assertEquals("after the wait", e ?error)
		assertEquals("c.body.", s asString)
	)

	testTheQueueEmptiesWhenCoroutinesFinish := method(
		// Scheduler waitForCorosToComplete never returned: the caller's
		// own entries were left on the queue. Bounded here, so that the
		// fault fails the test and doesn't hang the suite.
		s := Sequence clone
		a := coroFor(3 repeat(s appendSeq("a"); yield))
		b := coroFor(3 repeat(s appendSeq("b"); yield))
		Scheduler yieldingCoros append(a)
		Scheduler yieldingCoros append(b)
		n := 0
		while(Scheduler yieldingCoros size > 0 and(n < 20), n = n + 1; yield)
		assertEquals(0, Scheduler yieldingCoros size)
		assertEquals("ababab", s asString)
		assertTrue(a isFinished and(b isFinished))
		Scheduler waitForCorosToComplete
	)

	testYieldGivesEveryQueuedCoroutineATurn := method(
		// The first one finishing used to bring control straight back
		s := Sequence clone
		a := coroFor(s appendSeq("a"))
		b := coroFor(s appendSeq("b"))
		c := coroFor(s appendSeq("c"))
		list(a, b, c) foreach(x, Scheduler yieldingCoros append(x))
		yield
		assertEquals("abc", s asString)
		assertEquals(0, Scheduler yieldingCoros size)
	)

	testPauseIsNotEndedByACoroutineFinishing := method(
		// Only b resumes this coroutine. a finishing must not.
		s := Sequence clone
		current := me
		a := coroFor(s appendSeq("a."))
		b := coroFor(s appendSeq("b."); current resumeLater)
		Scheduler yieldingCoros append(a)
		Scheduler yieldingCoros append(b)
		current pause
		assertEquals("a.b.", s asString)
	)

	testAPauseNothingCanEndIsAnError := method(
		// The last other coroutine finishes with this one paused: nothing
		// is left that could resume it
		c := coroFor(1)
		Scheduler yieldingCoros append(c)
		e := try(Coroutine currentCoroutine pause)
		assertTrue(e error containsSeq("nothing left to resume"))
	)

	testWaitIsOnTimeWhenOtherCoroutinesFinish := method(
		a := coroFor(1)
		b := coroFor(wait(0.01))
		Scheduler yieldingCoros append(a)
		Scheduler yieldingCoros append(b)
		t := Date clone now asNumber
		wait(0.05)
		assertTrue(Date clone now asNumber - t >= 0.05)
		assertTrue(Scheduler timers isEmpty)
		assertEquals(0, Scheduler yieldingCoros size)
	)

	testResumeAnswersNilWhenTheCoroutineFinished := method(
		c := coroFor(1)
		assertNil(c resume)
		assertTrue(c isFinished)
		assertEquals(1, c result)
	)

	testResumeAnswersTheCoroutineWhenResumedBack := method(
		current := me
		c := coroFor(current resume; 2)
		assertTrue(c resume == c)
		assertFalse(c isFinished)
		// and nil once c has run to its end
		assertNil(c resume)
		assertEquals(2, c result)
	)

	testCoroDoLeavesNoEntryBehind := method(
		coroDo(1)
		assertEquals(0, Scheduler yieldingCoros size)
		e := try(wait(0.01); Exception raise("after the wait"))
		assertEquals("after the wait", e ?error)
	)

	testCoroDoReturnsWhenItsCoroutineYields := method(
		s := Sequence clone
		c := coroDo(s appendSeq("1."); yield; s appendSeq("3."))
		s appendSeq("2.")
		assertFalse(c isFinished)
		yield
		assertTrue(c isFinished)
		assertEquals("1.2.3.", s asString)
		assertEquals(0, Scheduler yieldingCoros size)
	)

	testAnExceptionThatEndsACoroutinePassesControlOn := method(
		s := Sequence clone
		a := coroFor(Exception raise("ends a"))
		a setSlot("handleException", method(e, nil))
		b := coroFor(s appendSeq("b."))
		Scheduler yieldingCoros append(a)
		Scheduler yieldingCoros append(b)
		yield
		assertEquals("b.", s asString)
		assertEquals("ends a", a exception error)
		assertEquals(0, Scheduler yieldingCoros size)
	)

	testAContinueThatEndsACoroutine := method(
		// its result was a NULL pointer, which the collector then followed
		c := coroFor(continue)
		c resume
		Collector collect
		Collector collect
		assertNil(c result)
	)

	testATryWaitsForItsBodyWhenNobodyIsLeftToResume := method(
		// c ends after r, which resumed it, has ended. This coroutine, in
		// its try, is not the one to go to: the body of the try is.
		r := nil; c := nil; log := list()
		c = coroFor(r resume; log append("c end"))
		r = coroFor(yield; c resume; log append("r end"))
		Scheduler yieldingCoros append(r)
		yield
		e := try(yield; log append("body end"); Exception raise("from the body"))
		assertEquals(log, list("r end", "c end", "body end"))
		assertNotNil(e)
		assertEquals(e error, "from the body")
	)

	testTwoCoroutinesYieldInMapBodies := method(
		// the name is found on self, not on the locals map runs its body in
		o := Object clone do(
			work := method(v, yield; v)
			go := method(l, list(l) map(v, work(v)))
		)
		ra := nil; rb := nil
		a := coroFor(ra = o go("a")); b := coroFor(rb = o go("b"))
		Scheduler yieldingCoros append(a) append(b)
		Scheduler waitForCorosToComplete
		assertEquals(ra, list("a"))
		assertEquals(rb, list("b"))
	)
)
