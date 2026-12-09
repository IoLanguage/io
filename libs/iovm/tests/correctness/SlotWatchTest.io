SlotWatchTest := UnitTest clone do(
	// Experimental: an object that watches its slots (setWatchesSlots) is
	// sent slotChanged(name, oldValue, newValue) after each write to one of
	// them. The test is in IoObject_inlineSetSlot_to_, which every slot
	// write by name goes through.

	// An object that records what it is told. The handler is in place
	// before watching starts, so the log holds only the writes of the test.
	watcher := method(
		w := Object clone
		w log := list
		w slotChanged := method(name, old, new,
			log append(list(name, getSlot("old"), getSlot("new")))
		)
		w setWatchesSlots(true)
		w
	)

	testOffByDefault := method(
		o := Object clone
		o n := 0
		o slotChanged := method(n = n + 1)
		o x := 1
		o x = 2
		assertFalse(o watchesSlots)
		assertEquals(0, o n)
	)

	testSetSlotAndUpdateSlot := method(
		w := watcher
		w x := 1
		w x = 2
		w setSlot("y", "a")
		w updateSlot("y", "b")
		assertEquals(list(list("x", nil, 1), list("x", 1, 2), list("y", nil, "a"), list("y", "a", "b")), w log)
		assertTrue(w watchesSlots)
	)

	testNewSlotAndItsSetter := method(
		w := watcher
		w newSlot("z", 1)
		w setZ(2)
		names := w log map(first)
		assertEquals(list("z", 1, 2), w log last)
		assertTrue(names contains("setZ"))
	)

	testAWriteOfTheSameValueIsStillAWrite := method(
		w := watcher
		w x := 1
		w x = 1
		assertEquals(list(list("x", nil, 1), list("x", 1, 1)), w log)
	)

	testOldValueIsTheInheritedOneOnTheFirstWrite := method(
		P := Object clone do(x := "inherited")
		w := P clone
		w log := list
		w slotChanged := method(name, old, new, log append(list(name, old, new)))
		w setWatchesSlots(true)
		w x = "own"
		assertEquals(list(list("x", "inherited", "own")), w log)
		assertEquals("inherited", P x)
	)

	testClonesWatchToo := method(
		w := watcher
		c := w clone
		c log = list
		c x := 1
		assertTrue(c watchesSlots)
		assertEquals(list("x", nil, 1), c log last)
	)

	testClonesOfAnUnwatchedObjectDoNot := method(
		w := watcher
		w setWatchesSlots(false)
		c := w clone
		c x := 1
		assertFalse(c watchesSlots)
		assertEquals(0, w log size)
	)

	testTurningItOff := method(
		w := watcher
		w x := 1
		w setWatchesSlots(false)
		w x = 2
		w setWatchesSlots(nil)
		w x = 3
		assertEquals(list(list("x", nil, 1)), w log)
		assertFalse(w watchesSlots)
	)

	testNoHandlerIsNotAnError := method(
		o := Object clone
		o setWatchesSlots(true)
		o x := 1
		o x = 2
		assertEquals(2, o x)
	)

	testWritesToOtherObjectsAndToLocalsSayNothing := method(
		w := watcher
		other := Object clone
		w poke := method(o, tmp := 1; tmp = 2; o x := tmp)
		before := w log size
		w poke(other)
		assertEquals(before, w log size)
		assertEquals(2, other x)
	)

	testAHandlerThatWritesAnotherSlotIsToldOfThatToo := method(
		w := Object clone
		w log := list
		w double := 0
		w slotChanged := method(name, old, new,
			log append(name)
			if(name == "x", double = new * 2)
		)
		w setWatchesSlots(true)
		w x := 21
		assertEquals(list("x", "double"), w log)
		assertEquals(42, w double)
	)

	testAnExceptionInTheHandlerReachesTheWriter := method(
		w := Object clone
		w slotChanged := method(name, old, new, if(name == "x", Exception raise("no " .. name)))
		w setWatchesSlots(true)
		e := try(w x := 1)
		assertEquals("no x", e error)
		// the write came first
		assertEquals(1, w x)
		w y := 2
		assertEquals(2, w y)
	)

	testAHandlerThatWritesWithoutEndIsStopped := method(
		w := Object clone
		w n := 0
		w slotChanged := method(name, old, new, n = n + 1)
		w setWatchesSlots(true)
		e := try(w n = 1)
		assertTrue(e error containsSeq("nested more than"))
		w setWatchesSlots(false)
		w n = 0
		assertEquals(0, w n)
	)

	testAMethodValueIsPassedNotCalled := method(
		w := Object clone
		w seen := nil
		w slotChanged := method(name, old, new, if(name == "m", seen = getSlot("new") type))
		w setWatchesSlots(true)
		w m := method(Exception raise("called"))
		assertEquals("Block", w seen)
	)

	testAPrimitiveCanWatch := method(
		l := list(1, 2)
		l log := List clone
		l slotChanged := method(name, old, new, log append(name))
		l setWatchesSlots(true)
		l tag := "x"
		c := l clone
		c tag = "y"
		// c inherits l's log, so both writes are in it
		assertEquals(list("tag", "tag"), l log)
		assertTrue(c watchesSlots)
	)

	testLocalsCannotWatch := method(
		e := try(thisLocalContext setWatchesSlots(true))
		assertTrue(e error containsSeq("can't watch"))
		e := try(Locals setWatchesSlots(true))
		assertTrue(e error containsSeq("can't watch"))
		assertFalse(thisLocalContext watchesSlots)
		// turning it off is always allowed
		thisLocalContext setWatchesSlots(false)
	)

	testAMethodOfAWatchedObjectDoesNotGetWatchedLocals := method(
		w := watcher
		w run := method(thisLocalContext watchesSlots)
		assertFalse(w run)
		assertFalse(w run)
	)
)
