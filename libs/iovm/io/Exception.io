
Call do(
	description := method(
		//doc Call description Returns a description of the receiver as a String.
		m := self message
		s := self target type .. " " .. m name
		s alignLeft(36) .. " " .. m label lastPathComponent .. " " .. m lineNumber
	)

	delegateTo := method(target, altSender,
		/*doc Call delegateTo(target, altSender)
		Sends the call's message to target (and relays it's stop status).
		The sender is set to altSender, if it is supplied.
		Returns the result of the message.
		*/
		call relayStopStatus(target doMessage(self message clone setNext, altSender ifNilEval(self sender)))
	)

	delegateToMethod := method(target, methodName,
		/*doc Call delegateToMethod(target, methodName)
		Sends the call's message to target via the method specified by methodName.
		Returns the result of the message.
		*/
		call relayStopStatus(target doMessage(self message clone setNext setName(methodName), self sender))
	)

	/*doc Call evalArgs
	Returns a list containing the call message arguments evaluated in the context of the sender.
	*/
	evalArgs := method(self message argsEvaluatedIn(sender)) setPassStops(true)

	//doc Call hasArgs Returns true if the call was passed arguments.
	hasArgs  := method(argCount > 0)

	//doc Call argCount Returns the number of arguments for the call. Shortcut for "call message argCount".
	argCount := method(self message argCount)
)

Message description := method(
	//doc Message description Returns a string containing a short description of the method.
	self name alignLeft(36) .. self label lastPathComponent .. " " .. self lineNumber
)

Scheduler := Object clone do(
	//metadoc Scheduler category Core
	//metadoc Scheduler description Io's coroutine scheduler.

	//doc Scheduler yieldingCoros The List of yielding Coroutine objects.
	//doc Scheduler setYieldingCoros(aListOfCoros) Sets the list of yielding Coroutine objects.
	yieldingCoros ::= List clone

	//doc Scheduler timers The List of active timers, each a list(wakeTime, coroutine), sorted by wakeTime.
	//doc Scheduler setTimers(aListOfTimers) Sets the list of active timers.
	timers ::= List clone

	//doc Scheduler currentCoroutine Returns the currently running coroutine.
	currentCoroutine := method(Coroutine currentCoroutine)

	addTimerAt := method(wakeTime, coro,
		/*doc Scheduler addTimerAt(wakeTime, aCoroutine)
		Parks aCoroutine off the run queue, to be moved back onto it
		once <tt>wakeTime</tt> (seconds since the epoch) has passed.
		Replaces any existing timer for the same coroutine. Returns self.
		*/
		removeTimerFor(coro)
		entry := list(wakeTime, coro)
		i := 0
		timers foreach(t, if(t at(0) > wakeTime, break); i = i + 1)
		timers atInsert(i, entry)
		self
	)

	addTimer := method(s, coro,
		/*doc Scheduler addTimer(seconds, aCoroutine)
		Parks aCoroutine off the run queue, to be moved back onto it
		once at least <tt>seconds</tt> have elapsed. Returns self.
		*/
		addTimerAt(Date clone now asNumber + s, coro)
	)

	removeTimerFor := method(coro,
		/*doc Scheduler removeTimerFor(aCoroutine)
		Removes any timer entries for aCoroutine. Used when a parked
		coroutine is resumed by something other than its timer (e.g. a
		finished child coroutine resuming its parent). Returns self.
		*/
		timers selectInPlace(t, t at(1) != coro)
		self
	)

	wakeExpiredTimers := method(
		/*doc Scheduler wakeExpiredTimers
		Moves coroutines whose timer deadlines have passed back onto
		the run queue, in deadline order. Returns self.
		*/
		// (written without a return: this is sent at every yield and
		// pause, and with no timers it should cost as little as it can)
		if(timers isNotEmpty,
			now := Date clone now asNumber
			while(timers isNotEmpty and(timers first at(0) <= now),
				yieldingCoros appendIfAbsent(timers removeFirst at(1))
			)
		)
		self
	)

	idleUntilNextTimer := method(
		/*doc Scheduler idleUntilNextTimer
		Called when no coroutine is runnable but timers are pending:
		performs a single blocking host wait until the nearest timer
		deadline, then wakes expired timers. This is the VM's only
		idle point — under WASI 0.1/0.2 it is a host sleep; under
		WASI 0.3 it would await a host future instead. Returns self.
		*/
		if(timers isEmpty, return self)
		remaining := timers first at(0) - Date clone now asNumber
		if(remaining > 0, System sleep(remaining))
		wakeExpiredTimers
	)

	waitForCorosToComplete := method(
		//doc Scheduler waitForCorosToComplete Runs the scheduler until no coroutines are runnable and no timers are pending.
		loop(
			wakeExpiredTimers
			if(yieldingCoros size > 0, yield; continue)
			if(timers size > 0, idleUntilNextTimer; continue)
			break
		)
	)
)

