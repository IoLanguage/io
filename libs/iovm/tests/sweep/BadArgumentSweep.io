// Calls every primitive (CFunction) reachable from a set of receivers with
// each of a set of bad argument lists: nothing, nil, the wrong type, out of
// range numbers. It checks two things:
//
//   - The VM survives. A primitive that reads or writes out of bounds, or
//     ends the process, stops the sweep; the last "TRY" line on standard
//     error names it.
//   - A call that raised an exception changed nothing: the receiver and the
//     work folder are as they were. A "CHANGED" line names one that did.
//
// Run with `make check-sweep`, which gives it a work folder under build/ as
// "." and fails on either. A new primitive is picked up automatically if
// its receiver is in `makers`.

// Not called: these stop or take over the run (flow control, exit, waiting,
// reading input), replace the receiver's protos, print, or evaluate code.
never := list("setIsActivatable", "break", "continue", "return", "returnIfNonNil", "stopStatus", "exit", "system", "sleep", "wait", "pause", "yield", "loop", "while", "remove", "removeAll",
	"launchScript", "runCommand", "shellExecute", "readLine", "readLines", "standardInput", "popen", "pclose",
	"setCurrentWorkingDirectory", "moveTo", "copyToPath",
	"resume", "resumeLater", "run", "main", "freeStack", "callcc", "collect", "debugOn", "exitWithCode",
	"daemon", "errorNumber", "activeCpus", "repeat", "pauseCurrentAndResumeSelf", "resumeParentCoroutine",
	"yieldCurrentAndResumeSelf", "returnIfError", "raise", "raiseFrom", "pass", "setSchedulerSleepSeconds",
	"thisContext", "become", "removeAllProtos", "removeProto", "setProto", "setProtos", "prependProto", "appendProto",
	"removeAllSlots", "do", "doFile", "doRelativeFile", "doString", "doMessage", "lexicalDo", "print", "println", "write", "writeln",
	"show", "showStack", "printBackTrace", "backTraceString", "for", "foreach", "foreachSlot", "rangeFill", "cPrint", "linePrint", "perform", "performWithArgList", "evalArg", "evalArgAndReturnSelf", "evalArgAndReturnNil", "if", "method", "block", "message", "setSlot", "newSlot", "updateSlot", "setSlotWithType", "getSlot", "ancestorWithSlot", "contextWithSlot", "localsUpdateSlot", "localsForward", "argIsActivationRecord", "argIsCall", "try", "stdout", "stderr", "flush")

// The receivers, each made fresh for every call, and how to tell whether one
// changed ("-" where there is nothing useful to compare).
makers := Map clone
snaps := Map clone
makers atPut("Sequence", block("abc def"));              snaps atPut("Sequence", block(r, r size asString .. r asString))
makers atPut("MutableSequence", block("abc def" asMutable)); snaps atPut("MutableSequence", block(r, list(r size, r itemType, r encoding, r asBase64) join("|")))
makers atPut("List", block(list(1, 2, 3)));              snaps atPut("List", block(r, r size asString .. ":" .. r map(v, getSlot("v") type) join(",")))
makers atPut("Map", block(Map clone atPut("a", 1)));      snaps atPut("Map", block(r, r keys sort join(",") .. r size))
makers atPut("Number", block(5));                        snaps atPut("Number", block(r, r asString))
makers atPut("Date", block(Date clone fromNumber(1000000)));  snaps atPut("Date", block(r, r asNumber asString))
makers atPut("Duration", block(Duration clone fromNumber(100))); snaps atPut("Duration", block(r, r asNumber asString))
makers atPut("File", block(File with("fuzz.txt")));     snaps atPut("File", block(r, list(r path, r isOpen, r mode) join("|")))
makers atPut("Directory", block(Directory with("."))); snaps atPut("Directory", block(r, r path))
makers atPut("Object", block(Object clone));            snaps atPut("Object", block(r, r slotNames sort join(",")))
makers atPut("Block", block(block(x, x)));              snaps atPut("Block", block(r, getSlot("r") argumentNames join(",") .. getSlot("r") code))
makers atPut("Message", block(message(a b(c))));        snaps atPut("Message", block(r, r code .. r arguments size))
makers atPut("Vector", block(Vector clone setSize(3))); snaps atPut("Vector", block(r, list(r size, r itemType, r asBase64) join("|")))
makers atPut("WeakLink", block(WeakLink clone));         snaps atPut("WeakLink", block(r, "-"))
makers atPut("System", block(System));                    snaps atPut("System", block(r, "-"))
makers atPut("Collector", block(Collector));              snaps atPut("Collector", block(r, "-"))
makers atPut("Compiler", block(Compiler));                snaps atPut("Compiler", block(r, "-"))
makers atPut("Coroutine", block(Coroutine clone));        snaps atPut("Coroutine", block(r, "-"))
makers atPut("Sandbox", block(Sandbox clone));            snaps atPut("Sandbox", block(r, "-"))
makers atPut("Call", block(method(call) call));           snaps atPut("Call", block(r, "-"))
makers atPut("CFunction", block(Object getSlot("type"))); snaps atPut("CFunction", block(r, "-"))
makers atPut("Exception", block(Exception clone));        snaps atPut("Exception", block(r, "-"))
makers atPut("true", block(true));                        snaps atPut("true", block(r, "-"))
makers atPut("nil", block(nil));                          snaps atPut("nil", block(r, "-"))

// A file that isn't there can't be opened, and the mode is set before trying.
// That is an I/O failure after valid arguments, not a bad argument.
expectedToChange := list("File openForReading")

report := method(File standardError write(call evalArgs join, "\n") flush)
emptyWorkFolder := method(try(Directory with(".") items foreach(f, if(f, f remove))))
fsSnap := method(l := list(); Directory with(".") items foreach(f, if(f, l append(f name))); l sort join(","))
describe := method(args, args map(v, getSlot("v") asSimpleString) join(", "))

argSets := list(list(), list(nil), list(nil, nil), list("abc"), list(-1), list(100000), list(0, nil), list("abc", nil), list(nil, "abc"), list(-1, -1), list(Object clone), list(list(1), nil), list(0.5, "abc", nil), list(100000, 100000))

emptyWorkFolder
makers keys sort foreach(type,
	proto := makers at(type) call
	names := list()
	list(getSlot("proto")) appendSeq(getSlot("proto") ancestors) foreach(a,
		a slotNames foreach(n, if(a getSlot(n) type == "CFunction", names appendIfAbsent(n)))
	)
	names sort foreach(n,
		if(never contains(n), continue)
		key := type .. " " .. n
		report("TRY ", key)
		argSets foreach(args,
			r := makers at(type) call
			before := snaps at(type) call(getSlot("r"))
			fsBefore := fsSnap
			e := try(getSlot("r") performWithArgList(n, args))
			if(e and expectedToChange contains(key) not,
				after := snaps at(type) call(getSlot("r"))
				if(after != before, report("CHANGED ", key, "(", describe(args), ")  ", before, " -> ", after))
				if(fsSnap != fsBefore, report("CHANGED the work folder: ", key, "(", describe(args), ")"))
			)
			emptyWorkFolder
		)
	)
)

// Work the allocator and the collector, so heap damage shows up here
2000 repeat(i, l := list(i, i asString, Object clone); s := ("abc" .. i) asMutable uppercase)
Collector collect
report("SWEEP DONE")
