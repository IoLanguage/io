// A wrongly typed or missing argument raises an exception. Each of these
// used to crash the VM: raising an error does not unwind the C stack, and
// the primitive went on to use the bad argument.

BadArgumentTest := UnitTest clone do(
	testSequence := method(
		assertRaisesException("12" toBase)
		assertRaisesException("12" toBase(nil))
		assertRaisesException("abc" pack(nil))
		assertRaisesException("abc" unpack(nil))
		assertRaisesException("abc" asMutable setItemType(nil))
		assertRaisesException("abc" asMutable setEncoding(nil))
		assertRaisesException("abc" asMutable convertToItemType(nil))
	)

	testSequenceArithmetic := method(
		assertRaisesException(Vector clone setSize(3) + nil)
		assertRaisesException(Vector clone setSize(3) -= nil)
		assertRaisesException(Vector clone setSize(3) *= nil)
		assertRaisesException("abc" asMutable negate)
		assertEquals(-1, Vector clone setSize(1) atPut(0, 1) negate at(0))
	)

	testDateAndDuration := method(
		assertRaisesException(Date clone + nil)
		assertRaisesException(Date clone -= nil)
		assertRaisesException(Date clone asString(nil))
		assertRaisesException(Date clone copy(nil))
		assertRaisesException(Date clone secondsSince(nil))
		assertRaisesException(Date clone fromString(nil, nil))
		assertRaisesException(Duration clone - nil)
		assertRaisesException(Duration clone += nil)
	)

	testFileAndDirectory := method(
		assertRaisesException(File with("noSuchFile") exists(nil))
		assertRaisesException(File with("noSuchFile") openForReading(nil))
		assertRaisesException(File with("noSuchFile") readToBufferLength("" asMutable, 10))
		assertRaisesException(Directory with(".") at(nil))
		assertRaisesException(Directory with(".") createSubdirectory(nil))
	)

	testObjectListAndMessage := method(
		assertRaisesException(Object clone updateSlot)
		assertRaisesException(Object clone updateSlot(nil, nil))
		assertRaisesException(5 updateSlot)
		assertRaisesException(list(1, 2) fromEncodedList(nil))
		assertRaisesException(message(a) fromString(nil))
	)

	// The receiver is still usable after the failed call
	testReceiverSurvives := method(
		d := Date clone fromNumber(0)
		try(d + nil)
		assertEquals(0, d asNumber)
		l := list(1, 2, 3)
		try(l fromEncodedList(nil))
		assertEquals(3, l size)
	)
)

// Arguments of the right type but a value the primitive cannot use. Each of
// these crashed, damaged memory or ended the process before.
BadValueTest := UnitTest clone do(
	testCompileErrorIsAnException := method(
		e := try(doString("(1 +"))
		assertTrue(e error containsSeq("unmatched"))
		assertRaisesException("(1 +" asMessage)
		assertRaisesException(Compiler messageForString2("(1 +"))
		assertRaisesException(doString("a := "))
	)

	// Errors found by the operator shuffle, after parsing
	testOperatorShuffleErrors := method(
		assertRaisesException(doString("b := 1; a :=; c := 2"))
		assertRaisesException(doString("a(1) :="))
		// `a(1) := b` has no slot name; this used to read through a null one
		assertRaisesException(doString("a(1) := 2"))

		// each `+` waits for its right side, so each takes a level; this
		// used to take exponential time once the error was raised
		src := "1"
		40 repeat(src = src .. " +")
		e := try(doString(src .. " 1"))
		assertTrue(e error containsSeq("Overflowed operator stack"))

		OperatorTable assignOperators atPut("<~", 5)
		e1 := try(doString("a <~ 2"))
		e2 := try(doString("a(1) <~ 2"))
		OperatorTable assignOperators removeAt("<~")
		assertTrue(e1 error containsSeq("is not a symbol"))
		assertTrue(e2 error containsSeq("is not a symbol"))
		assertEquals(7, doString("1 + 2 * 3"))
	)

	// A negative count made every allocation start a collection, without end
	testCollectorSettings := method(
		before := Collector allocsPerSweep
		assertRaisesException(Collector setAllocsPerSweep(-1))
		assertEquals(before, Collector allocsPerSweep)
	)

	// Closing or collecting a File for standard error used to close stderr
	testStandardErrorStaysOpen := method(
		File standardError close
		3000 repeat(File standardError)
		Collector collect
		assertEquals(nil, try(File standardError write("") flush))
		assertTrue(File standardError isOpen)
	)

	testOutOfRange := method(
		assertRaisesException("abc" asMutable atPut(-1, 1))
		assertRaisesException(list(1, 2) preallocateToSize(-1))
		assertRaisesException(5 asBuffer(100000))
		assertRaisesException(5 asBuffer(-1))
		assertRaisesException("abc" asBinaryNumber(100))
		assertEquals("abcdef", "abcdef" asMutable removeSlice(4, 1))
		assertRaisesException(list(1, 2, 3) slice(0, 2, 0))
	)

	testUnpack := method(
		assertRaisesException("abc def" unpack("abc"))
		assertEquals(list(100, 97, "hello"), Sequence pack("IC5s", 100, "a", "hello") unpack("IC5s"))
		assertEquals(list(), "ab" unpack("I"))
		assertEquals(list("bc"), "abc" unpack(1, "20s"))
	)

	testArrayOperations := method(
		s := "abc def" asMutable
		s logicalOr("abc")
		assertEquals(7, s size)
		assertEquals(1, s at(0))
		assertEquals(100, s at(4))
		assertRaisesException(Vector clone setSize(3) logicalOr(Vector clone setSize(3)))
		assertRaisesException("abc" asMutable negate)
	)

	testWrongKind := method(
		assertRaisesException(block(x, x) performOn(nil, nil, "notAMessage"))
		assertRaisesException(message(a) setArguments(list(1)))
		assertRaisesException("a b" asMutable replaceMap(Map clone atPut("a", 1)))
	)

	// A bad argument anywhere in the list changes nothing
	testNothingChanges := method(
		d := Date clone fromNumber(0)
		year := d year
		try(d setYear(nil))
		assertEquals(year, d year)

		s := "ab" asMutable
		try(s append(1, nil))
		assertEquals(2, s size)

		l := list(1, 2, 3)
		try(l appendSeq(list(4), nil))
		assertEquals(3, l size)

		f := File with("someName")
		try(f setPath(nil))
		assertEquals("someName", f path)
		try(f open(nil))
		assertEquals("someName", f path)

		m := message(a(b))
		try(m setArguments(list(message(c), 1)))
		assertEquals("a(b)", m code)

		dur := Duration clone fromNumber(100)
		try(dur setSeconds(nil))
		assertEquals(100, dur asNumber)
	)
)
