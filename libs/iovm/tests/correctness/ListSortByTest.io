ListSortByTest := UnitTest clone do(
	// sortInPlaceBy and sortBy are a merge sort that the eval loop runs,
	// with each call of the comparison block a frame of its own. So the
	// block can wait, the sort is stable, and the list is written once,
	// at the end.

	numbers := method(n, seed,
		l := list()
		n repeat(
			seed = (seed * 1103515245 + 12345) % 2147483648
			l append(seed % 1000)
		)
		l
	)

	less := block(a, b, a < b)
	more := block(a, b, a > b)

	testEverySizeUpToSeventy := method(
		for(n, 0, 70,
			l := numbers(n, 7 + n)
			assertEquals(l clone sortInPlace, l clone sortInPlaceBy(less))
			assertEquals(l clone sortInPlace reverse, l clone sortInPlaceBy(more))
		)
	)

	testALongList := method(
		l := numbers(5000, 99)
		sorted := l clone sortInPlaceBy(less)
		assertEquals(l clone sortInPlace, sorted)
		assertEquals(5000, sorted size)
	)

	testListsAlreadyInOrderAndInReverse := method(
		up := list(1, 2, 3, 4, 5, 6, 7, 8, 9)
		assertEquals(up, up clone sortInPlaceBy(less))
		assertEquals(up, up clone reverse sortInPlaceBy(less))
		same := list(4, 4, 4, 4, 4)
		assertEquals(same, same clone sortInPlaceBy(less))
	)

	testItReturnsTheList := method(
		l := list(3, 1, 2)
		assertTrue(l sortInPlaceBy(less) isIdenticalTo(l))
		one := list(1)
		assertTrue(one sortInPlaceBy(less) isIdenticalTo(one))
		none := list()
		assertTrue(none sortInPlaceBy(less) isIdenticalTo(none))
	)

	testSortByLeavesTheReceiverAlone := method(
		l := list(3, 1, 2)
		assertEquals(list(1, 2, 3), l sortBy(less))
		assertEquals(list(3, 1, 2), l)
	)

	testItemsTheBlockDoesNotOrderKeepTheirOrder := method(
		// Sorted on the first of each pair only
		pairs := list()
		numbers(200, 5) foreach(i, v, pairs append(list(v % 10, i)))
		sorted := pairs sortBy(block(a, b, a at(0) < b at(0)))
		for(i, 1, sorted size - 1,
			p := sorted at(i - 1)
			q := sorted at(i)
			assertTrue(p at(0) <= q at(0))
			if(p at(0) == q at(0), assertTrue(p at(1) < q at(1)))
		)
	)

	testTheBlockIsCalledNoMoreThanAMergeSortNeeds := method(
		calls := 0
		l := numbers(1024, 3)
		l sortInPlaceBy(block(a, b, calls = calls + 1; a < b))
		// n log2 n is 10240 for 1024 items
		assertTrue(calls <= 10240)
		assertTrue(calls >= 1024 / 2 * 10)
	)

	testTheBlockCanWait := method(
		l := list(5, 3, 9, 1, 4, 8, 2)
		sorted := l sortBy(block(a, b, wait(0.0005); a < b))
		assertEquals(list(1, 2, 3, 4, 5, 8, 9), sorted)
		assertEquals(list(1, 2, 3, 4, 5, 8, 9), l sortBy(block(a, b, yield; a < b)))
	)

	testOtherCoroutinesRunWhileASortWaits := method(
		o := Object clone
		o ticks := 0
		o going := true
		o run := method(while(going, ticks = ticks + 1; yield))
		o coroDoLater(run)
		sorted := numbers(40, 11) sortBy(block(a, b, yield; a < b))
		o going = false
		assertEquals(numbers(40, 11) sortInPlace, sorted)
		assertTrue(o ticks > 40)
	)

	testTwoSortsAtOnce := method(
		o := Object clone
		o results := list()
		o input := numbers(30, 21)
		o run := method(results append(input sortBy(block(a, b, yield; a < b))))
		o coroDoLater(run)
		mine := numbers(30, 22) sortBy(block(a, b, yield; a > b))
		while(o results isEmpty, yield)
		assertEquals(numbers(30, 22) sortInPlace reverse, mine)
		assertEquals(numbers(30, 21) sortInPlace, o results first)
	)

	testTheBlockCanUseAnActorsResult := method(
		ranks := Object clone
		ranks of := method(v, wait(0.0005); 100 - v)
		l := list(5, 3, 9, 1)
		// (+ 0 waits for each result: a proxy handed to a primitive as an
		// argument is not waited for)
		sorted := l sortBy(block(a, b, (ranks futureSend(of(a)) + 0) < (ranks futureSend(of(b)) + 0)))
		assertEquals(list(9, 5, 3, 1), sorted)
	)

	testASortInsideASortsBlock := method(
		lists := list(list(3, 1), list(2, 9, 4), list(5))
		sorted := lists sortBy(block(a, b,
			a sortBy(less) first < b sortBy(less) first
		))
		assertEquals(list(list(3, 1), list(2, 9, 4), list(5)), sorted)
		assertEquals(list(list(3, 1), list(5), list(2, 9, 4)),
			lists sortBy(block(a, b, a sortBy(more) first < b sortBy(more) first)))
	)

	testABlockThatRaisesLeavesTheListAsItWas := method(
		l := numbers(50, 13)
		before := l clone
		calls := 0
		e := try(l sortInPlaceBy(block(a, b,
			calls = calls + 1
			if(calls == 30, Exception raise("no more"))
			a < b
		)))
		assertEquals("no more", e error)
		assertEquals(before, l)
		// and it sorts afterwards
		assertEquals(before clone sortInPlace, l sortInPlaceBy(less))
	)

	testAChangeToTheListDuringTheSortIsLost := method(
		l := list(3, 1, 2)
		l sortInPlaceBy(block(a, b, l append(99); a < b))
		assertEquals(list(1, 2, 3), l)
	)

	testReturnInTheBlockAnswersForTheBlock := method(
		assertEquals(list(1, 2, 3), list(3, 1, 2) sortBy(block(a, b, return a < b)))
	)

	testAnythingButFalseAndNilMeansBefore := method(
		// The block answers the item, or nil
		assertEquals(list(1, 2, 3), list(3, 1, 2) sortBy(block(a, b, if(a < b, a))))
	)

	testAMethodCanBeTheComparison := method(
		o := Object clone
		o before := method(a, b, a < b)
		assertEquals(list(1, 2, 3), list(3, 1, 2) sortBy(o getSlot("before")))
	)

	testItNeedsABlock := method(
		assertRaisesException(list(2, 1) sortInPlaceBy)
		assertRaisesException(list(2, 1) sortInPlaceBy(nil))
		assertRaisesException(list(2, 1) sortInPlaceBy(1))
	)

	testTheCollectorCanRunDuringASort := method(
		// The list the sort merges into started with empty entries, and
		// the collector took an empty entry for an object. Whether that
		// did harm turned on which of its two alternating passes it was
		// in, so collect several times.
		l := list()
		for(i, 1, 40, l append((i * 37) % 41))
		4 repeat(
			count := 0
			sorted := l sortBy(block(a, b,
				count = count + 1
				if(count % 7 == 0, Collector collect)
				a < b
			))
			assertEquals(l sort, sorted)
		)
		// and deep in a recursion through sorts
		o := Object clone
		o f := method(n, if(n > 0, list(2, 1) sortInPlaceBy(block(a, b, f(n - 1); true))); n)
		assertEquals(330, o f(330))
	)

	testSortByKeyStillWorks := method(
		// sortKey's sort is written with sortBy
		assertEquals(list(1, -2, 3, -4), list(3, -4, 1, -2) sortByKey(x, x abs))
	)
)
