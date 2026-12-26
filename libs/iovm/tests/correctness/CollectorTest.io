// The collector starts a collection by itself once more objects have been
// allocated since the last one than half as many as were alive after it
// (and at least Collector allocsPerSweep), and marks a little at a time
// as the program allocates. So between collections the heap holds at
// most about twice what is alive, plus what is made since.

CollectorTest := UnitTest clone do(

	// Every object there is, garbage not yet collected included
	allNow := method(Collector allObjects size)
	liveNow := method(Collector collect; Collector allObjects size)

	// Each turn leaves an object that only a collection can free: one
	// that was never stored anywhere is freed as soon as the expression
	// that made it is done, but this one was put in a list first
	churn := method(n, n repeat(list(Object clone)); nil)

	testTheHeapStaysWithinTwiceWhatIsAlive := method(
		keep := list
		60000 repeat(keep append(Object clone))
		live := liveNow
		churn(400000)
		assertTrue(allNow < live * 2 + Collector allocsPerSweep * 2)
		assertEquals(60000, keep size)
	)

	testTheSameWithLittleAlive := method(
		live := liveNow
		churn(400000)
		assertTrue(allNow < live * 2 + Collector allocsPerSweep * 2)
	)

	// Looks at many moments of a collection: one look can miss that it
	// fell behind. Each starts afresh, as the list allNow makes refers to
	// every object and would keep the garbage alive.
	testTheSameAtAnyMoment := method(
		20 repeat(i,
			live := liveNow
			churn(30000 + i * 1777)
			assertTrue(allNow < live * 2 + Collector allocsPerSweep * 2)
		)
	)

	// Marking an object of a chain finds only the next one. A marking
	// step has to go on along it until it has made all its marks.
	testTheSameWithALongChainAlive := method(
		first := Object clone
		last := first
		60000 repeat(o := Object clone; last next := o; last = o)
		live := liveNow
		churn(150000)
		assertTrue(allNow < live * 2 + Collector allocsPerSweep * 2)
	)

	testWhatIsKeptIsNotFreed := method(
		keep := list
		60000 repeat(i, o := Object clone; o v := i; keep append(o))
		churn(400000)
		total := 0
		keep foreach(o, total = total + o v)
		assertEquals(60000 * 59999 / 2, total)
	)

	// Marking is incremental: objects are traversed a few at a time
	// while the program goes on changing them. Each turn here stores a
	// new object into one made long before, which the collector may
	// already have traversed.
	testWhatIsStoredIntoOldObjectsWhileMarkingSurvives := method(
		first := Object clone
		last := first
		100000 repeat(i,
			o := Object clone
			o v := i
			last next := o
			last = o
			list(Object clone)
		)
		n := 0
		total := 0
		o := first next
		while(o, n = n + 1; total = total + o v; o = o getSlot("next"))
		assertEquals(100000, n)
		assertEquals(100000 * 99999 / 2, total)
	)

	testTheSameForListsMapsAndCoroutines := method(
		l := list
		m := Map clone
		results := list
		50000 repeat(i,
			l append(list(i))
			m atPut(i asString, list(i))
			if(i % 1000 == 0,
				w := Object clone
				w v := i
				w twice := method(v * 2)
				results append(w futureSend(twice))
			)
			list(Object clone)
		)
		yield
		assertEquals(50000 * 49999 / 2, l map(at(0)) sum)
		assertEquals(50000 * 49999 / 2, m values map(at(0)) sum)
		assertEquals(50 * 49 * 1000, results map(r, r + 0) sum)
	)

	// Check mode traverses everything marked again before freeing, and
	// keeps and counts anything still referred to that marking missed
	testCheckModeFindsNothingMissed := method(
		before := Collector missedCount
		wasChecking := Collector isChecking
		Collector setChecking(true)
		e := try(
			testWhatIsStoredIntoOldObjectsWhileMarkingSurvives
			testTheSameForListsMapsAndCoroutines
		)
		Collector setChecking(wasChecking)
		e pass
		assertEquals(before, Collector missedCount)
	)

	testPausesCanBeTimed := method(
		Collector setTimesPauses(true)
		Collector resetLongestPause
		churn(200000)
		longest := Collector longestPause
		Collector setTimesPauses(false)
		assertTrue(longest > 0)
		assertTrue(longest < 1)
	)

	testAllocsPerSweepIsTheLeastInterval := method(
		before := Collector allocsPerSweep
		Collector setAllocsPerSweep(200000)
		live := liveNow
		// a turn of churn makes about three objects: under 200,000 in all
		churn(40000)
		grew := allNow - live
		Collector setAllocsPerSweep(before)
		// nothing collected yet
		assertTrue(grew >= 40000)
	)
)
