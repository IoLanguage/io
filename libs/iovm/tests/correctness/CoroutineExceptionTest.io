CoroutineExceptionTest := UnitTest clone do(
	// An exception that ended a coroutine started with coroDo, coroDoLater
	// or run was kept in the coroutine's exception slot and nothing said
	// so. The coroutine now sends itself handleException(e) as its last
	// act, which prints the exception unless something else is set to
	// receive it.

	// A coroutine for `src` that records what handleException is sent
	// instead of printing it.
	newCoro := method(src, seen,
		c := Coroutine clone
		c setRunTarget(Lobby) setRunLocals(Lobby) setRunMessage(Message fromString(src))
		c seen := seen
		c handleException := method(e, seen append(e error); nil)
		c
	)

	// Lets other coroutines run until `seen` has `n` entries
	yieldUntil := method(seen, n,
		turns := 0
		while(seen size < n and(turns < 50), yield; turns = turns + 1)
	)

	// Its showStack records instead of printing
	QuietError := Exception clone do(
		shown := list()
		showStack := method(shown append(error); nil)
	)

	testRunSendsHandleException := method(
		seen := list()
		c := newCoro("Exception raise(\"boom\")", seen)
		c run
		assertEquals(list("boom"), seen)
		assertEquals("boom", c exception error)
	)

	testAnErrorFromAPrimitive := method(
		seen := list()
		newCoro("list(1) at(\"x\")", seen) run
		newCoro("nil noSuchSlot", seen) run
		assertEquals(2, seen size)
		assertTrue(seen at(0) containsSeq("must be a Number"))
		assertTrue(seen at(1) containsSeq("does not respond"))
	)

	testAnErrorInsideAPrimitiveThatRunsIoCode := method(
		seen := list()
		newCoro("list(2, 1) sortBy(block(a, b, a noSuchSlot))", seen) run
		assertEquals(1, seen size)
	)

	testNothingIsSentWithoutAnException := method(
		seen := list()
		c := newCoro("1 + 1", seen)
		c run
		assertEquals(list(), seen)
		assertNil(c exception)
		assertEquals(2, c result)
	)

	testAnExceptionCaughtInsideIsNotSent := method(
		seen := list()
		c := newCoro("try(Exception raise(\"inner\")); 7", seen)
		c run
		assertEquals(list(), seen)
		assertEquals(7, c result)
	)

	testTryReturnsTheExceptionAndSendsNothing := method(
		saved := Coroutine getSlot("handleException")
		Coroutine sentByTry := list()
		Coroutine handleException := method(e, Coroutine sentByTry append(e error); nil)
		e := try(Exception raise("for try"))
		inner := try(try(Exception raise("deeper")) pass)
		Coroutine handleException := getSlot("saved")
		sent := Coroutine sentByTry
		Coroutine removeSlot("sentByTry")
		assertEquals("for try", e error)
		assertEquals("deeper", inner error)
		assertEquals(list(), sent)
	)

	testASlotSetToNilKeepsItQuiet := method(
		seen := list()
		c := newCoro("Exception raise(\"quiet\")", seen)
		c handleException := nil
		c run
		assertEquals(list(), seen)
		assertEquals("quiet", c exception error)
	)

	testCoroDo := method(
		seen := list()
		Lobby coroutineExceptionTestSeen := seen
		saved := Coroutine getSlot("handleException")
		Coroutine handleException := method(e, Lobby coroutineExceptionTestSeen append(e error); nil)
		c := coroDo(Exception raise("from coroDo"))
		Coroutine handleException := getSlot("saved")
		Lobby removeSlot("coroutineExceptionTestSeen")
		assertEquals(list("from coroDo"), seen)
		assertEquals("from coroDo", c exception error)
	)

	testCoroDoLater := method(
		seen := list()
		c := coroDoLater(Exception raise("later"))
		c seen := seen
		c handleException := method(e, seen append(e error); nil)
		assertEquals(list(), seen)
		yieldUntil(seen, 1)
		assertEquals(list("later"), seen)
	)

	testAfterTheCoroutineHasYielded := method(
		seen := list()
		c := newCoro("yield; yield; Exception raise(\"after yields\")", seen)
		Coroutine yieldingCoros atInsert(0, c)
		yieldUntil(seen, 1)
		assertEquals(list("after yields"), seen)
	)

	testTheHandlerCanYield := method(
		seen := list()
		c := newCoro("Exception raise(\"boom\")", seen)
		c handleException := method(e, seen append("start"); yield; seen append("end"); nil)
		Coroutine yieldingCoros atInsert(0, c)
		yieldUntil(seen, 2)
		assertEquals(list("start", "end"), seen)
		assertTrue(c isFinished)
	)

	testACoroutineInsideACoroutine := method(
		seen := list()
		Lobby coroutineExceptionTestInner := newCoro("Exception raise(\"inner\")", seen)
		outer := newCoro("coroutineExceptionTestInner run; 5", seen)
		outer run
		Lobby removeSlot("coroutineExceptionTestInner")
		assertEquals(list("inner"), seen)
		assertEquals(5, outer result)
		assertNil(outer exception)
	)

	testAHandlerThatRaisesHasItsExceptionPrinted := method(
		seen := list()
		QuietError shown empty
		Lobby coroutineExceptionTestError := QuietError
		c := newCoro("Exception raise(\"first\")", seen)
		c handleException := method(e, seen append(e error); coroutineExceptionTestError raise("in handler"))
		c run
		Lobby removeSlot("coroutineExceptionTestError")
		assertEquals(list("first"), seen)
		assertEquals(list("in handler"), QuietError shown)
		assertEquals("in handler", c exception error)
	)

	testAHandlerAndAPrinterThatBothRaiseEndTheCoroutine := method(
		seen := list()
		Loud := Exception clone
		Loud showStack := method(Exception raise("printer raised"))
		Lobby coroutineExceptionTestError := Loud
		c := newCoro("Exception raise(\"first\")", seen)
		c handleException := method(e, seen append(e error); coroutineExceptionTestError raise("in handler"))
		c run
		Lobby removeSlot("coroutineExceptionTestError")
		assertEquals(list("first"), seen)
		assertTrue(c isFinished)
	)

	testACoroutineRunAgainReportsAgain := method(
		seen := list()
		c := newCoro("Exception raise(\"boom\")", seen)
		c run
		c run
		assertEquals(list("boom", "boom"), seen)
	)
)
