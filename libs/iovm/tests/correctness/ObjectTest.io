
ObjectTest := UnitTest clone do(
	setUp := method(
		super(setUp)
	)

	tearDown := method(
		super(tearDown)
	)

	testProto := method(
		a := Object clone
		b := a clone
		assertSame(Object, a proto)
		assertSame(a, b proto)
	)

	testFor := method(
		assertEquals(5, for(i, 1, 10, if(i == 5, break(i))))
	)

	testHasLocalSlot := method(
		assertFalse(Object clone hasLocalSlot("clone"))
		assertTrue(Object hasLocalSlot("clone"))
	)

	testHasSlot := method(
		assertFalse(Object hasSlot("slotThatShouldNotExist"))
		assertTrue(Object clone hasSlot("clone"))
		assertTrue(Object hasSlot("clone"))
	)

	testActor := method(
		A := Object clone
		A s := Sequence clone
		A test := method(a, for(i, 1, 2, s appendSeq(a, i asString, "."); yield))
		A clone asyncSend(test("a"));
		yield
		A clone asyncSend(test("b"))
		yield; yield; yield; yield;
		assertEquals("a1.b1.a2.b2.", A s asString)
	)


	testFuture := method(
		obj := Object clone
		obj double := method(v, return v * 2)
		future := obj futureSend(double(2))
		assertEquals(future, 4)
		// known bug - assertEquals(4, future)
	)

	testQuestionMarkReturns := method(
		a := method(x, x return "first"; "second")
		b := method(x, x ?return "first"; "second")
		assertEquals(a, b)
	)

	testQuestionMarkContinues := method(
		a := method(
			r := list
			list(1,2,3,4,5) foreach(x,
				if(x > 3, continue)
				r append(x)
			)
			r
		)
		b := method(
			r := list
			list(1,2,3,4,5) foreach(x,
				if(x > 3, ?continue)
				r append(x)
			)
			r
		)
		assertEquals(a, b)
	)

	testForeachSlotStopStatus := method(
		f := method(
			r := list
			o := Object clone do(a := 1; b := 2; c := 3; d := 4; e := 5; f := 6)
			o foreachSlot(k, v,
				if(k == "a", continue)
				if(k == "e", break)
				r append(k)
			)
			o foreachSlot(k, v,
				if(k == "d", return r)
				r append(k)
			)
			r append("didn't return")
			r
		)

		assertEquals(f, list("b", "c", "d", "a", "b", "c"))
	)

	/*
	_willFree2 := method(
		Lobby willFreeWorked := false
		Object clone do(willFree := method(Lobby willFreeWorked := true))
		nil
	)

	testWillFree := method(
		_willFree2
		Collector collect
		assertEquals(Lobby willFreeWorked, true)
	)
	*/

	testLazySlot := method(
		o := Object clone
		o bobCalcCount := 0
		o lazySlot("bob", bobCalcCount = bobCalcCount + 1; 19)

		assertEquals(o bobCalcCount, 0)
		assertEquals(o bob, 19)
		assertEquals(o bobCalcCount, 1)
		assertEquals(o bob, 19)
		assertEquals(o bobCalcCount, 1)
		assertEquals(o bob, 19)
		assertEquals(o bobCalcCount, 1)
	)

	testRemoveAllProtosAsString := method(
		# shouldn't segfault
		assertRaisesException(Object clone removeAllProtos asString)
	)

	// lexicalDo lends the receiver the caller's scope as a proto while its
	// code runs, then takes it back. When the scope was already a proto of
	// the receiver it took the original back too: `Object lexicalDo(...)`
	// at the top level, where the scope is the Lobby and the Lobby is
	// Object's proto, left Object with no protos.
	testLexicalDoKeepsAProtoItDidNotAdd := method(
		scope := Object clone
		scope x := 5
		receiver := scope clone
		scope receiver := receiver
		assertEquals(1, receiver protos size)
		scope doMessage(message(receiver lexicalDo(y := x + 1)), scope)
		assertEquals(6, receiver y)
		assertEquals(1, receiver protos size)
		assertTrue(receiver protos first == scope)
	)

	testLexicalDoKeepsAProtoItDidNotAddAfterAnError := method(
		scope := Object clone
		receiver := scope clone
		scope receiver := receiver
		e := try(scope doMessage(message(receiver lexicalDo(noSuchSlot)), scope))
		assertTrue(e != nil)
		assertEquals(1, receiver protos size)
	)

	testLexicalDoOnObjectAtTheTopLevel := method(
		before := Object protos size
		Lobby doString("Object lexicalDo(1)")
		assertEquals(before, Object protos size)
		try(Lobby doString("Object lexicalDo(noSuchSlot)"))
		assertEquals(before, Object protos size)
	)

	testLexicalDoLendsAndTakesBackTheScope := method(
		receiver := Object clone
		local := 7
		receiver lexicalDo(z := local)
		assertEquals(7, receiver z)
		assertEquals(1, receiver protos size)
		e := try(receiver lexicalDo(noSuchSlot))
		assertEquals(1, receiver protos size)
	)

	// list(...) is a primitive so that the eval loop evaluates its arguments
	// as frames; as an Io method it evaluated them in a nested eval, where
	// an argument could not wait or switch coroutines.

	testListEvaluatesArgumentsInOrderInTheSendersScope := method(
		order := list()
		a := 2
		l := list(order append(1); a, order append(2); a + 1, order append(3); "x")
		assertEquals(list(2, 3, "x"), l)
		assertEquals(list(1, 2, 3), order)
		assertEquals(0, list() size)
		assertEquals(list(list(1), list()), list(list(1), list()))
	)

	testListStopsAtAnArgumentThatRaises := method(
		order := list()
		e := try(list(order append(1), Exception raise("boom"), order append(3)))
		assertEquals("boom", e error)
		assertEquals(list(1), order)
	)

	testListArgumentCanReturnFromTheMethod := method(
		f := method(list(1, return 7, 3))
		assertEquals(7, f)
	)

	testListArgumentCanYield := method(
		order := list()
		o := Object clone
		o order := order
		o work := method(order append("a1"); self result := list(yield; 1, yield; 2); order append("a2"))
		o coroDoLater(work)
		order append("m1")
		n := 0
		while(order contains("a2") not and(n < 20), yield; n = n + 1)
		assertEquals(list("m1", "a1", "a2"), order)
		assertEquals(list(1, 2), o result)
	)

	// With no such slot, performWithArgList forwards the message it was
	// asked to send, as perform does. It used to forward itself, so the
	// error named performWithArgList and a forward method saw that name.
	testPerformWithArgListForwardsTheMessage := method(
		o := Object clone
		o forward := method(list(call message name, call evalArgs))
		assertEquals(list("missing", list(1, 2)), o performWithArgList("missing", list(1, 2)))
		e := try(Object clone performWithArgList("missing", list(1)))
		assertTrue(e error containsSeq("does not respond to 'missing'"))
		o add := method(a, b, a + b)
		assertEquals(5, o performWithArgList("add", list(2, 3)))
	)

	testListIsNotAffectedByALocalNamedCall := method(
		call := 5
		sender := 6
		assertEquals(list(5, 6), list(call, sender))
	)

	testSuperAndResendToAValue := method(
		a := Object clone do(x := 5; n := nil)
		b := a clone do(
			x := method(resend + 1)
			y := method(super(x) + 1)
			n := method(resend)
		)
		assertEquals(b x, 6)
		assertEquals(b y, 6)
		assertNil(b n)
	)

	testSuperAndResendToAnActivatableObject := method(
		a := Object clone
		a setSlot("k", Object clone do(activate := method(7)) setIsActivatable(true))
		b := a clone do(k := method(super(k)))
		c := a clone do(k := method(resend))
		assertEquals(a k, 7)
		assertEquals(b k, 7)
		assertEquals(c k, 7)
	)
)