Coroutine do(
	//metadoc Coroutine category Core
	//metadoc Coroutine description Coroutine is an primitive for Io's lightweight cooperative C-stack based threads.

	//doc Coroutine handlerStack The list of resumable exception handler entries for this coroutine, or nil.
	//doc Coroutine setHandlerStack
	handlerStack ::= nil

	init := method(
		recentInChain = nil
	)
	
	//doc Coroutine stackSize Stack size allocated for each new coroutine. Coroutines will automatically chain themselves as need if more stack space is required.
	//doc Coroutine setStackSize(aNumber) Sets the stack size in bytes to allocate for new Coros. Returns self.
	//stackSize ::= 131072 // PPC needs 128k for current parser
	stackSize ::= 131072 // PPC needs 128k for current parser

	//doc Coroutine exception Returns the current exception or nil if there is none.
	//doc Coroutine setException
	exception ::= nil

	//doc Coroutine parentCoroutine Returns the parent coroutine this one was chained from or nil if it wasn't chained. When a Coroutine ends, it will attempt to resume its parent.

	//doc Coroutine setParentCoroutine(aCoro) Sets the parent coroutine. Returns self.
	parentCoroutine ::= nil
	
	//doc Coroutine recentInChain Returns the coroutine in the coro chain which was most recently run, so you can pause and resume coroutine based constructs like try and actors.
	recentInChain := Coroutine

	//doc Coroutine runTarget The object which the coroutine will send a message to when it starts.
	//doc Coroutine setRunTarget(anObject)
	runTarget ::= nil

	//doc Coroutine runLocals The locals object in whose context the coroutine will send its run message.
	//doc Coroutine setRunLocals
	runLocals ::= nil

	//doc Coroutine runMessage The message to send to the runTarget when the coroutine starts.
	//doc Coroutine setRunMessage
	runMessage ::= nil

	//doc Coroutine result The result set when the coroutine ends.
	//doc Coroutine setResult
	result ::= nil

	//doc Coroutine label A label slot useful for debugging purposes.
	//doc Coroutine setLabel(aLabel) Sets the comment label for the Coro. Return self.
	label ::= ""

	//doc Coroutine waitingFuture The Future the coroutine is parked on (see Future waitOnResult), or nil.
	waitingFuture := nil

	//doc Coroutine tryCaller The coroutine that is running the receiver with try, and so does nothing else until the receiver ends. Nil for a coroutine that try did not make.
	tryCaller := nil

	//doc Coroutine inException Set to true when processing an exception in the coroutine.
	//doc Coroutine setInException(aBool) Set the inException status. Returns self.
	inException ::= false


	yieldingCoros ::= Scheduler yieldingCoros
	//doc Coroutine yieldingCoros Reference to Scheduler yieldingCoros.
	//--doc Coroutine setYieldingCoros(aListOfCoros)

	debugWriteln := nil
	//doc Coroutine debugWriteln See <tt>Object debugWriteln</tt>.

	label := method(self uniqueId)
	setLabel := method(s, self label = s .. "_" .. self uniqueId)

	showYielding := method(s,
		//doc Coroutine showYielding Prints a list of yielding coroutines to STDOUT.
		writeln("   ", label, " ", s)
		yieldingCoros foreach(v, writeln("    ", v uniqueId))
	)

	isYielding := method(yieldingCoros contains(self))
	//doc Coroutine isYielding Returns true if the receiver is yielding (not paused or running).

	yield := method(
		/*doc Coroutine yield
		Yields to another coroutine in the yieldingCoros queue.
		Coroutines whose timer deadlines have passed are moved back
		onto the queue first. Stale entries for finished coroutines
		are dropped (resuming one would restart its body). Does
		nothing if yieldingCoros is empty. Returns when the receiver's
		own turn comes round.
		<br/>
		Raises the exception endWaitWith left for the receiver, if there
		is one, when its turn comes round.
		*/
		//showYielding("yield")
		//writeln("Coro ", self uniqueId, " yielding - yieldingCoros = ", yieldingCoros size)
		Scheduler wakeExpiredTimers
		if(yieldingCoros isEmpty,
			if(self getSlot("waitException"), self raiseWaitException)
			return
		)
		yieldingCoros append(self)
		next := yieldingCoros removeFirst
		while(next != self and(next isFinished),
			next = yieldingCoros removeFirst
		)
		if(next != self,
			//writeln(Scheduler currentCoroutine label, " yield - ", next label, " resume")
			// resume answers nil if that coroutine ran to its end and
			// handed control straight back. This one is still on the
			// queue, behind any others, and they have their turn first.
			if(next resume not,
				while(next := yieldingCoros removeFirst,
					if(next == self, break)
					if(next isFinished not, if(next resume, break))
				)
			)
		)
		if(self getSlot("waitException"), self raiseWaitException)
		nil
	)

	resumeLater := method(
		/*doc Coroutine resumeLater
		Promotes receiver to the top of the yieldingCoros queue, but not yielding to it.
		When current coroutine yields, receiver will resume.
		*/
		//waitingOn remove(call sender)
		//if(waitingOn isEmpty,
			yieldingCoros remove(self)
			yieldingCoros atInsert(0, self)
		//)
		//writeln(self label, " resumeLater")
	)


	pause := method(
		/*doc Coroutine pause
		Removes current coroutine from the yieldingCoros queue and
		yields to another coro. If nothing is runnable but timers are
		pending, the VM idles (a single blocking host wait) until the
		nearest timer deadline. <tt>System exit</tt> is executed if no
		coros and no timers are left.
		<br/>
		You can resume a coroutine using either <tt>resume</tt> or <tt>resumeLater</tt> message.
		<br/>
		Raises the exception endWaitWith left for the receiver, if there
		is one, before it pauses or when it is resumed.
		*/
		yieldingCoros remove(self)
		if(isCurrent,
			if(self getSlot("waitException"), self raiseWaitException)
			loop(
				Scheduler wakeExpiredTimers
				// (the if spares a running program the while's own steps)
				if(yieldingCoros isEmpty,
					while(yieldingCoros isEmpty and(Scheduler timers isEmpty not),
						Scheduler idleUntilNextTimer
					)
				)
				next := yieldingCoros removeFirst
				if(next isNil,
					Exception raise("Scheduler: nothing left to resume so we are exiting")
					writeln("Scheduler: nothing left to resume so we are exiting")
					self showStack
					System exit
				)
				if(next == self, break)
				if(next isFinished not,
					// resume answers nil if that coroutine ran to its
					// end and handed control straight back. Nothing has
					// resumed this one, so it stays paused: retry.
					if(next resume, break)
				)
				// (or a stale entry for a finished coroutine: drop it and retry)
			)
			if(self getSlot("waitException"), self raiseWaitException)
		,
			yieldingCoros remove(self)
		)
		nil
	)

	//doc Coroutine waitException The exception that endWaitWith has left for the receiver and that has not been raised yet, or nil.
	waitException := nil

	/*doc Coroutine innermost
	Returns the coroutine that is doing the receiver's work now: the
	receiver, or the one it is running with <tt>try</tt> and waiting
	for, or the one that one is running, and so on down.
	*/
	innermost := method(
		c := self
		while(k := c runningChild, c = k)
		c
	)

	/*doc Coroutine endWaitWith(anException)
	Ends the wait the receiver is in. anException is raised in the
	receiver at the point where it waits: in <tt>wait</tt>,
	<tt>yield</tt> or <tt>pause</tt>, or where it uses the result of a
	Future. The code there can catch it with <tt>try</tt> like any other
	exception.
	<br/>
	If the receiver is inside a <tt>try</tt>, the wait is in the
	coroutine of that try's body (see innermost), and that is where the
	exception is raised. If the receiver is not waiting, the exception
	is raised when it next comes to wait; code that never waits is not
	interrupted. If one is already on its way, anException replaces it.
	Does nothing to a coroutine that has finished. Returns self.
	*/
	endWaitWith := method(e,
		c := self innermost
		if(c isFinished, return self)
		c setSlot("waitException", e)
		if(c isCurrent not, c resumeLater)
		self
	)

	// Raises the exception endWaitWith left, in the receiver, which is
	// the current coroutine
	raiseWaitException := method(
		e := self getSlot("waitException")
		self setSlot("waitException", nil)
		self waitEnded
		// So that it can be printed with the calls that led to the wait
		if(e coroutine isNil, e setCoroutine(self))
		self raiseException(e)
	)

	/*doc Coroutine waitEnded
	Sent to a coroutine when its wait is ended by endWaitWith, before
	the exception is raised: takes back what the wait recorded (its
	timer, its place among a Future's waiters). A host that keeps more
	adds to it. Returns self.
	*/
	waitEnded := method(
		Scheduler removeTimerFor(self)
		f := self getSlot("waitingFuture")
		if(getSlot("f"), f stopWaiting(self))
		self
	)

	//FIXME: these two methods are identical!!
	yieldCurrentAndResumeSelf := method(
		//doc Coroutine yieldCurrentAndResumeSelf Yields to a receiver.
		//showYielding("yieldCurrentAndResumeSelf")
		yieldingCoros remove(self)
		isCurrent ifFalse(resume)
	)

	//FIXME: these two methods are identical!!
	pauseCurrentAndResumeSelf := method(
		//doc Coroutine pauseCurrentAndResumeSelf Pauses current coroutine and yields to a receiver.
		//showYielding("pauseCurrentAndResumeSelf")
		yieldingCoros remove(self)
		isCurrent ifFalse(resume)
	)

	typeId := method(self type .. "_0x" .. self uniqueId asString toBase(16))
	//doc Coroutine typeId Returns <type>_<uniqueHexId> string.

	ignoredCoroutineMethodNames := list("setResult", "main", "pauseCurrentAndResumeSelf", "resumeParentCoroutine", "raiseException")
  	//doc Coroutine ignoredCoroutineMethodNames List of methods to ignore when building a <tt>callStack</tt>.

	callStack := method(
		//doc Coroutine callStack Returns a list of Call objects.
		stack := ioStack
		stack selectInPlace(v, Object argIsCall(getSlot("v"))) reverseInPlace
		stack selectInPlace(v,
			(v target type == "Coroutine" and \
             self ignoredCoroutineMethodNames contains(v message name)) not
		)
		stack foreach(i, v, if(v target type == "Importer" and v message name == "import", stack sliceInPlace(i+1); break) )
		stack := stack unique
		//if(parentCoroutine and parentCoroutine != self, stack appendSeq(parentCoroutine callStack))
		stack
	)

	backTraceString := method(
	    //doc Coroutine backTraceString Returns a formatted callStack output along with exception info (if any). In case of CGI script, wraps output with &lt;code&gt; tag.
		if(Coroutine inException,
			writeln("\n", exception type, ": ", exception error, "\n\n")
			writeln("Coroutine Exception loop detected");
			System exit
		)
		Coroutine setInException(true)
		buf := Sequence clone

		if(getSlot("CGI") != nil and CGI isInWebScript, buf appendSeq("<code>"))

		if(exception,
			buf appendSeq(exception backTraceString)
		,
			buf appendSeq("  ---------\n  nothing on stack\n")
		)

		Coroutine setInException(false)
		buf
	)

	showStack := method(
		//doc Coroutine showStack Writes backTraceString to STDOUT.
		write(backTraceString)
	)

	resumeParentCoroutine := method(
		//doc Coroutine resumeParentCoroutine Pauses current coroutine and resumes parent.
		if(parentCoroutine, parentCoroutine pauseCurrentAndResumeSelf)
	)

	main := method(
		//doc Coroutine main [Seems to be obsolete!] Executes runMessage, resumes parent coroutine.
		setResult(self getSlot("runTarget") doMessage(runMessage, self getSlot("runLocals")))
		resumeParentCoroutine
		pause
	)

	raiseException := method(e,
		//doc Coroutine raiseException Sets exception in the receiver and signals the eval loop to unwind.
		self setException(e)
		rawSignalException
	)

	/*doc Coroutine handleException(exception)
	Sent to a coroutine as its last act when an exception has ended it
	and nothing else is set to receive that exception. The default prints
	the exception and its stack, as <tt>handleActorException</tt> does for
	an actor. The exception stays in the coroutine's <tt>exception</tt>
	slot either way.
	<br/>
	Set the slot to nil on a coroutine whose exception you will look at
	yourself; <tt>try</tt> does this, since it returns the exception.
	If handleException raises, that exception replaces the first in the
	exception slot and is printed.
	*/
	handleException := method(e, e showStack; nil)
)

