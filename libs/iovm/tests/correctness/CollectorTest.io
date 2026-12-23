// The collector starts a collection by itself once more objects have been
// allocated since the last one than were alive after it (and at least
// Collector allocsPerSweep). So between collections the heap holds at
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

	testWhatIsKeptIsNotFreed := method(
		keep := list
		60000 repeat(i, o := Object clone; o v := i; keep append(o))
		churn(400000)
		total := 0
		keep foreach(o, total = total + o v)
		assertEquals(60000 * 59999 / 2, total)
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
