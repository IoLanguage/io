// Code that is written once runs once. Every case here reaches `hit`, a
// method whose first primitive appends to a list, a known number of times;
// a primitive the evaluator repeats shows up as an extra entry. The
// evaluator has repeated one twice before: after a tail call (#568), and
// in the parent of a coroutine that ended on a compile error. Both went
// unseen because the tests around them used primitives, such as
// arithmetic, that give the same answer when run again.

RunsOnceTest := UnitTest clone do(

	Probe := Object clone do(
		hits ::= nil
		init := method(hits = list())

		hit := method(hits append(1); nil)
		hitValue := method(v, hits append(v); v)
		forward := method(hits append(1); nil)

		viaForward := method(self noSuchSlot)
		viaSelf := method(self hit)
		viaPerform := method(perform("hit"))
		viaPerformWithArgList := method(performWithArgList("hit", list()))
		viaDoMessage := method(doMessage(message(hit)))
		viaDoString := method(doString("hit"))
		viaDo := method(do(hit))
		viaLexicalDo := method(lexicalDo(hit))
		viaQuestion := method(?hit)
		viaIf := method(c, if(c, hit, hit))
		viaIfThenElse := method(c, if(c) then(hit) else(hit))
		viaElseif := method(c, if(c == 1) then(hit) elseif(c == 2) then(hit) else(hit))
		viaReturn := method(return hit)
		viaBlock := method(b := block(hit); b call)
		viaBlockInTailPosition := method(block(hit) call)
		evalArg := method(call evalArgAt(0))
		viaEvalArgAt := method(evalArg(hit))
		viaSender := method(call sender doMessage(call argAt(0)))
		viaRepeat := method(n, n repeat(hit))
		viaFor := method(n, for(i, 1, n, hit))
		viaWhile := method(n, i := 0; while(i < n, i = i + 1; hit))
		viaForeach := method(l, l foreach(v, hit))
		viaMap := method(l, l map(v, hit))
		viaSelect := method(l, l select(v, hit; true))
		viaReduce := method(l, l reduce(a, b, hit; a))
		viaTry := method(try(hit))
		viaIfTrueIfFalse := method(v, v ifTrue(hit) ifFalse(hit))
		viaAndOr := method(true and hit; false or hit)
		viaIfNil := method(nil ifNil(hit))
		viaIfNonNil := method(1 ifNonNil(hit))
		tail1 := method(hit)
		tail2 := method(tail1)
		tail3 := method(tail2)
		viaNestedArguments := method(hitValue(hitValue(hitValue(1))))
		viaCoroutine := method(coroDo(hit); yield; yield)
		viaInterpolate := method("#{hit}" interpolate)
		viaTailCallInForeach := method(list(1) foreach(v, tail3))
		viaTailCallInRepeat := method(3 repeat(tail3))

		// Runs `src` in a coroutine that ends with an error, then hits
		// once. The method body is already parsed, so nothing stands
		// between the coroutine ending and the append.
		hitAfterCoroutineRunning := method(src,
			c := Coroutine clone
			c setRunTarget(Lobby) setRunLocals(Lobby) setRunMessage(Message fromString(src))
			c setParentCoroutine(Scheduler currentCoroutine)
			c setSlot("handleException", nil) // the error is meant; don't print it
			c run
			hits append(1)
		)
	)

	Child := Probe clone do(
		hit := method(resend)
		viaSuper := method(super(hit))
	)

	assertHits := method(expected, name,
		p := Probe clone
		call sender doMessage(call argAt(2), p)
		if(p hits size != expected,
			fail(name .. ": expected " .. expected .. " but ran " .. p hits size .. " times")
		)
	)

	testMessageSends := method(
		p := Probe clone; p viaForward; assertEquals(1, p hits size)
		p := Probe clone; p viaSelf; assertEquals(1, p hits size)
		p := Probe clone; p viaPerform; assertEquals(1, p hits size)
		p := Probe clone; p viaPerformWithArgList; assertEquals(1, p hits size)
		p := Probe clone; p viaDoMessage; assertEquals(1, p hits size)
		p := Probe clone; p viaDoString; assertEquals(1, p hits size)
		p := Probe clone; p viaDo; assertEquals(1, p hits size)
		p := Probe clone; p viaLexicalDo; assertEquals(1, p hits size)
		p := Probe clone; p viaQuestion; assertEquals(1, p hits size)
		p := Probe clone; p viaReturn; assertEquals(1, p hits size)
		p := Probe clone; p viaEvalArgAt; assertEquals(1, p hits size)
		p := Probe clone; p viaSender(p hit); assertEquals(1, p hits size)
		p := Probe clone; p viaInterpolate; assertEquals(1, p hits size)
		p := Probe clone; p viaNestedArguments; assertEquals(3, p hits size)
		c := Child clone; c viaSuper; assertEquals(1, c hits size)
	)

	testTailCalls := method(
		p := Probe clone; p tail1; assertEquals(1, p hits size)
		p := Probe clone; p tail3; assertEquals(1, p hits size)
		p := Probe clone; p viaTailCallInForeach; assertEquals(1, p hits size)
		p := Probe clone; p viaTailCallInRepeat; assertEquals(3, p hits size)
	)

	testBranches := method(
		p := Probe clone; p viaIf(true); assertEquals(1, p hits size)
		p := Probe clone; p viaIf(false); assertEquals(1, p hits size)
		p := Probe clone; p viaIfThenElse(true); assertEquals(1, p hits size)
		p := Probe clone; p viaIfThenElse(false); assertEquals(1, p hits size)
		p := Probe clone; p viaElseif(1); p viaElseif(2); p viaElseif(3); assertEquals(3, p hits size)
		p := Probe clone; p viaIfTrueIfFalse(true); p viaIfTrueIfFalse(false); assertEquals(2, p hits size)
		p := Probe clone; p viaAndOr; assertEquals(2, p hits size)
		p := Probe clone; p viaIfNil; assertEquals(1, p hits size)
		p := Probe clone; p viaIfNonNil; assertEquals(1, p hits size)
	)

	testLoops := method(
		p := Probe clone; p viaRepeat(3); assertEquals(3, p hits size)
		p := Probe clone; p viaFor(3); assertEquals(3, p hits size)
		p := Probe clone; p viaWhile(3); assertEquals(3, p hits size)
		p := Probe clone; p viaForeach(list(1, 2, 3)); assertEquals(3, p hits size)
		p := Probe clone; p viaMap(list(1, 2, 3)); assertEquals(3, p hits size)
		p := Probe clone; p viaSelect(list(1, 2, 3)); assertEquals(3, p hits size)
		p := Probe clone; p viaReduce(list(1, 2, 3)); assertEquals(2, p hits size)
	)

	testBlocksTryAndCoroutines := method(
		p := Probe clone; p viaBlock; assertEquals(1, p hits size)
		p := Probe clone; p viaBlockInTailPosition; assertEquals(1, p hits size)
		p := Probe clone; p viaTry; assertEquals(1, p hits size)
		p := Probe clone; p viaCoroutine; assertEquals(1, p hits size)
	)

	// The first of these is the one that failed: doString of source that
	// does not compile both raised the error and told the eval loop it had
	// set up a frame, and the error path left that second claim standing.
	testAfterACoroutineEndsWithAnError := method(
		list(
			"doString(\"foo(\")",
			"doFile(\"/no/such/file\")",
			"\"#{foo(}\" interpolate",
			"1 noSuchSlot",
			"Exception raise(\"x\")",
			"list(1) at(\"a\")",
			"if(nil noSuchSlot, 1)",
			"list(1) foreach(v, v noSuchSlot)",
			"for(i, 1, \"x\", 1)",
			"Object clone do(noSuchSlot)",
			"3 repeat(1 noSuchSlot)",
			"while(true, 1 noSuchSlot)",
			"list(1, 2) sortBy(block(a, b, a noSuchSlot))",
			"Lobby perform(\"noSuchSlot\")",
			"method(return 1 noSuchSlot) call",
			"block(1 noSuchSlot) call",
			"try(1 noSuchSlot) pass",
			"Object lexicalDo(noSuchSlot)"
		) foreach(src,
			p := Probe clone
			try(p hitAfterCoroutineRunning(src))
			if(p hits size != 1,
				fail("after a coroutine running `" .. src .. "`: ran " .. p hits size .. " times")
			)
		)
	)

	// The arguments of perform ran twice: once before perform was called,
	// as for any primitive, and once more in the method it calls.
	testArgumentsOfPerform := method(
		p := Probe clone
		o := Object clone do(
			one := method(a, a)
			none := method(5)
			second := method(a, call evalArgAt(1))
			name := method(a, call argAt(1) name)
		)
		assertEquals(1, o perform("one", p hitValue(1)))
		assertEquals(list(1), p hits)

		// one that isn't named is left alone, as in o one(1, 2)
		p setHits(list())
		assertEquals(1, o perform("one", p hitValue(1), p hitValue(2)))
		assertEquals(list(1), p hits)

		p setHits(list())
		assertEquals(5, o perform("none", p hitValue(1)))
		assertEquals(list(), p hits)

		p setHits(list())
		assertEquals(2, o perform("second", p hitValue(1), p hitValue(2)))
		assertEquals(list(1, 2), p hits)

		assertEquals("foo", o perform("name", 1, foo bar))

		// the slot name is an argument too, and runs once
		p setHits(list())
		assertEquals(7, o perform(p hitValue("one"), 7))
		assertEquals(list("one"), p hits)

		// a primitive
		p setHits(list())
		assertEquals(3, 1 perform("+", p hitValue(2)))
		assertEquals(list(2), p hits)
	)

	testArgumentsOfPerformReachForward := method(
		o := Object clone do(forward := method(list(call message name, call evalArgs)))
		assertEquals(list("zork", list(1, 2)), o perform("zork", 1, 2))
		assertEquals(list("zork", list(1, 2)), o performWithArgList("zork", list(1, 2)))
	)
)