Object wait := method(s,
	/*doc Object wait(s)
	Pauses current coroutine for at least <tt>s</tt> seconds without
	blocking other coroutines: the coroutine is parked on Scheduler's
	timer queue and another runnable coroutine (if any) is resumed.
	When nothing is runnable, the VM performs a single blocking host
	wait until the nearest timer deadline.
	<br/>
	Note: current coroutine may wait much longer than designated number of seconds
	depending on circumstances.
	*/
	if(s <= 0, yield; return self)
	coro := Scheduler currentCoroutine
	wakeTime := Date clone now asNumber + s
	// Something other than the timer can resume this coroutine (resume,
	// resumeLater), so pause can return before the deadline. Re-park for
	// the remaining time until the deadline has actually passed
	// (condition-variable semantics).
	loop(
		if(wakeTime <= Date clone now asNumber, break)
		Scheduler addTimerAt(wakeTime, coro)
		coro pause
		Scheduler removeTimerFor(coro)
	)
	self
)

Message do(
	codeOfLength := method(length,
		/*doc Message codeOfLength(n)
		Same as <tt>Message code</tt>, but returns first <tt>n</tt> characters only.
		*/
		c := self code
		if (c size < length, c, c exclusiveSlice(0, length) .. "...") asMutable replaceSeq("\n", ";")
	)

	asStackEntry := method(
		//doc Message asStackEntry Returns a string containing message name, file and line.
		label := label lastPathComponent fileName
		label alignLeft(19) .. lineNumber asString alignLeft(7) .. name
	)
)

