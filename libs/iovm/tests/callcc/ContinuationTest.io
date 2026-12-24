// callcc and Continuation exist only in a VM built with -DIO_CALLCC (make
// check-callcc). Deployed builds leave them out: a continuation can rewind
// past code that expects to run once.

ContinuationTest := UnitTest clone do(

	testABlockThatReturnsGivesItsValue := method(
		assertEquals("normal", callcc(block(k, "normal")))
	)

	testInvokeGivesCallccItsValue := method(
		assertEquals(42, callcc(block(k, k invoke(42); 999)))
	)

	testAContinuationRunsOnce := method(
		k := nil
		count := 0
		callcc(block(c, k = c; 1))
		count = count + 1
		if(count == 1, k invoke(2))
		assertEquals(2, count)
		assertRaisesException(k invoke(3))
	)

	testEscapesFromDeepInLoopsWhileAllocating := method(
		Collector setChecking(true)
		missed := Collector missedCount
		total := 0
		200 repeat(
			l := callcc(block(escape,
				l := list
				for(i, 1, 2000,
					l append(Object clone setSlot("v", i))
					if(i == 1500, escape invoke(l)))
				nil))
			total = total + l size)
		Collector collect
		assertEquals(300000, total)
		assertEquals(missed, Collector missedCount)
		Collector setChecking(false)
	)

	testEscapingALexicalDoGivesItsProtoBack := method(
		o := Object clone
		before := o protos size
		assertEquals(1, callcc(block(k, o lexicalDo(k invoke(1)))))
		assertEquals(before, o protos size)
	)

	testACopyCanReenterAgainAndAgain := method(
		k := nil
		n := 0
		r := callcc(block(c, k = c copy; 0))
		n = n + 1
		junk := list; 3000 repeat(junk append(list(n, n asString)))
		if(n < 50, k copy invoke(n))
		assertEquals(50, n)
		assertEquals(49, r)
	)

	testKeptContinuationsSurviveCollections := method(
		m := Map clone
		100 repeat(j, m atPut(j asString, callcc(block(c, c copy))))
		200000 repeat(Object clone)
		Collector collect
		assertEquals(100, m values select(isKindOf(Continuation)) size)
	)
)
