LoopBreakingTest := UnitTest clone do(
	setUp := method(
		List foreach2 := method(
			slotName := call argAt(0) name
			body := call argAt(1)

			self foreach(v,
				call sender setSlot(slotName, v)
				ss := stopStatus(result := call sender doMessage(body, call sender))
				if(ss stopLooping, break)
			)

			if(ss isReturn,
				call setStopStatus(ss)
			)
			result
		)
	)

	tearDown := method(
		List removeSlot("foreach2")
	)


	testBreak := method(
		a := list; list(1,2,3,4,5) foreach(v, a append(v); if(v >= 3, break))
		b := list; list(1,2,3,4,5) foreach2(v, b append(v); if(v >= 3, break))
		assertEquals(a, b)
	)

	testContinue := method(
		a := list; list(1,2,3,4,5) foreach(v, a append(v); if(v >= 3, continue); a append(v))
		b := list; list(1,2,3,4,5) foreach2(v, b append(v); if(v >= 3, continue); b append(v))
		assertEquals(a, b)
	)

	testReturn := method(
		fa := method(r := list; list(1,2,3,4,5) foreach(v, r append(v); if(v >= 3, return r); r append(v)); r append("bad"); r)
		fb := method(r := list; list(1,2,3,4,5) foreach2(v, r append(v); if(v >= 3, return r); r append(v)); r append("bad"); r)
		a := fa
		b := fb
		assertEquals(a, b)
	)

	// A return, break or continue in an argument acts on the code the
	// argument is written in. The method being called used to take it for
	// its own, and the code went on after the call.

	testReturnInArgument := method(
		id := method(x, x)
		f := method(id(return 5); 6)
		assertEquals(f, 5)
		g := method(id(id(1) + id(return 7)); 6)
		assertEquals(g, 7)
	)

	testMethodIsNotCalledAfterAStopInAnArgument := method(
		log := list()
		called := method(a, b, log append("called"))
		f := method(called(return 5, log append("second")); 6)
		assertEquals(f, 5)
		assertEquals(log, list())
	)

	testBreakAndContinueInArgument := method(
		id := method(x, x)
		r := list()
		for(i, 1, 4, id(if(i == 3, break)); r append(i))
		assertEquals(r, list(1, 2))
		r = list()
		for(i, 1, 3, id(if(i == 2, continue)); r append(i))
		assertEquals(r, list(1, 3))
	)

	testPrimitiveIsNotCalledAfterAStopInAnArgument := method(
		log := list()
		f := method(log append(return 5); 6)
		assertEquals(f, 5)
		assertEquals(log, list())
		// + was given "a", and raised an exception
		g := method(1 + (return "a"); 6)
		assertEquals(g, "a")
		// the arguments after the stop used to be evaluated, and one that
		// called a method lost the stop
		h := method(list(1, return 5, method(log append("evaluated")) call); 6)
		assertEquals(h, 5)
		assertEquals(log, list())
	)

	testStopStatusSeesAStopInItsArgument := method(
		ss := stopStatus(r := message(return 5) doInContext(Object clone))
		assertTrue(ss isReturn)
		assertEquals(r, 5)
	)
)
