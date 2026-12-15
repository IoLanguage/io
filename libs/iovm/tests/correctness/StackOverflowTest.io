// Runaway recursion raises an exception that code can catch, and the VM
// carries on. Frames are on the heap, so plain recursion is stopped by a
// limit on frame depth. Io code that recurses through a C function is a
// different case: each round nests an eval loop on the C stack, which is
// small (64 KB in WASM), and running out of it is a trap that ends the
// VM. That has its own limit.

StackOverflowTest := UnitTest clone do(

	testPlainRecursion := method(
		o := Object clone
		o f := method(n, f(n + 1); 1)
		e := try(o f(0))
		assertTrue(e error beginsWithSeq("Stack overflow"))
	)

	// Date cpuSecondsToRun runs its argument from C. (The comparison block
	// of sortInPlaceBy was the example here until the sort became frames
	// of the eval loop.)
	testRecursionThroughACFunction := method(
		o := Object clone
		o f := method(Date cpuSecondsToRun(f); 1)
		e := try(o f)
		assertTrue(e error beginsWithSeq("Stack overflow"))
		assertEquals(list(1, 2, 3), list(3, 1, 2) sortBy(block(a, b, a < b)))
	)

	// A sort's block is an ordinary frame, so this is plain recursion.
	testRecursionThroughASortsBlock := method(
		o := Object clone
		o f := method(list(2, 1) sortInPlaceBy(block(a, b, f; true)); 1)
		e := try(o f)
		assertTrue(e error beginsWithSeq("Stack overflow"))
		assertEquals(list(1, 2, 3), list(3, 1, 2) sortBy(block(a, b, a < b)))
	)

	// Nesting short of the limit is unaffected.
	testModestNestingThroughACFunction := method(
		o := Object clone
		o depth := 0
		o f := method(n,
			depth = depth max(n)
			if(n < 40, Date cpuSecondsToRun(f(n + 1)))
			n
		)
		o f(1)
		assertEquals(40, o depth)
	)

	// An activatable object's `activate` method runs as an ordinary frame.
	testRecursionThroughAnActivatableObject := method(
		holder := Object clone
		o := Object clone
		o activate := method(self thing; 1)
		o setIsActivatable(true)
		holder setSlot("thing", getSlot("o"))
		e := try(holder thing)
		assertTrue(e error beginsWithSeq("Stack overflow"))
	)

	testActivatableObjectSeesTargetMessageAndContext := method(
		holder := Object clone
		holder name := "holder"
		o := Object clone
		o count := 0
		o activate := method(
			call slotContext count = call slotContext count + 1
			list(self name, call message name, call slotContext count, call argAt(0) code)
		)
		o setIsActivatable(true)
		holder setSlot("thing", getSlot("o"))
		assertEquals(list("holder", "thing", 1, "foo"), holder thing(foo))
		assertEquals(list("holder", "thing", 2, "bar"), holder thing(bar))
	)

	// It could not wait before: it ran in a nested C eval loop.
	testActivateMethodCanYield := method(
		holder := Object clone
		o := Object clone
		o activate := method(yield; "done")
		o setIsActivatable(true)
		holder setSlot("thing", getSlot("o"))
		assertEquals("done", holder thing)
	)
)