Object do(
	try := method(
		/*doc Object try(code)
		Executes particular code in a new coroutine.
		Returns exception or nil if no exception is caught.
		<br/>
		See also documentation for Exception catch and pass.
		*/
		coro := Coroutine clone
		current := Coroutine currentCoroutine
		coro setSlot("parentCoroutine", current)
		coro setSlot("tryCaller", current)
		coro setSlot("handleException", nil) // try returns the exception instead
		coro setSlot("runTarget", call sender)
		coro setSlot("runLocals", call sender)
		coro setSlot("runMessage", call argAt(0))
		// An exception that endWaitWith left for this coroutine is for
		// its next wait, and until the code is done that wait is in coro.
		// One coro never came to is for the next wait after it.
		if(current getSlot("waitException"),
			coro setSlot("waitException", current getSlot("waitException"))
			current setSlot("waitException", nil)
		)
		coro run
		if(coro getSlot("waitException"),
			current setSlot("waitException", coro getSlot("waitException"))
		)
		if(coro exception, return coro exception)
		// A return, break or continue in the code ends the coroutine. Pass
		// it on to the caller, so it acts on the method or loop around try.
		ss := coro finalStopStatus
		// (getSlot, because the result may be a method)
		if(ss isReturn, call setStopStatus(ss); return coro getSlot("result"))
		if(ss isBreak or ss isContinue, call setStopStatus(ss))
		nil
	)


	withHandler := method(exceptionProto, handlerBlock,
		/*doc Object withHandler(exceptionProto, handlerBlock, body)
		Installs a resumable exception handler for exceptions matching exceptionProto,
		runs body, then removes the handler. The handlerBlock receives (exception, resume).
		To resume at the signal site, call resume invoke(value) or simply return a value.
		A return, break or continue in body removes the handler too, and acts on
		the method or loop around the call, as it does with try.
		*/
		coro := Scheduler currentCoroutine
		if(coro handlerStack isNil, coro setHandlerStack(list))
		entry := list(exceptionProto, handlerBlock)
		coro handlerStack append(entry)
		result := call relayStopStatus(call evalArgAt(2))
		coro handlerStack pop
		getSlot("result")
	)

	coroFor := method(
		/*doc Object coroFor(code)
		Returns a new coro to be run in a context of sender.
		*/
		coro := Coroutine clone
		coro setSlot("runTarget", call sender)
		coro setSlot("runLocals", call sender)
		coro setSlot("runMessage", call argAt(0))
		coro
	)

	coroDo := method(
		/*doc Object coroDo(code)
		Creates a new coro to be run in a context of sender and yields to it.
		Returns a coro.
		*/
		coro := Coroutine clone
		coro setSlot("runTarget", call sender)
		coro setSlot("runLocals", call sender)
		coro setSlot("runMessage", call argAt(0))
		current := Scheduler currentCoroutine
		Coroutine yieldingCoros atInsert(0, current)
		coro run
		// If coro ran to its end without yielding, nothing took this
		// coroutine's entry off the queue. Left there, it would resume
		// this coroutine in the middle of some later wait.
		Coroutine yieldingCoros remove(current)
		coro
	)


	coroDoLater := method(
		/*doc Object coroDoLater(code)
		Returns a new coro to be run in a context of sender.
		New coro is moved to the top of the yieldingCoros queue to be executed
		when current coro yields.
		<br/>
		Note: run target is <tt>self</tt> (i.e. receiver), not <tt>call sender</tt> as in coroDo.
		*/
		coro := Coroutine clone
		coro setSlot("runTarget", self)
		coro setSlot("runLocals", call sender)
		coro setSlot("runMessage", call argAt(0))
		Coroutine yieldingCoros atInsert(0, coro)
		coro
	)


	coroWith := method(
		//doc Object coroWith(code) Returns a new coro to be run in a context of receiver.
		coro := Coroutine clone
		coro setSlot("runTarget", self)
		coro setSlot("runLocals", call sender)
		coro setSlot("runMessage", call argAt(0))
		coro
	)

	currentCoro := method(
		//doc Object currentCoro Returns the currently running coroutine.
		Coroutine currentCoroutine
	)
)

