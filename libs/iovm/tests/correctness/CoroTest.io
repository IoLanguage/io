CoroTest := UnitTest clone do(
    testRecentInChain := method(
        o := Object clone
        o s := Sequence clone
        o l := method(
            j := 1
            loop(
                s appendSeq("a", j asString, ".")
                if(j%2==0, pause)
                j = j + 1
            )
        )

        run := method(
            o @@l

            for(i,1,4,
                yield
                o s appendSeq("b", i asString, ".")
                if(i==2, o actorCoroutine recentInChain resumeLater)
            )
        )

        run
        assertEquals("a1.a2.b1.b2.a3.a4.b3.b4.", o s asString)
    )

    // A call chain deeper than one coroutine stack holds carries on in a
    // fresh coroutine. This crashed where the stack space check was wrong.
    testDeepRecursion := method(
        o := Object clone
        o depth := method(n, if(n == 0, 0, 1 + depth(n - 1)))
        assertEquals(20000, o depth(20000))

        o result := nil
        o run := method(result = depth(20000))
        o @@run
        yield
        assertEquals(20000, o result)
    )

    // An exception raised that deep still reaches the try around the call
    testExceptionFromDeepRecursion := method(
        o := Object clone
        o fail := method(n, if(n == 0, Exception raise("deep"), fail(n - 1)))
        e := try(o fail(20000))
        assertEquals("deep", e error)
    )

    // Numbers a coroutine holds across a yield are still its own afterwards.
    // The loop counters and sums here are doubles the compiler may keep in
    // registers, which a coroutine switch has to save and restore.
    testNumbersSurviveSwitch := method(
        o := Object clone
        o results := List clone
        o sum := method(start,
            total := 0
            for(i, start, start + 9, total = total + i * 0.5; yield)
            results append(total)
        )
        o clone @@sum(0)
        o clone @@sum(100)
        o clone @@sum(1000)
        40 repeat(yield)
        assertEquals(list(22.5, 522.5, 5022.5), o results sort)
    )
)
