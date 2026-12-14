
Notifier := Object clone do(
	addListener := method(listener,
		if(self getSlot("listeners") == nil, self listeners := List clone)
		listeners append(listener);
		self
	)

	removeListener := method(obj,
		if(?listeners, listeners remove(obj))
	)

	notifyListeners := method(
		if(?listeners,
			listeners foreach(l,
				if(l hasSlot(call argAt(0) name),
					stopStatus(l doMessage(call argAt(0), call sender))
				)
			)
		)
	)
)

FutureProxy := Object clone do(
	with := method(future,
		p := self clone
		p _future := future
		p forward := self getSlot("_forward")
		p _become := self getSlot("become")
		//p xyz := method(_future writeln("XYZ!"))
		p type := "FutureProxy"
		p removeAllProtos
		p
	)

	_forward := method(
		//_future writeln("FutureProxy forward ", call message)
		// Raises here if the message failed: there is no result to become,
		// so the proxy stays a proxy and raises each time it is touched.
		_future waitOnResult
		// Send only this message. The evaluator continues with the rest
		// of the chain itself, so passing the whole chain would run it twice.
		self doMessage(call message clone setNext(nil), call sender)
	)
)

Future := Object clone do(
	//metadoc Future category Core
	/*metadoc Future description
	What an actor message will answer. <tt>futureSend</tt> makes one for
	the message it queues and returns a FutureProxy for it, which becomes
	the result. The Future itself holds the outcome: a result, or the
	exception that ended the message.
	*/
	newSlot("runTarget")
	newSlot("runMessage")
	newSlot("runLocals")
	newSlot("waitingCoros")

	//doc Future state Returns "pending", "resolved" or "rejected".
	state := "pending"

	//doc Future isReady Returns true once the message has finished, with a result or an error.
	isReady := method(state != "pending")

	//doc Future result Returns what the message answered, or nil if it has not finished or it failed.
	result := nil

	//doc Future error Returns the exception that ended the message, or nil.
	error := nil

	futureProxy := method(
		self waitingCoros := List clone
		self proxy := FutureProxy with(self)
		proxy
	)

	/*doc Future setResult(aValue)
	Settles the receiver with a result: its proxy becomes aValue and the
	coroutines waiting on it are put back on the run queue. Does nothing
	if the receiver is already settled. Returns self.
	*/
	setResult := method(r,
		if(isReady, return self)
		self setSlot("result", getSlot("r"))
		self state := "resolved"
		if(self hasLocalSlot("proxy"), proxy _become(getSlot("r")))
		//notifyListeners(futureReady(self))
		wakeWaiters
	)

	/*doc Future setError(anException)
	Settles the receiver as failed. The coroutines waiting on it are put
	back on the run queue, and each has anException raised where it
	waited, as does anything that waits later. Does nothing if the
	receiver is already settled. Returns self.
	*/
	setError := method(e,
		if(isReady, return self)
		self error := e
		self state := "rejected"
		wakeWaiters
	)

	wakeWaiters := method(
		if(waitingCoros,
			waitingCoros foreach(resumeLater)
			waitingCoros removeAll
		)
		self
	)

	/*doc Future waitOnResult
	Pauses the current coroutine until the receiver is settled. Returns
	the result, or raises the exception the message ended with.
	<br/>
	If the wait could never end (see wouldDeadlock), it raises a
	Future Deadlock exception in the current coroutine instead of
	pausing it. The receiver is left as it was: it is the wait that
	fails, not the message.
	*/
	waitOnResult := method(
		coro := Scheduler currentCoroutine
		// Something other than this Future can resume the coroutine,
		// so look again each time it runs
		while(isReady not,
			if(wouldDeadlock(coro), Deadlock raise(deadlockDescription))
			if(waitingCoros isNil, self waitingCoros := List clone)
			waitingCoros appendIfAbsent(coro)
			// An exception out of pause ends the coroutine, and
			// parkedCoros does not count one that has finished. A host
			// whose pause can refuse and leave the coroutine running
			// sends stopWaiting.
			coro setSlot("waitingFuture", self)
			coro pause
			coro setSlot("waitingFuture", nil)
		)
		if(error, error pass)
		self getSlot("result")
	)

	/*doc Future stopWaiting(aCoroutine)
	Takes back what waitOnResult recorded before it paused aCoroutine.
	For a host whose pause refuses to pause: the coroutine carries on,
	and must not be taken for one that is parked on the receiver.
	Returns self.
	*/
	stopWaiting := method(coro,
		if(waitingCoros, waitingCoros remove(coro))
		coro setSlot("waitingFuture", nil)
		self
	)

	/*doc Future wouldDeadlock(aCoroutine)
	Returns true if aCoroutine could never be woken once it was parked
	on the receiver.
	<br/>
	Only an actor's own coroutine settles the Futures in its queue. So
	while aCoroutine is parked, the Futures queued on its actor wait too
	(if it is an actor's coroutine, or was started by one with try), and
	so does each coroutine parked on one of those Futures, and the
	Futures queued on their actors, and so on. If the receiver is one of
	the Futures found that way, it waits for aCoroutine and aCoroutine
	would wait for it.
	<br/>
	Only waits on Futures are followed. A coroutine that waits some other
	way (on a timer, on something outside the VM, in a loop that yields)
	is not counted as waiting, so this never answers true for a wait
	that could end, and can answer false for one that could not.
	*/
	wouldDeadlock := method(coro,
		stuck := list(coro)
		i := 0
		while(i < stuck size,
			c := stuck at(i)
			i = i + 1
			// The coroutine that runs this one with try does nothing
			// until it ends. (parentCoroutine won't do here: a coroutine
			// first switched to from another's yield or pause has that
			// one as its parent, and that one is not waiting for it.)
			p := c getSlot("tryCaller")
			if(getSlot("p") and(stuck containsIdenticalTo(p) not), stuck append(p))
			futuresQueuedOn(c) foreach(f,
				if(f isReady not,
					if(f isIdenticalTo(self), return true)
					f parkedCoros foreach(w,
						if(stuck containsIdenticalTo(w) not, stuck append(w))
					)
				)
			)
		)
		false
	)

	// The Futures only aCoroutine can settle: the queue of the actor it is
	// the coroutine of. Empty for any other coroutine, and for one an
	// actor has replaced.
	futuresQueuedOn := method(coro,
		if(coro hasLocalSlot("actorFuture") not, return list())
		actor := coro getSlot("runTarget")
		if(getSlot("actor") hasLocalSlot("actorCoroutine") not, return list())
		if(getSlot("actor") getSlot("actorCoroutine") isIdenticalTo(coro) not, return list())
		getSlot("actor") getSlot("actorQueue")
	)

	// The coroutines parked on the receiver. waitingCoros can also hold one
	// that an exception took out of its wait, or that has been resumed
	// and has not run yet.
	parkedCoros := method(
		if(waitingCoros isNil, return list())
		waitingCoros select(w,
			w isFinished not and(w getSlot("waitingFuture") isIdenticalTo(self))
		)
	)

	/*doc Future Deadlock
	The exception waitOnResult raises for a wait that could never end.
	A clone of Exception, so that code can tell it from other failures:
	<pre>
	e := try(result := anActor futureSend(work) + 1)
	e catch(Future Deadlock, writeln("would have deadlocked")) pass
	</pre>
	*/
	Deadlock := Exception clone

	deadlockDescription := method(
		"Future deadlock: waiting for the result of '" .. runMessage name ..
			"' would never end. The actor that will run it can't get to it until this wait is over."
	)

	// Call sites that have been told `@` or `@@` is deprecated
	symbolWarnings := Map clone

	/*doc Future warnAboutSymbol(aMessage, word)
	Says, once for each place in the source, that the <tt>@</tt> or
	<tt>@@</tt> message aMessage should be written with word
	(<tt>futureSend</tt> or <tt>asyncSend</tt>).
	*/
	warnAboutSymbol := method(m, word,
		site := m label .. ":" .. m lineNumber .. ":" .. m name
		if(symbolWarnings hasKey(site), return self)
		symbolWarnings atPut(site, true)
		symbolWarning("Warning in " .. m label .. " line " .. m lineNumber ..
			": '" .. m name .. "' is deprecated and will stop being an operator in a later release. Write obj " ..
			word .. "(msg) in place of obj " .. m name .. "msg.")
		self
	)

	// handleException for an actor's coroutine (see Object actorStart):
	// self is the coroutine that has just been ended
	actorCoroutineEnded := method(e,
		self getSlot("runTarget") actorFailed(e, self actorFuture)
		nil
	)

	//doc Future symbolWarning(text) Writes a deprecation warning to standard error.
	symbolWarning := method(text, File standardError write(text, "\n"); self)
)

