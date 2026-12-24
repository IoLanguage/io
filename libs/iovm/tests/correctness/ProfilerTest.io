ProfilerTest := UnitTest clone do(
	// The profiler charges time and evaluator steps to the method that is
	// running, at each call, return and coroutine switch. The tests check
	// counts and steps, which are exact, and only the order of times.

	work := method(n, x := 0; n repeat(x = x + 1); x)
	leaf := method(work(200))
	twice := method(leaf; leaf; nil)
	outer := method(twice; leaf; nil)

	entry := method(name,
		Profiler entries detect(e, e kind == "method" and(e name == name))
	)

	tearDown := method(Profiler stop)

	testItIsOffUntilStarted := method(
		assertFalse(Profiler isOn)
		assertTrue(Profiler start isIdenticalTo(Profiler))
		assertTrue(Profiler isOn)
		assertTrue(Profiler stop isIdenticalTo(Profiler))
		assertFalse(Profiler isOn)
		// stop when it is off does nothing
		Profiler stop
		assertFalse(Profiler isOn)
	)

	testCallsAreCounted := method(
		Profiler start
		outer
		Profiler stop
		assertEquals(1, entry("outer") calls)
		assertEquals(1, entry("twice") calls)
		assertEquals(3, entry("leaf") calls)
		assertEquals(3, entry("work") calls)
	)

	testStepsAndTimeGoToTheMethodThatRan := method(
		Profiler start
		outer
		Profiler stop
		w := entry("work")
		l := entry("leaf")
		// The loop is in work, and leaf only calls it
		assertTrue(w steps > 600)
		assertTrue(w steps > l steps * 10)
		assertTrue(w selfTime > 0)
		assertTrue(w selfTime > l selfTime)
	)

	testTotalTimeTakesInTheMethodsCalled := method(
		Profiler start
		outer
		Profiler stop
		o := entry("outer")
		t := entry("twice")
		l := entry("leaf")
		w := entry("work")
		assertTrue(o totalTime >= o selfTime)
		// outer called twice and leaf: all the work was under it
		assertTrue(o totalTime >= t totalTime)
		assertTrue(o totalTime >= w selfTime)
		// twice made two of the three calls that reached work. (leaf's
		// own total ends where it hands its frame to work: see the tail
		// call test.)
		assertTrue(t totalTime < w totalTime)
		assertTrue(t totalTime > w totalTime / 3)
		assertTrue(l totalTime < w totalTime)
	)

	testWhereIsTheMethodsFileAndLine := method(
		Profiler start
		outer
		Profiler stop
		assertTrue(entry("work") where beginsWithSeq("ProfilerTest.io:"))
	)

	testStartForgetsWhatWasGatheredBefore := method(
		Profiler start
		outer
		Profiler stop
		Profiler start
		leaf
		Profiler stop
		assertNil(entry("outer"))
		assertEquals(1, entry("leaf") calls)
	)

	testNothingIsGatheredWhileItIsOff := method(
		Profiler start
		leaf
		Profiler stop
		outer
		assertEquals(1, entry("leaf") calls)
		assertNil(entry("outer"))
	)

	testPrimitivesAreCountedByTypeAndName := method(
		l := list()
		Profiler start
		7 repeat(l append(1))
		Profiler stop
		e := Profiler entries detect(e, e kind == "primitive" and(e name == "List append"))
		assertEquals(7, e calls)
		assertNil(e selfTime)
	)

	testBlocksMadeFromTheSameCodeShareAnEntry := method(
		make := method(block(n, n + 1))
		a := make
		b := make
		Profiler start
		a call(1); a call(2); b call(3)
		Profiler stop
		where := a message label lastPathComponent .. ":" .. a message lineNumber
		found := Profiler entries select(e, e kind == "method" and(e where == where) and(e calls > 0))
		assertEquals(1, found size)
		assertEquals(3, found first calls)
		assertEquals("call", found first name)
	)

	testAMethodsTimeDoesNotCountItsWaiting := method(
		o := Object clone
		o slow := method(wait(0.05); 1)
		Profiler start
		o slow
		Profiler stop
		e := entry("slow")
		assertEquals(1, e calls)
		assertTrue(e totalTime < 0.03)
		// The time asleep is reported apart
		assertTrue(Profiler idleTime > 0.03)
		assertTrue(Profiler entries select(kind == "method") map(selfTime) sum < 0.03)
	)

	testTimeFollowsTheCoroutineThatIsRunning := method(
		o := Object clone
		o done := false
		o spin := method(x := 0; 3000 repeat(x = x + 1); self done = true)
		o idle := method(while(done not, yield))
		Profiler start
		o coroDoLater(spin)
		o idle
		Profiler stop
		// spin ran while idle was waiting its turn, and its steps are its own
		assertTrue(entry("spin") steps > 9000)
		assertTrue(entry("idle") steps < 1000)
	)

	testATailCallClosesTheCallersTotal := method(
		o := Object clone
		o work := method(x := 0; 500 repeat(x = x + 1); x)
		// A method's last message, sent to a method, takes its frame over
		o hands := method(work)
		Profiler start
		o hands
		Profiler stop
		h := Profiler entries detect(e, e name == "hands")
		w := Profiler entries detect(e, e kind == "method" and(e name == "work") and(e calls == 1))
		assertEquals(1, h calls)
		assertTrue(h totalTime < w totalTime)
	)

	testBlockSetProfilerOnTurnsItOnWithoutForgetting := method(
		Profiler start
		leaf
		Profiler stop
		Block setProfilerOn(true)
		assertTrue(Profiler isOn)
		leaf
		Block setProfilerOn(false)
		assertFalse(Profiler isOn)
		assertEquals(2, entry("leaf") calls)
	)

	testTheBlocksOwnNumbers := method(
		Profiler start
		outer
		Profiler stop
		b := self getSlot("leaf")
		assertEquals(3, getSlot("b") profilerCalls)
		assertEquals("leaf", getSlot("b") profilerName)
		assertTrue(getSlot("b") profilerSteps > 0)
		assertTrue(getSlot("b") profilerTotalTime >= getSlot("b") profilerTime)
		Profiler reset
		assertEquals(0, getSlot("b") profilerCalls)
		assertNil(getSlot("b") profilerName)
	)

	testTheTimesOutsideMethods := method(
		Profiler start
		outer
		Profiler stop
		assertTrue(Profiler topLevelTime >= 0)
		assertTrue(Profiler topLevelSteps >= 0)
		assertTrue(Profiler collectingTime >= 0)
		assertTrue(Profiler collectedTime >= 0)
		assertTrue(Profiler measuringTime >= 0)
	)

	testShowPrintsTheMethodsByTheirOwnTime := method(
		Profiler start
		outer
		Profiler stop
		p := Profiler clone
		p lines := list()
		p writeln := method(lines append(call evalArgs join))
		assertTrue(p show(3) isIdenticalTo(p))
		text := p lines join("\n")
		assertTrue(text containsSeq("Profile: "))
		assertTrue(text containsSeq("self ms  total ms     calls     steps  method"))
		assertTrue(text containsSeq("Collecting garbage took"))
		// work did nearly everything, so it is the first method listed
		headerAt := p lines indexOf(p lines detect(l, l containsSeq("self ms")))
		assertTrue(p lines at(headerAt + 1) containsSeq(" work "))
		assertTrue(text containsSeq("primitive"))
		assertTrue(text containsSeq("more"))
	)

	testProfileReturnsWhatTheCodeReturned := method(
		p := Profiler clone
		p writeln := method(nil)
		assertEquals(200, p profile(leaf))
		assertFalse(Profiler isOn)
		assertEquals(1, entry("leaf") calls)
	)
)
