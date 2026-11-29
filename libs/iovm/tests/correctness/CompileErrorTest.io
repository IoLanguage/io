CompileErrorTest := UnitTest clone do(
	// Unfinished or malformed source raises a "compile error" exception that
	// code can catch, and the VM carries on. These used to crash the VM: the
	// parser freed the lexer that its caller freed again, and raising the
	// error popped collector pauses that their owners popped again.

	compileError := method(src,
		e := try(doString(src))
		if(e, e error, nil)
	)

	testUnfinishedSourceRaises := method(
		list("x := (", "(", ")", "x := [", "foo(1, ", "\"abc", "\"\"\"abc", "a(b(c", "list(1,2") foreach(src,
			err := compileError(src)
			assertTrue(err != nil)
			assertTrue(err beginsWithSeq("compile error: "))
		)
	)

	testErrorSaysWhatAndWhere := method(
		assertEquals("compile error: \"unmatched ()s\" on line 1 character 8", compileError("list(1,2"))
		assertTrue(compileError("1\n(") containsSeq("on line 2 "))
	)

	testEveryEntryPointRaises := method(
		assertTrue(try("x := (" asMessage) error beginsWithSeq("compile error"))
		assertTrue(try(Compiler messageForString("(", "t")) error beginsWithSeq("compile error"))
		assertTrue(try(Lobby doString("1 + (")) error beginsWithSeq("compile error"))
		assertTrue(try(method(doString("x := ("); "not reached") call) error beginsWithSeq("compile error"))
	)

	testVmCarriesOnAfterManyErrors := method(
		500 repeat(compileError("x := ("); list(1, 2, 3) map(v, v asString))
		Collector collect
		assertEquals(14, doString("list(1, 2, 3) map(x, x * x) sum"))
	)

	// Errors found by the operator shuffle, after parsing. Each of these used
	// to carry on past the error and read or write out of bounds.

	testAssignWithoutValueRaises := method(
		list("a :=", "b := 1; a :=; c := 2", "a = ", "a ::=") foreach(src,
			assertTrue(compileError(src) containsSeq("must be followed by a value"))
		)
		assertEquals(3, doString("x := 1; x + 2"))
	)

	testTooManyPendingOperatorsRaises := method(
		// each `+` waits for its right side, so each takes a level
		src := "1"
		40 repeat(src = src .. " +")
		err := compileError(src .. " 1")
		assertTrue(err beginsWithSeq("compile error: Overflowed operator stack"))
		assertEquals(7, doString("1 + 2 * 3"))
	)

	testBadOperatorTableEntriesRaise := method(
		OperatorTable operators atPut("tooLoose", 99)
		OperatorTable assignOperators atPut("<~", 5)
		e1 := compileError("1 tooLoose 2")
		e2 := compileError("a <~ 2")
		OperatorTable operators removeAt("tooLoose")
		OperatorTable assignOperators removeAt("<~")
		assertTrue(e1 containsSeq("Precedence for operators must be between"))
		assertTrue(e2 containsSeq("is not a symbol"))
		assertEquals(7, doString("1 + 2 * 3"))
	)

	testValidSourceStillCompiles := method(
		assertEquals(3, doString("1 + 2"))
		assertEquals(nil, compileError("x := (1 + 2) * 3"))
	)
)
