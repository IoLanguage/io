SlotTableTest := UnitTest clone do(
	// A slot table keeps each name at one of two positions. A name could be
	// stored at both once another name that shared its first position had
	// been removed: a later removal then brought the old value back. Which
	// names share a position varies, so these try many pairs.

	testSetAfterRemovingAnother := method(
		200 repeat(i,
			x := "x" .. i; y := "y" .. i
			o := Object clone
			o setSlot(x, 0); o setSlot(y, 1)
			o removeSlot(x)
			o setSlot(y, 2)
			assertEquals(o slotNames, list(y))
			o removeSlot(y)
			assertFalse(o hasLocalSlot(y))
		)
	)

	testMapAtPutAfterRemovingAnother := method(
		200 repeat(i,
			x := "x" .. i; y := "y" .. i
			m := Map clone
			m atPut(x, 0); m atPut(y, 1)
			m removeAt(x)
			m atPut(y, 2)
			assertEquals(m size, 1)
			m removeAt(y)
			assertEquals(m size, 0)
			assertNil(m at(y))
		)
	)

	testNewValueSurvivesGrowth := method(
		200 repeat(i,
			x := "x" .. i; y := "y" .. i
			m := Map clone
			m atPut(x, 0); m atPut(y, 1)
			m removeAt(x)
			m atPut(y, 2)
			20 repeat(j, m atPut("z" .. j, j))
			assertEquals(m at(y), 2)
			assertEquals(m size, 21)
		)
	)
)
