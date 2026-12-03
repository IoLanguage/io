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
)