nil do(
	catch := nil
	//doc nil catch Does nothing, returns nil. See <tt>Exception catch</tt>.

	pass := nil
	//doc nil pass Does nothing, returns nil. See <tt>Exception pass</tt>.
)

Protos Exception do(
	//metadoc Exception category Core
	/*metadoc Exception description
The Exception proto is used for raising exceptions; instances hold exception-related info.

<p><b>Raise</b><p>

An exception can be raised by calling raise() on an exception proto.
Exception raise("generic foo exception")

<p><b>Try and Catch</b><p>

To catch an exception, the try() method of the Object proto is used. try() will catch any exceptions that occur within it and return the caught exception or nil if no exception is caught.

<pre>
e := try(<doMessage>)
</pre>

To catch a particular exception, the Exception catch() method can be used. Example:

<pre>
e := try(
    // ...
)

e catch(Exception,
    writeln(e coroutine backtraceString)
)
</pre>

The first argument to catch indicates which types of exceptions will be caught. catch() returns the exception if it doesn't match and nil if it does.

<p><b>Pass</b><p>

To re-raise an exception caught by try(), use the pass method. This is useful to pass the exception up to the next outer exception handler, usually after all catches failed to match the type of the current exception:
<pre>
e := try(
    // ...
)

e catch(Error,
    // ...
) catch(Exception,
    // ...
) pass
</pre>

<p><b>Custom Exceptions</b><p>

Custom exception types can be implemented by simply cloning an existing Exception type:
<pre>
MyErrorType := Error clone
</pre>

*/

	type := "Exception"
	newSlot("error")
	//doc Exception error Returns the error description string.

	newSlot("coroutine")
	//doc Exception error Returns the coroutine that the exception occurred in.

	newSlot("caughtMessage")
	//doc Exception caughtMessage Returns the message object associated with the exception.

	newSlot("nestedException")
	//doc Exception nestedException Returns the nestedException if there is one.

	newSlot("originalCall")
	//doc Exception originalCall Returns the call object associated with the exception.

	newSlot("stackTrace")
	/*doc Exception stackTrace
	Where the exception was raised, recorded by the VM when it is raised: a
	flat List with two items per entry, innermost first, the Message being
	evaluated and the type name of its target. nil if never raised. See
	stackTraceLines for a readable form.
	*/

	stackTraceIgnoredNames := list("raiseException", "rawSignalException")
	//doc Exception stackTraceIgnoredNames Names of the VM's own raising steps, left out of the top of stackTraceLines.

	stackTraceLines := method(
		/*doc Exception stackTraceLines
		Returns the stack trace as a List of strings, innermost call first,
		each "TargetType messageName    file line". The VM's own raising
		steps and the command line's frames are left out. A
		method that was the last call in its caller replaces it (a tail
		call), so such callers do not appear.
		*/
		lines := list()
		trace := self stackTrace
		if(trace isNil, return lines)
		atTop := true
		first := nil
		i := 0
		while(i < trace size,
			m := trace at(i)
			typeName := trace at(i + 1)
			i = i + 2
			if(atTop and stackTraceIgnoredNames contains(m name), continue)
			atTop = false
			file := m label lastPathComponent
			// The host's own frames: the command line, or the browser's eval
			// or its call from JS
			if(file == "CLI.io" or m label == "IoState_runCLI()", break)
			if(typeName == "Scheduler" and(m name == "hostEval" or(m name == "hostCall")), break)
			// The VM shuffling a statement's operators just before running it;
			// a compile error raised there already names the statement.
			if(m name == "opShuffle" and m label == "[unlabeled]", continue)
			lines append((typeName .. " " .. m name) alignLeft(36) .. " " .. file .. " " .. m lineNumber)
			if(first isNil, first = m)
		)
		// The message that failed is missing from the frames when a tail
		// call replaced its frame (a forward method raising) or when the
		// error came from C. originalCall and caughtMessage still have it.
		failed := if(originalCall, originalCall message, caughtMessage)
		if(failed and failed != first,
			lines prepend(if(originalCall, originalCall description, failed description))
		)
		lines
	)

	raise := method(error, nestedException,
		//doc Exception raise(error, optionalNestedException) Raise an exception with the specified error message.
		coro := Scheduler currentCoroutine
		coro raiseException(self clone setError(error) setCoroutine(coro) setNestedException(nestedException))
	)

	raiseFrom := method(originalCall, error, nestedException,
		coro := Scheduler currentCoroutine
		coro raiseException(self clone setError(error) setCoroutine(coro) setNestedException(nestedException) setOriginalCall(originalCall))
	)

	catch := method(exceptionProto,
		//doc Exception catch(exceptionProto) Catch an exception with the specified exception prototype.
		if(self isKindOf(exceptionProto) not, return self)
		// relayStopStatus passes a return, break or continue in the handler
		// on to the method or loop that called catch.
		r := call relayStopStatus(call evalArgAt(1))
		if(call stopStatus isReturn, return getSlot("r"))
		nil
	)

	pass := method(
		//doc Exception pass Pass the exception up the stack.
		Scheduler currentCoroutine raiseException(self)
	)

	backTraceString := method(
		/*doc Exception backTraceString
		Returns what showStack prints for this exception: its type and
		error, then the calls that led to it, innermost first. It describes
		this exception whatever its coroutine has raised since, which
		<tt>coroutine backTraceString</tt> does not.
		*/
		buf := Sequence clone
		buf appendSeq("\n  ", self type, ": ", self error, "\n")
		traceLines := self stackTraceLines
		buf appendSeq("  ---------\n")
		if(traceLines size > 0,
			traceLines foreach(line, buf appendSeq("  ", line, "\n"))
			buf appendSeq("\n")
		,
			if(self caughtMessage,
				m := self caughtMessage
				buf appendSeq("  message '" .. m name .. "' in '" .. m label .. "' on line " .. m lineNumber .. "\n")
				buf appendSeq("\n")
			,
				buf appendSeq("  nothing on stack\n")
			)
		)
		buf
	)

	showStack := method(
		//doc Exception showStack Print the exception and related stack.
		coroutine showStack
		if(nestedException,
				writeln("Nested Exception: '", nestedException,  "'")
				nestedException showStack
		)
	)

	_findHandler := method(
		/*doc Exception _findHandler
		Walks handler stacks from the current coroutine up through the parentCoroutine chain.
		Returns the first matching handler block for this exception type, or nil.
		*/
		coro := Scheduler currentCoroutine
		while(coro isNil not,
			if(coro handlerStack isNil not,
				coro handlerStack reverseForeach(entry,
					if(self isKindOf(entry at(0)),
						return entry at(1)
					)
				)
			)
			coro = coro parentCoroutine
		)
		nil
	)

	_Resumption := Object clone do(
		//doc Exception _Resumption A simple object whose invoke(v) returns v.
		// Passed to handlers as the resume argument for API compatibility.
		invoke := method(v, getSlot("v"))
	)

	signal := method(error, nestedException,
		/*doc Exception signal(error, optionalNestedException)
		Raises a resumable exception. If a matching handler is installed via withHandler,
		the handler is called with (exception, resume). The handler can resume
		execution at the signal site by calling resume invoke(value), or simply returning
		a value (which auto-resumes). If no handler is found, falls back to non-resumable raise.
		*/
		coro := Scheduler currentCoroutine
		exception := self clone setError(error) setCoroutine(coro) setNestedException(nestedException)
		handler := exception _findHandler
		if(handler isNil,
			coro raiseException(exception)
			return
		)
		handler call(exception, _Resumption)
	)
)

System userInterruptHandler := method(
	writeln("\nStack trace:\n")
	Scheduler currentCoroutine showStack
	exit
)

// Coroutines switch only where code waits or yields, and the methods
// below count on it: each changes the run queue or the timers in several
// steps, or looks at them and then pauses. A host that runs Io in time
// slices can park a coroutine anywhere else, but not partway through one
// of these (see Block setNoSlice). Cut there, a wait whose timer went off
// before it paused would sleep for good, and two coroutines' waits would
// each find the timer list changed under them.
list("addTimerAt", "addTimer", "removeTimerFor", "wakeExpiredTimers", "idleUntilNextTimer") foreach(name,
	Scheduler getSlot(name) setNoSlice(true)
)
list("yield", "pause", "resumeLater", "endWaitWith", "raiseWaitException", "waitEnded") foreach(name,
	Coroutine getSlot(name) setNoSlice(true)
)
list("wait", "coroDo") foreach(name,
	Object getSlot(name) setNoSlice(true)
)
