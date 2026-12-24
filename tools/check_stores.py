#!/usr/bin/env python3
"""Find stores of object references that skip the collector.

The collector marks incrementally, so storing a reference into an object
it has already traversed must tell it (the write barrier). In C that
means IOSET(holder, field, value) or IOREF(holder, value); see
libs/iovm/source/IoObject.h. This script reads the data structs of the
VM's object types, finds their fields that hold Io objects, and reports
every plain assignment to one of those fields that does not go through
IOSET or IOREF.

A store that is safe for another reason says so in a comment beginning
"no barrier:" and giving the reason, on the same line or on a line of
its own, which then covers the lines after it up to a blank line.
Stores of NULL, and stores into frames (fd->, FRAME_DATA(...)), which
the collector rescans, are not reported.

Usage: tools/check_stores.py   (exit status 1 if anything is reported)
"""

import glob
import re
import sys

SOURCES = ["libs/iovm/source", "browser"]
SKIP_FILES = {"IoState_iterative_fast.c"}

OBJECT_TYPES = (r"(?:IoObject|IoSymbol|IoMessage|IoSeq|IoList|IoCall|IoBlock|"
                r"IoCoroutine|IoEvalFrame|IoMap|IoNumber|IoContinuation|"
                r"IoCFunction|IoDate|IoFile|IoDirectory|IoWeakLink)")

# Structs that are not the data of a collector object
NOT_OBJECT_DATA = {"IoState", "IoEvalFrameData", "IoTag", "IoToken",
                   "IoLexer", "IoStateLevels", "Levels",
                   # IoList.c: sorting, on the C stack
                   "SortContext", "MSortContext", "KeyedItem"}

FRAME_HOLDER = re.compile(r"(\bfd|Fd|FRAME_DATA\([^)]*\)|\bframeData)\s*->")


def object_fields():
    fields = set()
    for d in SOURCES:
        for path in glob.glob(d + "/*.h") + glob.glob(d + "/*.c"):
            text = open(path).read()
            for m in re.finditer(r"typedef struct\s*\w*\s*\{(.*?)\}\s*(\w+)\s*;",
                                 text, re.S):
                body, name = m.group(1), m.group(2)
                if name in NOT_OBJECT_DATA:
                    continue
                for f in re.finditer(OBJECT_TYPES + r"\s*\*\s*(\w+)\s*;", body):
                    fields.add(f.group(1))
    return fields


def main():
    fields = object_fields()
    store = re.compile(r"(->|\.)\s*(\w+)\s*=(?!=)\s*([^;]*);")
    found = 0
    for d in SOURCES:
        for path in sorted(glob.glob(d + "/*.c")):
            if path.split("/")[-1] in SKIP_FILES:
                continue
            lines = open(path).read().split("\n")
            covered = False
            for i, line in enumerate(lines):
                if not line.strip():
                    covered = False
                if line.strip().startswith("//") and "no barrier:" in line:
                    covered = True
                code = line.split("//")[0]
                for m in store.finditer(code):
                    field, rhs = m.group(2), m.group(3).strip()
                    if field not in fields:
                        continue
                    if rhs in ("NULL", "0", "(void *)0"):
                        continue
                    if "IOSET(" in code or "IOREF(" in code:
                        continue
                    if FRAME_HOLDER.search(code[:m.start() + 2]):
                        continue
                    if covered or "no barrier:" in line:
                        continue
                    print(f"{path}:{i + 1}: {line.strip()}")
                    found += 1
    if found:
        print(f"\n{found} store(s) of an object reference without IOSET or "
              "IOREF. Use IOSET(holder, field, value), or say why none is "
              "needed in a comment starting \"no barrier:\".")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
