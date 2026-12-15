---
heroImage: ../images/Concurrency.png
nextSectionLink: true
---

# Concurrency

Coroutines, actors, futures, and Io's concurrency model.

## Coroutines

Io uses coroutines (user level cooperative threads), instead of preemptive OS level threads to implement concurrency. This avoids the substantial costs (memory, system calls, locking, caching issues, etc) associated with native threads and allows Io to support a very high level of concurrency with thousands of active threads.

Under the stackless evaluator, a coroutine is simply a chain of heap-allocated evaluation frames. Switching coroutines is a matter of changing which frame chain the eval loop is walking — there is no platform-specific assembly, no `setjmp`/`longjmp`, and no `ucontext` or fibers. The same C code works on every host, including WebAssembly, which hides the native call stack entirely.


### Scheduler

The Scheduler object is responsible for resuming coroutines that are yielding. The current scheduling system uses a simple first-in-first-out policy with no priorities.





## Actors

An actor is an object with its own thread (in our case, its own coroutine) which it uses to process its queue of asynchronous messages. Any object in Io can be sent an asynchronous message by placing using the asyncSend() or futureSend() messages. Examples:

Synchronous:

```io
result := self foo
```


Asynchronous, immediately returns a Future:


```io
futureResult := self futureSend(foo)
```


Asynchronous, immediately returns nil:


```io
self asyncSend(foo)
```


When an object receives an asynchronous message it puts the message in its queue and, if it doesn't already have one, starts a coroutine to process the messages in its queue. Queued messages are processed sequentially in a first-in-first-out order. Control can be yielded to other coroutines by calling "yield".

Example:

```io
obj1 := Object clone
obj1 test := method(for(n, 1, 3, n print; yield))
obj2 := obj1 clone
obj1 asyncSend(test); obj2 asyncSend(test)
while(Scheduler yieldingCoros size > 1, yield)
```


This would print "112233".

Here's a more real world example:

```io
HttpServer handleRequest := method(aSocket,
HttpRequestHandler clone asyncSend(
handleRequest(aSocket)
)
)
```



## Futures

Io's futures are transparent. That is, when the result is ready, they become the result. If a message is sent to a future (besides the two methods it implements), it waits until it turns into the result before processing the message. Transparent futures are powerful because they allow programs to minimize blocking while also freeing the programmer from managing the fine details of synchronization.


### Exceptions in Futures

If the message raises an exception, the future has no result to become. The exception is raised instead in the coroutine that uses the future, at the point where it would have waited, so `try` works around the use of a future as it does around an ordinary send:

```
f := obj futureSend(mightFail)
e := try(f doSomething)
```

The future raises the same exception each time it is used. Nothing can wait for a message sent with `asyncSend`, so its exception is passed to the object's `handleActorException` method, which prints it by default.

### Auto Deadlock Detection

An advantage of using futures is that when a future requires a wait, it will check to see if pausing to wait for the result would cause a deadlock and if so, avoid the deadlock and raise an exception, a `Future Deadlock`. It performs this check by traversing the list of connected futures.


### Cancelling and Timeouts

A future can be cancelled by whoever holds it. A future passes every message it is sent on to its result, so the future itself is reached through `_future`:

```
f := server futureSend(fetch(url))
f _future cancel
```

Cancelling ends that one message and nothing else. If the actor has not started it, it is taken off the queue and never runs. If it is running, a `Future Cancelled` exception is raised in its code at the point where that code is waiting, so the code can clean up with `try`. Either way the future fails with the `Future Cancelled`, which is raised in whatever uses the future, and the actor goes on to its next message. Code that never waits is not interrupted: it runs to its end, and its result is dropped.

A timeout is a cancel made by a timer:

```
f := server futureSend(fetch(url))
f _future timeout(5)
e := try(page := f size)
e catch(Future Timeout, writeln("gave up after 5 seconds"))
```

The exception is a `Future Timeout`, which is a kind of `Future Cancelled`. The time is in seconds and counts from the `timeout` message, so it includes any wait in the actor's queue.

### Futures and the Command Line Interface

The command line will attempt to print the result of expressions evaluated in it, so if the result is a Future, it will attempt to print it and this will wait on the result of Future. Example:

```io
Io> q := method(wait(1))
Io> futureSend(q)
[1-second delay]
==> nil
```


To avoid this, just make sure the Future isn't the result. Example:

```io
Io> futureSend(q); nil
[no delay]
==> nil
```


### Yield

An object will automatically yield between processing each of its asynchronous messages. The yield method only needs to be called if a yield is required during an asynchronous message execution.


### Pause and Resume

It's also possible to pause and resume an object. See the concurrency methods of the Object primitive for details and related methods.




## Continuations

Because evaluation state lives in heap-allocated frames rather than on the C stack, the VM can support first-class continuations. `callcc` copies the current computation — its frame chain and local state — into a first-class object that can be stored, invoked later, or copied to be invoked more than once.

The same property is what makes resumable exceptions possible: a handler installed with `withHandler` can supply a value at the point of a `signal`, and the computation carries on from there rather than unwinding. See Resumable Exceptions under Control Flow.

`callcc` is left out of the default build, because a continuation invoked late can jump back past cleanup code and leave exception handlers in a wrong state. Building the VM with `-DIO_CALLCC` adds it.
