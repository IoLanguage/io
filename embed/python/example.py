"""Io from Python: an example that also checks itself.

    pip install wasmtime
    python3 embed/python/example.py build/bin/io_embed.wasm
"""

import array
import sys

from iolang import Io, IoError

io = Io(sys.argv[1] if len(sys.argv) > 1 else "io_embed.wasm")

# Evaluate code; state persists between calls
assert io.eval("1 + 1") == 2
io.eval("Dog := Object clone do(name ::= nil; speak := method(name .. \" says woof\"))")

# Objects come back as handles you can send messages to
dog = io.eval("Dog clone")
dog.perform("setName", "Rex")               # returns the dog: a second handle, released when collected
assert dog.perform("speak") == "Rex says woof"

# Slots, in both directions
io.lobby.set("pet", dog)                    # the handle is borrowed: dog still works
assert io.eval("pet name") == "Rex"
assert io.lobby.get("pet").is_same(dog)

# Lists and Maps are handles too
numbers = io.eval("list(10, 20, 30)")
assert numbers.perform("size") == 3
assert numbers.perform("at", 1) == 20
assert io.eval("block(x, x * 2)").perform("call", 21) == 42   # run a block with "call"

# Data is copied: text, bytes, big integers, Vectors
assert io.eval('"héllo" asMutable appendSeq("!")') == "héllo!"
io.lobby.set("big", 2**100)
assert io.eval("big type") == "BigInt" and io.eval("big * big") == 2**200
io.lobby.set("samples", array.array("d", [1.5, 2.5]))
assert io.eval("samples sum") == 4
assert io.eval("samples") == array.array("d", [1.5, 2.5])
io.lobby.set("raw", b"\xff\x00A")
assert io.lobby.get("raw") == b"\xff\x00A"

# A handle keeps its Io object alive until Python collects it or you drop it
temp = io.eval("Object clone")
del temp
io.eval("nil")                              # collected handles are released on the next call
assert not io._released
io.eval("Object clone").drop()              # or release one at once

# An Io exception is a Python exception, with the Io backtrace
try:
    io.eval("1 foo")
    raise AssertionError("expected an IoError")
except IoError as e:
    assert "does not respond to 'foo'" in str(e) and "foo" in e.stack

# System exit ends the VM, not this process
try:
    io.eval("System exit(3)")
    raise AssertionError("expected an IoError")
except IoError as e:
    assert "exited" in str(e)

print("Io from Python: ok")
