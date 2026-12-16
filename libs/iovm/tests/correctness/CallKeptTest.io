// A method's Call object (what `call` answers) and its locals are reused
// for a later activation once the method has returned, unless something
// kept a reference to one of them. The Call used to be reused whatever
// held it: a stored Call read nil for everything as soon as its method
// returned, and then showed whichever call was given the object next.
//
// A Call that is kept is there to be used later, usually to evaluate its
// arguments in the sender's locals. So the sender's locals must stay as
// they were as well, and the sender's own Call, and so on up.

CallKeptTest := UnitTest clone do(

	Subject := Object clone do(
		saved ::= nil

		keep := method(a, b, self saved := call; a)
		answerCall := method(a, call)
		answerLocals := method(q, thisLocalContext)
		take := method(c, self saved := c; nil)
		pass := method(v, take(call); v)

		// A thunk: the argument is evaluated when the block is called
		delay := method(c := call; block(c evalArgAt(0)))
		viaDelay := method(x, r := delay(x + 1); r)
		tailDelay := method(x, delay(x + 1))

		// The thunk's argument is its caller's own argument, not yet
		// evaluated: evaluating it needs the caller's Call and its sender
		mid := method(r := delay(call evalArgAt(0)); r)
		outer := method(q, r := mid(q + 1); r)
		tailMid := method(delay(call evalArgAt(0)))
		tailOuter := method(q, tailMid(q + 1))

		// Every pooled Call and locals object is handed out again
		down := method(n, a, b, if(n == 0, 0, down(n - 1, a + 1, b + 1) + 1))
		tail := method(n, a, if(n == 0, return a); tail(n - 1, a + 1))
		churn := method(
			3 repeat(down(300, 1, 2))
			tail(300, 0)
			nil
		)
	)

	testAStoredCallKeepsWhatItHeld := method(
		s := Subject clone
		s keep(1, 2)
		s churn
		assertEquals("keep", s saved message name)
		assertEquals(2, s saved message argCount)
		assertTrue(s saved target isIdenticalTo(s))
		assertTrue(s saved activated isIdenticalTo(Subject getSlot("keep")))
		assertEquals(2, s saved evalArgAt(1))
	)

	testAStoredCallIsNotGivenToAnotherMethod := method(
		s := Subject clone
		s keep(1, 2)
		first := s saved
		s keep(3, 4)
		assertFalse(first isIdenticalTo(s saved))
		assertEquals(2, first evalArgAt(1))
		assertEquals(4, s saved evalArgAt(1))
	)

	testACallThatIsTheResult := method(
		s := Subject clone
		c := s answerCall(7)
		s churn
		assertEquals("answerCall", c message name)
		assertEquals(7, c evalArgAt(0))
	)

	testACallPassedAsAnArgument := method(
		s := Subject clone
		assertEquals(5, s pass(5))
		s churn
		assertEquals("pass", s saved message name)
		assertEquals(5, s saved evalArgAt(0))
	)

	testTheCallOfLocalsThatWereKept := method(
		s := Subject clone
		l := s answerLocals(9)
		s churn
		assertEquals(9, l q)
		assertEquals("answerLocals", l call message name)
		assertEquals(9, l call evalArgAt(0))
	)

	testAKeptCallEvaluatesItsArgumentInTheSendersLocals := method(
		s := Subject clone
		t := s viaDelay(5)
		s churn
		assertEquals(6, t call)
		// and again: nothing was used up
		s churn
		assertEquals(6, t call)
	)

	testTheSameWhenTheSenderMadeATailCall := method(
		s := Subject clone
		t := s tailDelay(5)
		s churn
		assertEquals(6, t call)
	)

	testAKeptCallKeepsTheCallsBeforeIt := method(
		s := Subject clone
		t := s outer(4)
		s churn
		assertEquals(5, t call)
	)

	testTheSameThroughTailCalls := method(
		s := Subject clone
		t := s tailOuter(4)
		s churn
		assertEquals(5, t call)
	)

	testManyKeptCallsStayApart := method(
		s := Subject clone
		thunks := list()
		for(i, 1, 50, thunks append(s viaDelay(i)))
		s churn
		for(i, 1, 50, assertEquals(i + 1, thunks at(i - 1) call))
	)

	testACallThatIsNotKeptIsStillReused := method(
		// What the pools are for: the next call gets the same objects
		s := Subject clone
		s callId := method(call uniqueId)
		s localsId := method(thisLocalContext uniqueId)
		assertEquals(s callId, s callId)
		assertEquals(s localsId, s localsId)
		// and after a tail call, those of the method that made it as well
		s viaCallId := method(callId)
		s viaCallId
		first := s callId
		s viaCallId
		assertEquals(first, s callId)
	)
)
