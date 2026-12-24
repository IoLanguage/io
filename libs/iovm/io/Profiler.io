//metadoc Profiler category Debug

Profiler do(
	/*doc Profiler Entry
	What the profiler gathered for one method or primitive: name, where
	(the file and line of a method's code), kind ("method" or
	"primitive"), calls, steps, selfTime and totalTime (seconds; nil for a
	primitive). See Block profilerTime and profilerTotalTime for what the
	two times cover.
	*/
	Entry := Object clone do(
		name ::= nil
		where ::= nil
		kind ::= nil
		calls ::= 0
		steps ::= 0
		selfTime ::= nil
		totalTime ::= nil
	)

	/*doc Profiler entries
	Returns a list of Profiler Entry objects, one for each method and
	primitive that ran while the profiler was on. Blocks made from the
	same code (a block created each time a method runs, say) share an
	entry.
	*/
	entries := method(
		byKey := Map clone
		self timedObjects foreach(o,
			if(getSlot("o") type == "Block",
				m := getSlot("o") message
				name := getSlot("o") profilerName
				if(name isNil, name = "?")
				where := m label lastPathComponent .. ":" .. m lineNumber
				key := "m " .. name .. " " .. where
				e := byKey at(key)
				if(e isNil,
					e = Entry clone setKind("method") setName(name) setWhere(where) setSelfTime(0) setTotalTime(0)
					byKey atPut(key, e)
				)
				e setCalls(e calls + getSlot("o") profilerCalls)
				e setSteps(e steps + getSlot("o") profilerSteps)
				e setSelfTime(e selfTime + getSlot("o") profilerTime)
				e setTotalTime(e totalTime + getSlot("o") profilerTotalTime)
			,
				type := getSlot("o") typeName
				name := if(type, type .. " ", "") .. getSlot("o") uniqueName
				key := "p " .. name
				e := byKey at(key)
				if(e isNil,
					e = Entry clone setKind("primitive") setName(name)
					byKey atPut(key, e)
				)
				e setCalls(e calls + getSlot("o") profilerCalls)
			)
		)
		byKey values
	)

	// A number in a column, with that many decimals
	column := method(n, width, decimals,
		n asString(0, decimals) alignRight(width)
	)

	/*doc Profiler show(optionalCount)
	Prints what was gathered: the methods by the time spent in their own
	code, then the primitives by calls, the first optionalCount of each
	(20 if it isn't given). Times are in milliseconds. Returns self.
	<br/>
	Each line is sent to the receiver as writeln, so a clone with a
	writeln of its own receives the report.
	*/
	show := method(count,
		if(count isNil, count = 20)
		all := self entries
		methods := all select(kind == "method") sortBy(block(a, b, a selfTime > b selfTime))
		primitives := all select(kind == "primitive") sortBy(block(a, b, a calls > b calls))
		inMethods := methods map(selfTime) sum
		if(inMethods isNil, inMethods = 0)
		steps := methods map(steps) sum
		if(steps isNil, steps = 0)

		self writeln("\nProfile: ", column(inMethods * 1000, 0, 2), " ms in ", methods size, " methods, ",
			column(self topLevelTime * 1000, 0, 2), " ms outside any method, ",
			column(self collectedTime * 1000, 0, 2), " ms in blocks since collected, ",
			steps + self topLevelSteps + self collectedSteps, " steps")
		self writeln("Collecting garbage took ", column(self collectingTime * 1000, 0, 2), " ms and ",
			column(self idleTime * 1000, 0, 2), " ms went by asleep or outside Io; neither is in a method's time.")
		self writeln("(measuring took about ", column(self measuringTime * 1000, 0, 2), " ms more, which is not in these times)")
		if(methods isEmpty,
			self writeln("  no method ran while the profiler was on")
		,
			self writeln("\n   self ms  total ms     calls     steps  method")
			methods slice(0, count) foreach(e,
				// A method that has not returned (an actor's loop, the
				// method that called stop) has no total yet
				total := if(e totalTime < e selfTime, "-" alignRight(10), column(e totalTime * 1000, 10, 2))
				self writeln(column(e selfTime * 1000, 10, 2), total,
					column(e calls, 10, 0), column(e steps, 10, 0),
					"  ", e name alignLeft(24), " ", e where)
			)
			if(methods size > count, self writeln("  ... and ", methods size - count, " more"))
		)
		if(primitives isNotEmpty,
			self writeln("\n     calls  primitive")
			primitives slice(0, count) foreach(e,
				self writeln(column(e calls, 10, 0), "  ", e name)
			)
			if(primitives size > count, self writeln("  ... and ", primitives size - count, " more"))
		)
		self writeln("")
		self
	)

	/*doc Profiler profile(code)
	Runs code with the profiler on, then prints what it gathered (see
	show). Returns what code returned.
	*/
	profile := method(
		self start
		result := call evalArgAt(0)
		self stop
		self show
		getSlot("result")
	)
)
