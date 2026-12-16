// A method call in tail position reuses its caller's frame. The body of
// the method called that way must run exactly as it would otherwise. In
// #568 the first primitive of that body ran twice, which only shows when
// the primitive changes something: the existing tail-call tests used
// arithmetic, where running twice gives the same answer.

TailCallTest := UnitTest clone do(

	Recorder := Object clone do(
		events ::= nil
		count ::= 0
		init := method(events = list())

		touch := method(events append("A"); events append("B"); nil)
		touchOnce := method(events append("A"))
		touchArg := method(v, events append(v); nil)
		bump := method(count = count + 1)
		put := method(m, m atPut("k", m at("k") + 1); nil)

		tailTouch := method(touch)
		tailTouchOnce := method(touchOnce)
		tailTouchArg := method(touchArg("A"))
		tailBump := method(bump)
		tailPut := method(m, put(m))
		tailTwice := method(tailTouch)
		returnTouch := method(return touch)
		notTailTouch := method(touch; nil)
		ifTail := method(c, if(c, touch, nil))

		countDown := method(n, if(n == 0, return nil); events append(n); countDown(n - 1))
	)

	testFirstPrimitiveRunsOnce := method(
		r := Recorder clone
		r tailTouch
		assertEquals("AB", r events join)
	)

	testOnlyPrimitiveRunsOnce := method(
		r := Recorder clone
		r tailTouchOnce
		assertEquals("A", r events join)
	)

	testWithArgument := method(
		r := Recorder clone
		r tailTouchArg
		assertEquals("A", r events join)
	)

	testSlotUpdate := method(
		r := Recorder clone
		r tailBump
		assertEquals(1, r count)
	)

	testMapUpdate := method(
		r := Recorder clone
		m := Map clone atPut("k", 0)
		r tailPut(m)
		assertEquals(1, m at("k"))
	)

	testTailCallOfATailCall := method(
		r := Recorder clone
		r tailTwice
		assertEquals("AB", r events join)
	)

	testSameAsReturnAndNonTail := method(
		a := Recorder clone
		a tailTouch
		b := Recorder clone
		b returnTouch
		c := Recorder clone
		c notTailTouch
		assertEquals(b events, a events)
		assertEquals(c events, a events)
	)

	testTailCallInIfBranch := method(
		r := Recorder clone
		r ifTail(true)
		assertEquals("AB", r events join)
	)

	testTailRecursion := method(
		r := Recorder clone
		r countDown(5)
		assertEquals(list(5, 4, 3, 2, 1), r events)
	)

	testReturnValue := method(
		r := Recorder clone
		assertEquals(nil, r tailTouch)
		assertEquals(1, r tailBump)
	)

	// ---- What a tail call leaves behind ---------------------------------
	//
	// A method that makes a tail call is finished, but its locals are the
	// `call sender` of the method it called, and they hold its own Call,
	// whose sender is the method before. A tail-recursive method used to
	// keep every one of its activations that way, and every value it had
	// computed stayed on the retain stack: a million iterations took 600 MB
	// and, with the collector marking all of it over and over, 41 seconds.
	// Now a tail call releases the callers before the one making it, when
	// the method called has no means to look at them.

	Deep := Object clone do(
		// Each answers the number of objects alive at the bottom
		live := method(Collector collect; Collector allObjects size)
		byReturn := method(n, acc, if(n == 0, return live); byReturn(n - 1, acc + 1))
		byIf := method(n, acc, if(n == 0, live, byIf(n - 1, acc + 1)))
		even := method(n, if(n == 0, return live); odd(n - 1))
		odd := method(n, even(n - 1))
		withList := method(n, l, if(n == 0, return live); withList(n - 1, list(n, n)))
	)

	testTailRecursionStaysTheSameSize := method(
		d := Deep clone
		d byReturn(50, 0)
		assertTrue(d byReturn(20000, 0) - d byReturn(50, 0) < 100)
	)

	testTheSameWithIfInTailPosition := method(
		d := Deep clone
		d byIf(50, 0)
		assertTrue(d byIf(20000, 0) - d byIf(50, 0) < 100)
	)

	testTwoMethodsCallingEachOther := method(
		d := Deep clone
		d even(50)
		assertTrue(d even(20000) - d even(50) < 100)
	)

	testValuesMadeOnTheWayAreNotKept := method(
		d := Deep clone
		d withList(50, nil)
		assertTrue(d withList(20000, nil) - d withList(50, nil) < 100)
	)

	testALongTailRecursionGivesTheRightAnswer := method(
		o := Object clone
		o sum := method(n, acc, if(n == 0, return acc); sum(n - 1, acc + n))
		assertEquals(200010000, o sum(20000, 0))
	)

	// ---- What the method called can still see ---------------------------

	Chain := Object clone do(
		// Three tail calls, then a method that looks at its sender
		a := method(x, mark := "a"; b(x + 1))
		b := method(x, mark := "b"; c(x + 1))
		c := method(x, mark := "c"; d(x + 1))
		d := method(x, call sender)

		// The argument is evaluated by the method called, in the sender
		lazy := method(call evalArgAt(0))
		l1 := method(x, l2(x + 1))
		l2 := method(x, l3(x + 1))
		l3 := method(x, lazy(x * 10))

		// A method passing its own unevaluated argument on, by tail calls
		forward := method(lazy(call evalArgAt(0)))
		f1 := method(v, f2(v))
		f2 := method(v, forward(v + 100))

		// The sender's sender, which resend and super read
		two := method(call sender call sender)
		t1 := method(mark := "t1"; t2)
		t2 := method(mark := "t2"; t3)
		t3 := method(mark := "t3"; two)
	)

	testCallSenderIsTheMethodThatMadeTheTailCall := method(
		s := Chain clone a(1)
		assertEquals("c", s mark)
		assertEquals(4, s x + 1)
		assertEquals("c", s call message name)
	)

	testArgumentsEvaluatedByTheMethodCalled := method(
		assertEquals(30, Chain clone l1(1))
	)

	testAnArgumentPassedOnUnevaluated := method(
		assertEquals(105, Chain clone f1(5))
	)

	testTheSendersSender := method(
		// t3 called two, and t2 called t3
		assertEquals("t2", Chain clone t1 mark)
	)

	testResendThroughTailCalls := method(
		A := Object clone
		A foo := method(x, x * 2)
		B := A clone
		B foo := method(x, resend)
		B viaFoo := method(y, foo(y + 1))
		B outer := method(z, viaFoo(z + 1))
		B outermost := method(w, outer(w + 1))
		// resend sends foo(y + 1) again, and y is in viaFoo's locals
		assertEquals(8, B outermost(1))
	)

	testResendWhenTheMessageSentAgainUsesCall := method(
		// b's message to foo has an argument that uses b's own call, and
		// resend evaluates that argument a second time, in b's locals
		A := Object clone
		A foo := method(x, x * 2)
		B := A clone
		B foo := method(x, resend)
		B b := method(foo(call evalArgAt(0)))
		B a := method(v, b(v + 1))
		B top := method(w, a(w + 1))
		assertEquals(8, B top(2))
	)

	testSuperThroughTailCalls := method(
		A := Object clone
		A foo := method(x, x * 2)
		B := A clone
		B foo := method(x, super(foo(x + 1)))
		B viaFoo := method(y, foo(y + 1))
		B outer := method(z, viaFoo(z + 1))
		assertEquals(10, B outer(2))
	)

	testDelegatingThroughTailCalls := method(
		o := Object clone
		o hits := 0
		o hit := method(hits = hits + 1; hits)
		o viaMap := method(l, l map(v, hit + v))
		o outer := method(l, viaMap(l))
		o outermost := method(l, outer(l))
		assertEquals(list(11, 22, 33), o outermost(list(10, 20, 30)))
	)

	testAStopStatusPassesThroughTailCalls := method(
		o := Object clone
		o inner := method(x, if(x > 0, return "early"); "late")
		o mid := method(x, inner(x))
		o outer := method(x, mid(x))
		assertEquals("early", o outer(1))
		assertEquals("late", o outer(0))
		// ? relays the stop status of what it runs to its sender's call
		o q := method(x, self ?inner(x))
		o q2 := method(x, q(x))
		assertEquals("early", o q2(1))
	)
)