/*
Object do(
	actorIsRunning := method(
		//writeln("self hasLocalSlot(actorCoroutine) = ", self hasLocalSlot("actorCoroutine"))
		if(self hasLocalSlot("actorCoroutine"),
			writeln("actorQueue size = ", actorQueue size)
			writeln("Coroutine yieldingCoros contains(actorCoroutine) = ", Coroutine yieldingCoros contains(actorCoroutine))
			writeln("Coroutine currentCoroutine == actorCoroutine = ", Coroutine currentCoroutine == actorCoroutine)
		)

		self hasLocalSlot("actorCoroutine") and(actorQueue size > 0) and(
			Coroutine yieldingCoros contains(actorCoroutine) or(Coroutine currentCoroutine == actorCoroutine)
		)
	)
	actorIsPaused := method(self hasLocalSlot("actorCoroutine") and(actorQueue size > 0))
	actorPause := method(if(actorIsPaused, actorCoroutine pause))
	actorResume := method(if(actorIsPaused, actorCoroutine resumeLater))
)
*/

Object do(
	/*doc Object yield
	Yields to another coroutine. Does nothing if yieldingCoros queue is empty.
	<br/>
	See Coroutine documentation for more details.
	*/
	yield := method(Coroutine currentCoroutine yield)
	
	/*doc Object pause
	Removes current coroutine from the yieldingCoros queue and
	yields to another coro. Exits if no coros left.
	<br/>
	See Coroutine documentation for more details.
	*/
	pause := method(Coroutine currentCoroutine pause)

	//doc Object actorRun Starts actor mode if not started already. Basically, sets actorProcessQueue for later execution.
	actorRun := method(
		if(self hasLocalSlot("actorCoroutine") and(actorCoroutine isFinished not),
			if(actorQueue size == 0, self actorCoroutine resumeLater)
		,
			if(self hasLocalSlot("actorQueue") not, self actorQueue := List clone)
			self actorStart
		)
	)

	/*doc Object actorStart
	Gives the receiver a new actor coroutine, first on the run queue.
	Sent by actorRun, and when the coroutine before it has been ended.
	*/
	actorStart := method(
		// need to yield in coroDo to allow future to be added to queue
		//self actorCoroutine := self coroDo(yield; actorProcessQueue) // coroDo refs stack!
		self actorCoroutine := Coroutine clone //setStackSize(20000)
		actorCoroutine setSlot("runTarget", self)
		actorCoroutine setSlot("runLocals", self)
		actorCoroutine setSlot("runMessage", message(actorProcessQueue))
		actorCoroutine setSlot("actorFuture", nil)
		actorCoroutine setSlot("handleException", Future getSlot("actorCoroutineEnded"))
		Coroutine yieldingCoros atInsert(0, actorCoroutine)
		//Coroutine yieldingCoros append(actorCoroutine)
		self
	)

	//doc Object actorProcessQueue Processes each message in a queue, yielding between each message.

	actorProcessQueue := method(
		//writeln(self type, "_", self uniqueId, " actorProcessQueue")
		coro := Coroutine currentCoroutine

		loop(
			while(future := actorQueue first,
				// The message in hand, for actorFailed if this coroutine is
				// ended. It stays first in the queue until it is settled
				// and, if it failed, the handler has finished: actorRun
				// takes an empty queue to mean this coroutine is paused
				// below, and would wake it out of a handler that waits.
				coro setSlot("actorFuture", future)
				r := nil
				e := try(r := self actorPerform(future))
				if(e, future setError(e), future setResult(getSlot("r")))
				if(e, self actorReport(e, future))
				actorQueue removeFirst
				coro setSlot("actorFuture", nil)
				if(actorQueue first, yield)
			)

			coro pause
		)
	)

	// Runs a queued message. A method of its own, so that a return in code
	// the message carries ends here and not in actorProcessQueue.
	actorPerform := method(future,
		if(future runLocals,
			self doMessage(future runMessage, future runLocals)
		,
			self doMessage(future runMessage)
		)
	)

	// Sends handleActorException. If that raises, its exception is printed
	// and the actor coroutine carries on with the queue.
	actorReport := method(e, future,
		e2 := try(handleActorException(e, future))
		if(e2, e2 showStack)
		self
	)

	/*doc Object actorFailed(anException, aFuture)
	Sent when the receiver's actor coroutine has been ended by
	anException, which is something other than a queued message raising:
	a host that stops running code does this. aFuture is the message it
	had in hand, or nil. If that message was not yet settled it fails
	with the exception, and handleActorException is sent as for any
	failed message; otherwise the exception is printed. A new coroutine
	takes over the rest of the queue, so the receiver goes on answering
	messages.
	*/
	actorFailed := method(e, future,
		failed := false
		if(future,
			if(actorQueue first == future, actorQueue removeFirst)
			if(future isReady not, future setError(e); failed = true)
		)
		if(self getSlot("actorCoroutine") == Coroutine currentCoroutine,
			if(actorQueue isEmpty, self removeSlot("actorCoroutine"), self actorStart)
		)
		if(failed, self actorReport(e, future), e showStack)
		self
	)

	/*doc Object handleActorException(exception, aFuture)
	Sent to an actor when a message from its queue has raised. aFuture is
	the Future of that message, which already holds the exception: a
	coroutine waiting on the result has it raised where it waits.
	<br/>
	The default prints the stack when nothing can be waiting, which is a
	message sent with asyncSend, and does nothing for one sent with
	futureSend.
	*/
	handleActorException := method(e, future,
		if(future isNil or(future hasLocalSlot("proxy") not), e showStack)
	)
    
	/*doc Object futureArgsAreCode(aMessage)
	Returns true if the slot aMessage names on the receiver reads its
	arguments as code instead of values: a special form such as foreach, or
	a method that is passed more arguments than it names, such as
	select(x, x > 1).
	*/
	futureArgsAreCode := method(m,
		s := self getSlot(m name)
		if(getSlot("s") type == "Block", return(getSlot("s") argumentNames size < m argCount))
		if(getSlot("s") type == "CFunction", return(getSlot("s") isLazyArgs))
		false
	)

	/*doc Object futureSetMessage(aFuture, aMessage, sender)
	Stores the message a future will run. Arguments are normally evaluated
	now, in the sender. When the target reads its arguments as code (see
	futureArgsAreCode), the message is kept as written and run later with
	the sender as its context, so <tt>list futureSend(select(x, x > 1))</tt> works.
	*/
	futureSetMessage := method(f, m, sender,
		if(self futureArgsAreCode(m),
			f setSlot("runMessage", m clone setNext(nil))
			f setSlot("runLocals", sender)
		,
			f setSlot("runMessage", m asMessageWithEvaluatedArgs(sender))
		)
		f
	)

	/*doc Object actorSend(aMessage, sender)
	Queues aMessage for the receiver's actor coroutine and returns the
	Future for it. futureSend and asyncSend are written with this.
	*/
	actorSend := method(m, sender,
		f := Future clone
		f setSlot("runTarget", self)
		self futureSetMessage(f, m, sender)
		self actorRun
		self actorQueue append(f)
		f
	)

	/*doc Object futureSend(aMessage)
	Sends aMessage to the receiver asynchronously and returns a
	FutureProxy. The receiver runs it on its own coroutine, after the
	messages already in its queue.
	<br/>
	The caller's coroutine is paused when the proxy is first sent a
	message, until the result is ready; the proxy then becomes the result.
	If aMessage raises, the exception is raised in the caller at that
	point instead, and again each time the proxy is used.
	<br/>
	See IoGuide for more information.
	<br/>
	Usage: obj futureSend(someMethod(a, b, c))
	*/
	futureSend := method(
		self actorSend(call argAt(0), call sender) futureProxy
	)

	/*doc Object asyncSend(aMessage)
	Same as futureSend, but returns nil instead of a FutureProxy. Nothing
	can wait for the result, so if aMessage raises, the receiver's
	handleActorException prints the exception.
	*/
	asyncSend := method(
		self actorSend(call argAt(0), call sender)
		nil
	)

	/*doc Object @
	Deprecated: write <tt>obj futureSend(someMethod(a, b, c))</tt>. The
	operator form <tt>obj @someMethod(a, b, c)</tt> still works, and
	prints a warning once for each place it is used.
	*/
	setSlot("@", method(
		Future warnAboutSymbol(call message, "futureSend")
		self actorSend(call argAt(0), call sender) futureProxy
	))

	/*doc Object @@
	Deprecated: write <tt>obj asyncSend(someMethod(a, b, c))</tt>. The
	operator form <tt>obj @@someMethod(a, b, c)</tt> still works, and
	prints a warning once for each place it is used.
	*/
	setSlot("@@", method(
		Future warnAboutSymbol(call message, "asyncSend")
		self actorSend(call argAt(0), call sender)
		nil
	))
)
