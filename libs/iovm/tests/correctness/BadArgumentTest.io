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
