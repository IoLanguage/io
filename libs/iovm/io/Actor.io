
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
		// What the proxy does with a message: wait for the result, which
		// the proxy becomes, and send the message to it. Only this
		// message: the evaluator continues with the rest of the chain
		// itself, so passing the whole chain would run it twice.
		//
		// If the message failed, waitOnResult raises here: there is no
		// result to become, so the proxy stays a proxy and raises each
		// time it is touched.
		//
		// A block, which reaches the Future through its scope, and not a
		// method, which would reach it through the proxy: under a host
		// that runs coroutines in time slices, the proxy can become the
		// result after this was chosen to answer the message and before
		// its first step, and the result has no _future.
		p forward := block(
			r := future waitOnResult
			getSlot("r") doMessage(call message clone setNext(nil), call sender)
		) setIsActivatable(true)
		p _become := self getSlot("become")
		//p xyz := method(_future writeln("XYZ!"))
		p type := "FutureProxy"
		p removeAllProtos
		p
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
		// (waitingCoros is made by the first coroutine that waits)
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
		if(self getSlot("timeoutCoro"), self stopTimeout)
		if(waitingCoros,
			waitingCoros foreach(resumeLater)
			waitingCoros removeAll
		)
		self
	)

	/*doc Future Cancelled
	The exception a cancelled Future fails with, and that is raised in
	the code of its message where that code waits. A clone of Exception.
	*/
	Cancelled := Exception clone

	/*doc Future Timeout
	The exception for a Future that was cancelled because its time ran
	out (see timeout). A clone of Future Cancelled, so code that catches
	a cancel catches a timeout too.
	*/
	Timeout := Cancelled clone

	//doc Future cancelledWith The exception the receiver was cancelled with while its message was running, until the message has ended; or nil.
	cancelledWith := nil

	/*doc Future cancel
	Cancels the receiver's message, and only that: the actor, the rest
	of its queue and other Futures are left alone. Returns self. Does
	nothing if the receiver is settled or already cancelled.
	<br/>
	If the message has not started, it is taken off the actor's queue
	and never runs. The receiver fails at once with a Future Cancelled.
	<br/>
	If it is running, a Future Cancelled is raised in its code at the
	point where that code waits (see Coroutine endWaitWith), or where it
	next waits, so its own handlers run. The receiver fails when the
	message has ended, and fails with the Future Cancelled whatever the
	message then did: caught the exception and returned, raised another,
	or never waited again and ran to its end. The actor then takes its
	next message.
	<br/>
	Whatever is waiting on the result has the Future Cancelled raised
	where it waits, as for any failed message.
	*/
	cancel := method(
		self cancelWith(Cancelled clone setError(cancelDescription))
	)

	/*doc Future cancelWith(anException)
	What cancel does, with anException in place of a new Future
	Cancelled. Returns self.
	*/
	cancelWith := method(e,
		if(isReady or(self getSlot("cancelledWith")), return self)
		actor := self getSlot("runTarget")
		coro := nil
		if(getSlot("actor") isNil not and(getSlot("actor") hasLocalSlot("actorCoroutine")),
			coro = getSlot("actor") getSlot("actorCoroutine")
		)
		if(coro and(coro isFinished not) and(coro getSlot("actorFuture") isIdenticalTo(self)),
			// Its message is running. actorProcessQueue settles the
			// receiver when the message has ended.
			self cancelledWith := e
			coro endWaitWith(e)
		,
			if(getSlot("actor") isNil not and(getSlot("actor") hasLocalSlot("actorQueue")),
				getSlot("actor") getSlot("actorQueue") remove(self)
			)
			self setError(e)
		)
		self
	)

	cancelDescription := method(
		"Future cancelled: " .. messageDescription .. " was cancelled before it finished."
	)

	// The receiver's message, for an error text
	messageDescription := method(
		if(runMessage, "'" .. runMessage name .. "'", "the Future")
	)

	//doc Future timeoutCoro The coroutine that will cancel the receiver when its time runs out (see timeout), or nil.
	timeoutCoro := nil

	/*doc Future timeout(seconds)
	Cancels the receiver, as cancel does, if it has not settled when
	that many seconds have passed from now. It then fails with a Future
	Timeout, which is a Future Cancelled. Sent again, it replaces the
	time set before. Returns self.
	<br/>
	The time counts from this message, whether or not the receiver's
	message has started: it covers the wait in the actor's queue.
	*/
	timeout := method(seconds,
		self stopTimeout
		if(isReady, return self)
		self timeoutSeconds := seconds
		self timeoutCoro := self coroDoLater(timeoutRun)
		self
	)

	// The code of timeoutCoro
	timeoutRun := method(
		me := Coroutine currentCoroutine
		// stopTimeout before this coroutine first ran
		if(self getSlot("timeoutCoro") isIdenticalTo(me) not, return)
		wait(timeoutSeconds)
		if(self getSlot("timeoutCoro") isIdenticalTo(me) not, return)
		self timeoutCoro := nil
		// (Future Timeout, in full: a host's own kind of Future borrows
		// this method, and has no Timeout slot)
		self cancelWith(Future Timeout clone setError(timeoutDescription))
	)

	/*doc Future stopTimeout
	Takes back the time set with timeout. Sent when the receiver
	settles. Returns self.
	*/
	stopTimeout := method(
		c := self getSlot("timeoutCoro")
		if(c,
			self timeoutCoro := nil
			// It is on its timer, or has not run yet. Either way it is
			// dropped where it stands; left alone, its timer would keep
			// the program from ending until the time was up.
			Scheduler removeTimerFor(c)
			Coroutine yieldingCoros remove(c)
		)
		self
	)

	timeoutDescription := method(
		"Future timeout: " .. messageDescription .. " did not finish within " .. timeoutSeconds .. " seconds."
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
		// Nothing waits for a coroutine that is not an actor's and that
		// no try is waiting for. This is the common case (a script, an
		// eval, a coroutine started with coroDoLater), and it need not
		// build the list.
		if(coro getSlot("tryCaller") isNil and(coro hasLocalSlot("actorFuture") not), return false)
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
				// Cancelled while it ran. It fails with the cancel
				// whatever it did then. If its code never came to the
				// exception, that is still set to be raised in this
				// coroutine, at the next message's first wait: take it
				// back.
				c := future getSlot("cancelledWith")
				if(c,
					if(coro getSlot("waitException") isIdenticalTo(c), coro setSlot("waitException", nil))
					e = c
				)
				if(e, future setError(e), future setResult(getSlot("r")))
				if(e, self actorReport(e, future))
				actorQueue removeFirst
				coro setSlot("actorFuture", nil)
				if(actorQueue first, yield)
			)

			self actorWaitForMessage
		)
	)

	// Pauses the actor's coroutine if its queue is empty. One method, and
	// marked (see the end of this file): actorRun wakes the coroutine only
	// when it finds the queue empty, so a message that arrived between the
	// look and the pause would sit in the queue with the actor asleep.
	actorWaitForMessage := method(
		if(actorQueue first isNil, Coroutine currentCoroutine pause)
		self
	)

	// Puts aFuture on the queue and makes sure the actor's coroutine will
	// run. One method, and marked, for the same reason: woken before the
	// message is on the queue, the coroutine would find nothing and pause.
	actorEnqueue := method(future,
		self actorRun
		self actorQueue append(future)
		future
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
		failed := self actorTakeOver(e, future)
		if(failed, self actorReport(e, future), e showStack)
		self
	)

	// The bookkeeping of actorFailed: settles the message in hand and
	// hands the queue to a new coroutine. One method, and marked. Answers
	// whether aFuture was failed here.
	actorTakeOver := method(e, future,
		failed := false
		if(future,
			if(actorQueue first == future, actorQueue removeFirst)
			if(future isReady not, future setError(e); failed = true)
		)
		if(self getSlot("actorCoroutine") == Coroutine currentCoroutine,
			if(actorQueue isEmpty, self removeSlot("actorCoroutine"), self actorStart)
		)
		failed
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
		// Whoever cancelled a message holds its Future, and has its answer
		if(e isKindOf(Future Cancelled), return self)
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
		self actorEnqueue(self actorFutureFor(m, sender))
	)

	// The Future for aMessage, not yet on the queue. Evaluates the
	// message's arguments, unless the target reads them as code.
	actorFutureFor := method(m, sender,
		f := Future clone
		f setSlot("runTarget", self)
		self futureSetMessage(f, m, sender)
	)

	// actorSend, answering the FutureProxy. The proxy is made before the
	// message goes on the queue: from then on the actor can run it, and a
	// result that arrives before there is a proxy has nothing to become.
	actorSendForProxy := method(m, sender,
		f := self actorFutureFor(m, sender)
		p := f futureProxy
		self actorEnqueue(f)
		p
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
		self actorSendForProxy(call argAt(0), call sender)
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
		self actorSendForProxy(call argAt(0), call sender)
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

// As at the end of Exception.io: a host's time slice does not end partway
// through these (see Block setNoSlice). Each looks at a Future or an actor
// queue and then acts on what it saw, most often by pausing, and nothing
// else may run in between. None of them runs the code of a message.
list("setResult", "setError", "wakeWaiters", "waitOnResult", "stopWaiting", "cancelWith", "timeout", "stopTimeout") foreach(name,
	Future getSlot(name) setNoSlice(true)
)
list("actorRun", "actorStart", "actorEnqueue", "actorWaitForMessage", "actorTakeOver") foreach(name,
	Object getSlot(name) setNoSlice(true)
)
