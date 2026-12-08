LookupCacheTest := UnitTest clone do(
	// A message remembers where its last slot lookup ended, so that the
	// next send from the same place can skip the walk up the proto chain
	// (the lookup cache, LOOKUP_SLOT in IoState_iterative.c). Each test
	// here sends one message from one place in the code, to different
	// objects or before and after a change, and checks that every send
	// finds the right slot.
	//
	// The cache used to be keyed on the target's primitive type, which
	// every plain object shares, and it kept the slot's value. So the
	// second of two objects with different protos got the first one's
	// method, and several kinds of change went unnoticed.

	// --- different objects at one call site ---

	testTwoProtosAtOneCallSite := method(
		P1 := Object clone do(foo := method("P1"))
		P2 := Object clone do(foo := method("P2"))
		objects := list(P1 clone, P2 clone, P1 clone, P2 clone)
		assertEquals(list("P1", "P2", "P1", "P2"), objects map(o, o foo))
	)

	testTwoProtosThroughAMethod := method(
		P1 := Object clone do(foo := method("P1"))
		P2 := Object clone do(foo := method("P2"))
		send := method(o, o foo)
		assertEquals("P1", send(P1 clone))
		assertEquals("P2", send(P2 clone))
		assertEquals("P2", send(P2))
		assertEquals("P1", send(P1 clone))
	)

	testTwoProtosOfTheSamePrimitiveType := method(
		A := 1 clone do(kind := method("A"))
		B := 2 clone do(kind := method("B"))
		assertEquals(list("A", "B", "A"), list(A clone, B clone, A clone) map(o, o kind))
	)

	testAnObjectWithTwoProtosDoesNotAnswerForOneWithOne := method(
		P := Object clone
		Q := Object clone do(foo := "Q")
		two := P clone appendProto(Q)
		one := P clone
		// `two` finds foo in its second proto; `one` has no foo at all
		assertEquals(list(true, false, true), list(two, one, two) map(o, try(o foo) isNil))
	)

	testInheritedMethodCalledByBareNameKeepsSelf := method(
		A := Object clone do(me := method(self))
		B := A clone do(
			check := method(r := list; 3 repeat(r append(me isIdenticalTo(self))); r)
		)
		assertEquals(list(true, true, true), B check)
	)

	// --- the value of an inherited slot changes ---

	testInheritedValueIsReadEachTime := method(
		P := Object clone do(count := 0)
		c := P clone
		r := list
		3 repeat(r append(c count); P count = P count + 1)
		assertEquals(list(0, 1, 2), r)
	)

	testLoopCounterReadThroughAnotherObject := method(
		// The loop runs with P as its locals, and c inherits from P
		P := Object clone
		P r := list
		P do(c := clone; for(i, 1, 3, r append(c i)))
		assertEquals(list(1, 2, 3), P r)
	)

	testForeachVariableReadThroughAnotherObject := method(
		P := Object clone
		P r := list
		P do(c := clone; list(1, 2, 3) foreach(v, r append(c v)))
		assertEquals(list(1, 2, 3), P r)
	)

	testLocalsAsAProto := method(
		c := thisLocalContext clone
		x := 1
		r := list
		3 repeat(r append(c x); x = x + 1)
		for(i, 4, 6, r append(c i))
		assertEquals(list(1, 2, 3, 4, 5, 6), r)
	)

	// --- a slot is added or removed ---

	testSlotAddedToAProto := method(
		P := Object clone do(foo := "P")
		Q := P clone
		t := Q clone
		r := list
		2 repeat(r append(t foo); Q foo := "Q")
		assertEquals(list("P", "Q"), r)
	)

	testSlotAddedToAProtoByALoopVariable := method(
		P := Object clone do(foo := "P")
		Q := P clone
		t := Q clone
		r := list
		// foreach makes its variable a slot of Q, with no setSlot message
		2 repeat(r append(t foo); Q do(list("Q") foreach(foo, nil)))
		assertEquals(list("P", "Q"), r)
	)

	testSlotAddedToTheTarget := method(
		P := Object clone do(foo := "P")
		t := P clone
		r := list
		2 repeat(r append(t foo); t foo := "t")
		assertEquals(list("P", "t"), r)
	)

	testRemoveSlotFromAProto := method(
		P := Object clone do(foo := "P")
		Q := P clone do(foo := "Q")
		t := Q clone
		r := list
		2 repeat(r append(t foo); Q removeSlot("foo"))
		assertEquals(list("Q", "P"), r)
	)

	testRemoveAllSlotsFromAProto := method(
		P := Object clone do(foo := "P")
		Q := P clone do(foo := "Q")
		t := Q clone
		r := list
		2 repeat(r append(t foo); Q removeAllSlots)
		assertEquals(list("Q", "P"), r)
	)

	// --- a proto list changes ---

	testSetProto := method(
		P := Object clone do(foo := "P")
		R := Object clone do(foo := "R")
		m := P clone
		t := m clone
		r := list
		2 repeat(r append(t foo); m setProto(R))
		assertEquals(list("P", "R"), r)
	)

	testPrependProto := method(
		P := Object clone do(foo := "P")
		R := Object clone do(foo := "R")
		m := P clone
		t := m clone
		r := list
		2 repeat(r append(t foo); m prependProto(R))
		assertEquals(list("P", "R"), r)
	)

	testRemoveProto := method(
		P := Object clone do(foo := "P")
		R := Object clone do(foo := "R")
		m := P clone prependProto(R)
		t := m clone
		r := list
		2 repeat(r append(t foo); m removeProto(R))
		assertEquals(list("R", "P"), r)
	)

	testSetProtos := method(
		P := Object clone do(foo := "P")
		R := Object clone do(foo := "R")
		m := P clone
		t := m clone
		r := list
		2 repeat(r append(t foo); m setProtos(list(R)))
		assertEquals(list("P", "R"), r)
	)

	testAppendProto := method(
		P := Object clone
		R := Object clone do(foo := "R")
		m := P clone
		t := m clone
		r := list
		2 repeat(r append(try(t foo) isNil); m appendProto(R))
		assertEquals(list(false, true), r)
	)

	testLexicalDoTakesItsProtoBack := method(
		// Inside lexicalDo, o inherits from these locals, and so does t
		o := Object clone
		t := o clone
		secret := 42
		get := block(try(t secret))
		r := list
		o lexicalDo(r append(get call))
		r append(get call)
		assertEquals(list(true, false), r map(isNil))
	)

	testBecome := method(
		P1 := Object clone do(foo := "P1")
		P2 := Object clone do(foo := "P2")
		m := P1 clone
		t := m clone
		r := list
		2 repeat(r append(t foo); m become(P2 clone))
		assertEquals(list("P1", "P2"), r)
	)

	// --- a name sent with no target: the locals first, then self ---

	testBareNameThenALocalOfThatName := method(
		P := Object clone do(
			v := "self"
			run := method(r := list; 3 repeat(r append(v); v := "local"); r)
		)
		assertEquals(list("self", "local", "local"), P run)
		assertEquals("self", P v)
	)

	testBareNameAfterASlotIsAddedToTheLocalsProto := method(
		o := Object clone do(lookupCacheTestName := "self"; get := method(lookupCacheTestName))
		r := list(o get)
		Locals lookupCacheTestName := "locals"
		r append(o get)
		Locals removeSlot("lookupCacheTestName")
		r append(o get)
		assertEquals(list("self", "locals", "self"), r)
	)

	testBareNameWhenTheLocalsHaveAnotherProto := method(
		X := Object clone do(w := "X")
		o := Object clone do(
			w := "self"
			get := method(extra, if(extra, thisLocalContext prependProto(extra)); w)
			other := method(w)
		)
		// The locals of one call are reused for later calls, but not once
		// their proto list has been changed
		assertEquals(list("self", "X", "self", "self"),
			list(o get(nil), o get(X), o get(nil), o other))
	)

	// --- the message itself changes ---

	testRenamedMessageLooksUpItsNewName := method(
		P := Object clone do(a := "Pa"; b := "Pb")
		Q := P clone do(b := "Qb")
		t := Q clone
		m := message(a)
		r := list(t doMessage(m))
		m setName("b")
		r append(t doMessage(m))
		assertEquals(list("Pa", "Qb"), r)
	)

	// --- a clone that has no slot table of its own shares its proto's ---

	testRemoveAllSlotsOnAFreshCloneLeavesItsProto := method(
		P := Object clone do(a := 1; b := 2)
		c := P clone
		c removeAllSlots
		assertTrue(P hasLocalSlot("a"))
		assertTrue(P hasLocalSlot("b"))
		assertEquals(1, c a)
	)

	testRemoveSlotOnAFreshCloneLeavesItsProto := method(
		P := Object clone do(a := 1)
		c := P clone
		c removeSlot("a")
		assertTrue(P hasLocalSlot("a"))
		assertEquals(1, c a)
	)
)
