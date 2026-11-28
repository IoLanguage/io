"""Call the Io VM from Python.

A thin wrapper over io_embed.wasm, the Io VM built as a WebAssembly
component (see ../README.md), using the wasmtime package:

    pip install wasmtime

    from iolang import Io
    io = Io("io_embed.wasm")
    io.eval("1 + 1")                        # 2.0
    io.lobby.set("name", "Rex")
    io.eval('name .. " says woof"')         # 'Rex says woof'
    dog = io.eval("Object clone do(speak := method(n, n .. \\"!\\"))")
    dog.perform("speak", "woof")            # 'woof!'

Io values come back as Python values: nil is None, a Number is a float,
text is a str, other bytes are bytes, a BigInt is an int, a Vector is an
array.array. Anything else (Lists and Maps included) is an IoObject, a
handle you can send messages to. An Io exception is raised as IoError.

A handle keeps its Io object alive. It is released when Python collects the
IoObject, or at once with drop().
"""

import array

from wasmtime import Engine, Store, WasiConfig
from wasmtime.component import Component, Linker, Record, ResourceAny, Variant

INTERFACE = "iolanguage:io/vm@0.1.0"

# WIT item-type <-> array.array typecode, by item size and kind
_ITEMS = {
    "uint8": ("u", 1), "uint16": ("u", 2), "uint32": ("u", 4),
    "int8": ("i", 1), "int16": ("i", 2), "int32": ("i", 4),
    "float32": ("f", 4), "float64": ("f", 8),
}
_TYPECODES = {}
for _code in "BHILbhilfd":
    _kind = "f" if _code in "fd" else ("u" if _code.isupper() else "i")
    _TYPECODES.setdefault((_kind, array.array(_code).itemsize), _code)


class IoError(Exception):
    """An Io exception, or a call the VM could not carry out."""

    def __init__(self, message, stack=""):
        super().__init__(message)
        self.stack = stack


class IoObject:
    """A handle to an Io object. It keeps the object alive until it is
    dropped or Python collects it."""

    def __init__(self, io, resource):
        self._io = io
        self._resource = resource

    def __del__(self):
        # Queued for the next call, not dropped here: Python can collect an
        # object at any point, including partway through a call into the VM.
        try:
            if self._resource is not None:
                self._io._released.append(self._resource)
        except Exception:
            pass   # the interpreter is shutting down

    def perform(self, name, *args):
        """Send a message: `obj name(args...)`. To run a block, perform "call"."""
        io = self._io
        return io._result(io._call("[method]object.perform", self._resource, name, [io._arg(a) for a in args]))

    def get(self, name):
        """The value of a slot, without activating it. None if there is none."""
        return self._io._value(self._io._call("[method]object.get-slot", self._resource, name))

    def set(self, name, value):
        """Set a slot on this object."""
        io = self._io
        io._result(io._call("[method]object.set-slot", self._resource, name, io._arg(value)))

    def is_same(self, other):
        """Whether both handles refer to the same Io object."""
        return self._io._call("[method]object.is-same", self._resource, other._resource)

    def drop(self):
        """Release the handle, so Io can collect the object."""
        if self._resource is not None:
            self._resource.drop(self._io._store)
            self._resource = None


class Io:
    """One Io VM. State persists between calls."""

    def __init__(self, wasm_path, inherit_stdio=True):
        engine = Engine()
        self._store = Store(engine)
        wasi = WasiConfig()   # no directories, no network: Io is confined
        if inherit_stdio:
            wasi.inherit_stdout()
            wasi.inherit_stderr()
        self._store.set_wasi(wasi)
        linker = Linker(engine)
        linker.add_wasip2()
        self._instance = linker.instantiate(self._store, Component.from_file(engine, wasm_path))
        self._interface = self._instance.get_export_index(self._store, INTERFACE)
        if self._interface is None:
            raise IoError(f"{wasm_path} does not export {INTERFACE}")
        self._funcs = {}
        self._released = []   # handles of collected IoObjects, dropped on the next call
        self.lobby = IoObject(self, self._call("lobby"))

    def eval(self, code):
        """Evaluate Io source in the Lobby; returns the last expression's value."""
        return self._result(self._call("eval", code))

    # --- internals ---

    def _call(self, name, *args):
        while self._released:
            self._released.pop().drop(self._store)
        func = self._funcs.get(name)
        if func is None:
            index = self._instance.get_export_index(self._store, name, self._interface)
            func = self._funcs[name] = self._instance.get_func(self._store, index)
        result = func(self._store, *args)
        func.post_return(self._store)
        return result

    def _result(self, result):
        # result<value, error>: the error arrives as a record
        if isinstance(result, Record):
            raise IoError(result.message, result.stack)
        return self._value(result)

    def _value(self, v):
        if v is None:
            return None
        tag, payload = v.tag, v.payload
        if tag == "nil":
            return None
        if tag == "big-int":
            return int(payload)
        if tag == "numbers":
            kind, size = _ITEMS[payload.items]
            return array.array(_TYPECODES[(kind, size)], payload.data)
        if tag == "obj":
            return IoObject(self, payload)
        return payload   # boolean, number, text, bytes

    def _arg(self, v):
        if v is None:
            return Variant("nil")
        if isinstance(v, bool):
            return Variant("boolean", v)
        if isinstance(v, int):
            # Io Numbers are doubles; larger integers go as BigInts
            return Variant("number", float(v)) if abs(v) <= 2**53 else Variant("big-int", str(v))
        if isinstance(v, float):
            return Variant("number", v)
        if isinstance(v, str):
            return Variant("text", v)
        if isinstance(v, (bytes, bytearray)):
            return Variant("bytes", bytes(v))
        if isinstance(v, array.array):
            kind = "f" if v.typecode in "fd" else ("u" if v.typecode.isupper() else "i")
            for name, item in _ITEMS.items():
                if item == (kind, v.itemsize):
                    record = Record()
                    record.items = name
                    record.data = v.tobytes()
                    return Variant("numbers", record)
            raise TypeError(f"no Io Vector item type for array typecode {v.typecode!r}")
        if isinstance(v, IoObject):
            return Variant("obj", v._resource)
        if isinstance(v, ResourceAny):
            return Variant("obj", v)
        raise TypeError(f"cannot pass a {type(v).__name__} to Io")
