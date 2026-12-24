// A method can be called with more arguments than it names. Only the named
// ones are evaluated beforehand; the rest stay messages, for
// `call argAt` and `call evalArgAt`. The buffer for the evaluated ones was
// sized by the names but filled, and cleared, by the number of arguments
// passed, which overwrote the rest of the frame or the C heap.

ExtraArgsTest := UnitTest clone do(
	one := method(a, a)
	five := method(a, b, c, d, e, list(a, b, c, d, e))

	// Up to four values are kept in the frame itself
	testExtraLiterals := method(
		assertEquals(1, one(1, 2, 3, 4, 5))
		assertEquals(1, one(1, 2, 3, 4, 5, 6))
		assertEquals(1, one(1, 2, 3, 4, 5, 6, 7))
		assertEquals(1, one(1, 2, 3, 4, 5, 6, 7, 8))
		assertEquals(1, one(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16))
	)

	testExtraArgsThatAreNotLiterals := method(
		x := 10
		assertEquals(10, one(x, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12))
		assertEquals(1, one(1, x, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12))
		assertEquals(1, one(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, x))
		assertEquals(11, one(x + 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, x))
	)

	// More than four are kept in a buffer of their own
	testManyNamedArgsAndMoreExtraOnes := method(
		x := 10
		200 repeat(
			assertEquals(list(1, 2, 3, 4, 5), five(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24))
			assertEquals(list(10, 2, 3, 4, 5), five(x, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24))
		)
	)

	testTheCallerGoesOn := method(
		l := list
		for(i, 1, 50, l append(one(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12) + i))
		assertEquals(50, l size)
		assertEquals(51, l last)
	)

	testBlocks := method(
		b := block(a, a)
		assertEquals(1, b call(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12))
	)

	testATailCall := method(
		viaTail := method(one(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12))
		assertEquals(1, viaTail)
	)

	// The extra ones are not evaluated until the method asks
	testExtraArgsStayMessages := method(
		evaluated := 0
		none := method(a, a)
		assertEquals(1, none(1, evaluated = evaluated + 1, evaluated = evaluated + 1))
		assertEquals(0, evaluated)

		last := method(a, call evalArgAt(6))
		assertEquals(7, last(1, 2, 3, 4, 5, 6, 7))
		name := method(a, call argAt(5) name)
		assertEquals("foo", name(1, 2, 3, 4, 5, foo bar))
	)
)
