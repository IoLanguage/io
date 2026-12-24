# Io Language — WASM build via wasi-sdk
#
# Usage:
#   make                Build io_static (WASM binary)
#   make test           Build test_iterative_eval
#   make check          Run tests with wasmtime
#   make clean          Remove build artifacts
#   make regenerate     Regenerate IoVMInit.c from .io files
#   make browser        Build browser/io_browser.wasm (reactor module)
#   make serve          Serve browser REPL on localhost:8000
#   make check-browser-node  Test the browser JS module in Node (no browser needed)
#   make npm-package    Stage the @iolanguage/io npm package in build/npm/
#   make check-npm-package  Pack, install and smoke-test the npm package
#   make component      Build io_component.wasm (WASI 0.2 component, wasm32-wasip2)
#   make check-sweep    Call every primitive with bad arguments
#   make check-component  Run the Io test suite against the component
#   make embed          Build io_embed.wasm (the VM as a component other languages call)
#   make check-embed    Test it from a guest component (needs wac)

# wasi-sdk: deps/wasi-sdk (untracked) if it is there, otherwise ~/wasi-sdk.
WASI_SDK    ?= $(if $(wildcard deps/wasi-sdk/bin/clang),deps/wasi-sdk,$(HOME)/wasi-sdk)
BUILD       := build
BINDIR      := $(BUILD)/bin
OBJDIR      := $(BUILD)/obj

# Host compiler (for io2c code generator)
HOST_CC     := cc

# WASM cross-compiler
CC          := $(WASI_SDK)/bin/clang
AR          := $(WASI_SDK)/bin/llvm-ar

# Link-time optimisation: the compiler inlines across files when linking.
# About 5% faster (bench/micro.io 1.81 -> 1.71 s); a one-file rebuild
# takes about 4 s instead of 0.3. `make LTO=` turns it off while
# iterating. Objects built one way can't be linked the other: after
# switching, rebuild with `make -B`.
LTO         ?= 1
LTO_FLAGS   := $(if $(LTO),-flto,)

CFLAGS      := --sysroot=$(WASI_SDK)/share/wasi-sysroot \
               -D__STDC_IEC_559__ \
               -D_WASI_EMULATED_PROCESS_CLOCKS -D_WASI_EMULATED_SIGNAL \
               -fno-exceptions -O2 $(LTO_FLAGS) \
               -msimd128 \
               -Werror=incompatible-pointer-types -Werror=int-conversion \
               -Werror=implicit-function-declaration -Werror=return-type \
               -Ilibs/basekit/source \
               -Ilibs/basekit/source/simd_cph/include \
               -Ilibs/garbagecollector/source \
               -Ilibs/iovm/source \
               -Ideps/parson \
               -Ideps/libtommath

LDFLAGS     := $(LTO_FLAGS) -O2 -lwasi-emulated-process-clocks -lwasi-emulated-signal -static

# --- Version ---
#
# `System version` (also `--version` and the REPL banner) is the release tag
# for a build made at one, and otherwise what `git describe` prints: the last
# tag, the number of commits since, the commit, and -dirty for a modified
# checkout. The release workflow passes IO_VERSION. With no git and no
# IO_VERSION, IoVersion.h's "unknown" is used.
#
# The value goes into a header that is rewritten only when it changes, so a
# new commit recompiles the one file that includes it.
IO_VERSION     ?= $(shell git describe --tags --always --dirty 2>/dev/null)
VERSION_HEADER := $(BUILD)/gen/IoVersionBuild.h
$(shell mkdir -p $(dir $(VERSION_HEADER)); \
	if [ -n '$(IO_VERSION)' ]; then printf '#define IO_VERSION_STRING "%s"\n' '$(IO_VERSION)'; \
	else printf '/* no version given */\n'; fi > $(VERSION_HEADER).new; \
	cmp -s $(VERSION_HEADER).new $(VERSION_HEADER) || cp $(VERSION_HEADER).new $(VERSION_HEADER))
CFLAGS      += -I$(BUILD)/gen

# Each compile also writes a .d file listing the headers it read, so editing
# a header rebuilds the objects that include it (see "Header dependencies").
DEPFLAGS    = -MMD -MP

# --- Sources ---

BASEKIT_SRCS := $(wildcard libs/basekit/source/*.c)
GC_SRCS      := $(wildcard libs/garbagecollector/source/*.c)
IOVM_SRCS    := $(wildcard libs/iovm/source/*.c)
PARSON_SRCS  := deps/parson/parson.c
TOMMATH_SRCS := $(wildcard deps/libtommath/*.c)

# Ensure IoVMInit.c is included even before first generation
IOVM_SRCS    := $(sort $(IOVM_SRCS) libs/iovm/source/IoVMInit.c)

ALL_SRCS     := $(BASEKIT_SRCS) $(GC_SRCS) $(IOVM_SRCS) $(PARSON_SRCS) $(TOMMATH_SRCS)
ALL_OBJS     := $(patsubst %.c,$(OBJDIR)/%.o,$(ALL_SRCS))

# .io standard library files (load order defined by _imports.json)
IO_IMPORTS  := libs/iovm/io/_imports.json
IO_SOURCES  := $(wildcard libs/iovm/io/*.io)

# --- Targets ---

.PHONY: all test check check-sweep check-collector check-variants check-leaks check-callcc clean regenerate browser serve check-browser check-browser-node npm-package check-npm-package component check-component embed check-embed check-embed-python embed-bindings

all: $(BINDIR)/io_static

test: $(BINDIR)/test_iterative_eval

check: $(BINDIR)/io_static $(BINDIR)/test_iterative_eval
	wasmtime $(BINDIR)/test_iterative_eval
	wasmtime --dir=. --dir=/tmp $(BINDIR)/io_static libs/iovm/tests/correctness/run.io
	@# An uncaught exception must make the process exit non-zero
	@wasmtime $(BINDIR)/io_static -e 'Exception raise("expected")' >/dev/null 2>&1; \
		status=$$?; if [ $$status -ne 1 ]; then \
		echo "FAIL: an uncaught exception exited with $$status, not 1"; exit 1; fi
	@# Running out of memory stops the VM with a message, before a failed
	@# allocation is used (in WebAssembly, writing through NULL corrupts
	@# memory instead of crashing)
	@wasmtime -W max-memory-size=67108864 $(BINDIR)/io_static -e 'l := list; loop(l append(Object clone))' \
		>$(BUILD)/oom.txt 2>&1; status=$$?; \
		if [ $$status -ne 134 ] || ! grep -q '^Io: out of memory' $(BUILD)/oom.txt; then \
		echo "FAIL: out of memory exited with $$status:"; head -5 $(BUILD)/oom.txt; exit 1; fi
	@$(MAKE) --no-print-directory check-collector
	@$(MAKE) --no-print-directory check-variants
	@$(MAKE) --no-print-directory check-leaks
	@$(MAKE) --no-print-directory check-callcc
	@# A call through a pointer to a function of another type traps in
	@# WebAssembly; with LTO the linker replaces such a call with a trap
	@# stub named ..._bitcast_invalid
	@if strings $(BINDIR)/io_static | grep -q 'bitcast_invalid'; then \
		echo "FAIL: a function is called through a pointer of another type:"; \
		strings $(BINDIR)/io_static | grep -o '[A-Za-z_0-9]*bitcast_invalid' | sort -u; exit 1; fi
	@wasmtime $(BINDIR)/io_static -e 'try(Exception raise("caught")); System exit(3)' >/dev/null 2>&1; \
		status=$$?; if [ $$status -ne 3 ]; then \
		echo "FAIL: System exit(3) exited with $$status"; exit 1; fi
	@echo "exit status checks OK"
	@# Closing or collecting a File for standard error must leave stderr open
	@wasmtime $(BINDIR)/io_static -e 'File standardError close; 3000 repeat(File standardError); Collector collect; File standardError write("still open\n")' 2>&1 >/dev/null | grep -q 'still open' || \
		{ echo "FAIL: standard error was closed"; exit 1; }
	@echo "standard error check OK"
	@# The REPL must show its prompt before it waits for input (#556)
	@(sleep 4 | wasmtime $(BINDIR)/io_static >build/repl_prompt.out 2>&1 &); sleep 2.5; \
		if ! grep -q 'Io> ' build/repl_prompt.out; then \
		echo "FAIL: the REPL printed no prompt before reading input"; exit 1; fi
	@echo "REPL prompt check OK"
	@# A script in a directory wasmtime wasn't given gets a hint about --dir (#572);
	@# a script that is simply missing from a visible directory doesn't
	@wasmtime $(BINDIR)/io_static libs/iovm/tests/correctness/run.io 2>&1 | grep -q -- '--dir=\. io_static.wasm libs/iovm/tests/correctness/run.io' || \
		{ echo "FAIL: no --dir hint for a script in a directory that wasn't granted"; exit 1; }
	@wasmtime --dir=. $(BINDIR)/io_static libs/iovm/tests/correctness/noSuchScript.io 2>&1 | grep -q -- '--dir=' && \
		{ echo "FAIL: --dir hint given for a missing script in a visible directory"; exit 1; } || true
	@echo "sandbox hint check OK"
	@# --version reports the version this build was given (#574)
	@if [ -n '$(IO_VERSION)' ]; then \
		wasmtime $(BINDIR)/io_static --version | grep -q -F -- 'v. $(IO_VERSION)' || \
		{ echo "FAIL: --version does not report $(IO_VERSION)"; exit 1; }; fi
	@echo "version check OK"
	@# An exception that ends a coroutine nothing is waiting on is printed,
	@# and the coroutine that started it carries on
	@out=$$(wasmtime $(BINDIR)/io_static -e 'coroDo(Exception raise("boom")); "carried on" println' 2>&1); \
		echo "$$out" | grep -q 'Exception: boom' && echo "$$out" | grep -q 'carried on' || \
		{ echo "FAIL: an exception that ended a coroutine was not printed"; echo "$$out"; exit 1; }
	@wasmtime $(BINDIR)/io_static -e 'try(Exception raise("boom")); "quiet" println' 2>&1 | grep -q 'Exception' && \
		{ echo "FAIL: try printed the exception it caught"; exit 1; } || true
	@echo "coroutine exception check OK"

# Calls every primitive with bad arguments; see the script. Its "." is a
# folder under build/ that it empties itself, since some primitives create
# files.
# The collector marks incrementally, so a store of an object reference
# must tell it (IOSET/IOREF). tools/check_stores.py finds stores in the C
# source that don't; then the Io suite runs in check mode, which reports
# any object the collector would have freed while still referred to.
check-collector: $(BINDIR)/io_static
	@python3 tools/check_stores.py
	@mkdir -p $(BUILD)
	@wasmtime --env IO_COLLECTOR_CHECK=1 --dir=. --dir=/tmp $(BINDIR)/io_static \
		libs/iovm/tests/correctness/run.io >$(BUILD)/collector-check.txt 2>&1; \
		status=$$?; \
		if grep -q '^Collector check' $(BUILD)/collector-check.txt; then \
		echo "FAIL: the collector missed stores:"; \
		grep '^Collector check' $(BUILD)/collector-check.txt | sort | uniq -c; exit 1; fi; \
		if [ $$status -ne 0 ]; then tail -20 $(BUILD)/collector-check.txt; exit 1; fi; \
		echo "collector check OK: nothing missed"

# Builds that are switched off by default still have to compile:
# non-incremental marking (to hunt a bug) and callcc. Syntax only.
check-variants: $(VERSION_HEADER)
	@for flag in COLLECTOR_USE_NONINCREMENTAL_MARK_SWEEP IO_CALLCC IO_CHECK_ALLOC; do \
		for f in $(BASEKIT_SRCS) $(GC_SRCS) $(IOVM_SRCS); do \
		$(CC) $(CFLAGS) -D$$flag -fsyntax-only -Wno-everything $$f || exit 1; \
		done; echo "variant compiles: $$flag"; done

# The VM built with IO_CALLCC, which deployed builds leave out (Steve,
# 2026-12-24: on for testing, not when deployed): the C tests (callcc's
# are compiled only then), the Io suite, and the callcc tests, all in
# collector check mode
CALLCC_BUILD := $(BUILD)/callcc
check-callcc:
	@$(MAKE) --no-print-directory BUILD=$(CALLCC_BUILD) LTO= CC="$(CC) -DIO_CALLCC" \
		$(CALLCC_BUILD)/bin/io_static $(CALLCC_BUILD)/bin/test_iterative_eval >/dev/null
	@wasmtime $(CALLCC_BUILD)/bin/test_iterative_eval >$(CALLCC_BUILD)/c.txt 2>&1 \
		|| { tail -20 $(CALLCC_BUILD)/c.txt; exit 1; }
	@for suite in correctness callcc; do \
		wasmtime --env IO_COLLECTOR_CHECK=1 --dir=. --dir=/tmp $(CALLCC_BUILD)/bin/io_static \
		libs/iovm/tests/$$suite/run.io >$(CALLCC_BUILD)/$$suite.txt 2>&1 \
		|| { tail -20 $(CALLCC_BUILD)/$$suite.txt; exit 1; }; \
		if grep -q '^Collector check' $(CALLCC_BUILD)/$$suite.txt; then \
		echo "FAIL: the collector missed stores in the callcc build ($$suite):"; \
		grep '^Collector check' $(CALLCC_BUILD)/$$suite.txt | sort | uniq -c; exit 1; fi; done
	@echo "callcc build OK: C tests, Io suite, callcc tests"

# The VM built with IO_CHECK_ALLOC, which records every block it allocates
# and lists those still allocated after the VM is freed; the Io suite run
# on it must leave none (the suite makes several VMs, through Sandbox)
LEAKS_BUILD := $(BUILD)/checkalloc
check-leaks:
	@$(MAKE) --no-print-directory BUILD=$(LEAKS_BUILD) LTO= CC="$(CC) -DIO_CHECK_ALLOC" $(LEAKS_BUILD)/bin/io_static >/dev/null
	@wasmtime --dir=. --dir=/tmp $(LEAKS_BUILD)/bin/io_static libs/iovm/tests/correctness/run.io \
		>$(LEAKS_BUILD)/out.txt 2>&1 || { tail -20 $(LEAKS_BUILD)/out.txt; exit 1; }
	@if tail -1 $(LEAKS_BUILD)/out.txt | grep -q ' 0 bytes in 0 blocks'; then \
		echo "leak check OK: nothing left allocated"; else \
		echo "FAIL: blocks still allocated after the VM was freed:"; \
		grep 'bytes$$' $(LEAKS_BUILD)/out.txt | awk '{print $$3}' | sort | uniq -c | sort -rn | head; \
		tail -1 $(LEAKS_BUILD)/out.txt; exit 1; fi

check-sweep: $(BINDIR)/io_static
	@mkdir -p $(BUILD)/sweep/work
	@wasmtime --dir=$(BUILD)/sweep/work::. --dir=libs/iovm/tests/sweep::/sweep $(BINDIR)/io_static \
		/sweep/BadArgumentSweep.io >$(BUILD)/sweep/out.txt 2>$(BUILD)/sweep/err.txt; \
		if ! grep -q '^SWEEP DONE' $(BUILD)/sweep/err.txt; then \
		echo "FAIL: the VM stopped in: $$(grep '^TRY ' $(BUILD)/sweep/err.txt | tail -1 | cut -c5-)"; \
		grep -v '^TRY ' $(BUILD)/sweep/err.txt | tail -12; exit 1; fi; \
		if grep '^CHANGED ' $(BUILD)/sweep/err.txt; then \
		echo "FAIL: a call that raised an exception changed something (above)"; exit 1; fi
	@echo "bad-argument sweep OK: $$(grep -c '^TRY ' $(BUILD)/sweep/err.txt) primitives"

clean:
	rm -rf $(BUILD) $(BROWSER_WASM)

regenerate: $(BINDIR)/io2c
	$(BINDIR)/io2c VMCode IoState_doString_ $(IO_IMPORTS) > libs/iovm/source/IoVMInit.c

# --- Binaries ---

$(BINDIR)/io_static: $(OBJDIR)/tools/source/main.o $(ALL_OBJS) | $(BINDIR)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(BINDIR)/test_iterative_eval: $(OBJDIR)/libs/iovm/tests/test_iterative_eval.o $(ALL_OBJS) | $(BINDIR)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

# Host-native io2c (not WASM)
$(BINDIR)/io2c: libs/iovm/tools/io2c.c deps/parson/parson.c | $(BINDIR)
	$(HOST_CC) -Ideps/parson -o $@ libs/iovm/tools/io2c.c deps/parson/parson.c

# --- Code generation ---

libs/iovm/source/IoVMInit.c: $(BINDIR)/io2c $(IO_IMPORTS) $(IO_SOURCES)
	$(BINDIR)/io2c VMCode IoState_doString_ $(IO_IMPORTS) > $@

# --- Compilation ---

$(OBJDIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(DEPFLAGS) -c -o $@ $<

# --- Component (WASI 0.2, wasm32-wasip2) ---
#
# Same sources compiled for the wasm32-wasip2 triple, linked through
# wasm-component-ld into a WebAssembly component speaking the WASI 0.2
# interfaces. Objects live in a separate tree because the triple differs.

P2_OBJDIR := $(BUILD)/obj-p2
P2_CFLAGS := --target=wasm32-wasip2 $(CFLAGS)
P2_OBJS   := $(patsubst %.c,$(P2_OBJDIR)/%.o,$(ALL_SRCS))

component: $(BINDIR)/io_component.wasm

$(BINDIR)/io_component.wasm: $(P2_OBJDIR)/tools/source/main.o $(P2_OBJS) | $(BINDIR)
	$(CC) $(P2_CFLAGS) -o $@ $^ $(LDFLAGS)

$(P2_OBJDIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(P2_CFLAGS) $(DEPFLAGS) -c -o $@ $<

check-component: $(BINDIR)/io_component.wasm
	wasmtime --dir=. --dir=/tmp $(BINDIR)/io_component.wasm libs/iovm/tests/correctness/run.io

# --- Embed component (the VM as a library other components call) ---
#
# Exports the iolanguage:io/vm interface in embed/wit/io.wit: eval, object
# handles, slots. The C bindings in embed/gen/ are generated from the WIT by
# wit-bindgen and checked in, so building needs only wasi-sdk;
# `make embed-bindings` regenerates them. The test composes a guest
# component that calls the interface with the VM, which needs `wac`.

EMBED_WASM       := $(BINDIR)/io_embed.wasm
EMBED_OBJS       := $(P2_OBJDIR)/embed/io_embed.o $(P2_OBJDIR)/embed/gen/embed.o
EMBED_GUEST_WASM := $(BUILD)/embed/guest.wasm
EMBED_GUEST_OBJS := $(P2_OBJDIR)/embed/test/guest.o $(P2_OBJDIR)/embed/test/gen/caller.o
EMBED_TEST_WASM  := $(BUILD)/embed/test.wasm

WAC         ?= $(if $(wildcard deps/wac/wac),deps/wac/wac,wac)
WIT_BINDGEN ?= $(if $(wildcard deps/wit-bindgen/wit-bindgen),deps/wit-bindgen/wit-bindgen,wit-bindgen)

$(EMBED_OBJS): P2_CFLAGS += -Iembed/gen
$(EMBED_GUEST_OBJS): P2_CFLAGS += -Iembed/test/gen

embed: $(EMBED_WASM)

$(EMBED_WASM): $(EMBED_OBJS) embed/gen/embed_component_type.o $(P2_OBJS) | $(BINDIR)
	$(CC) $(P2_CFLAGS) -mexec-model=reactor -o $@ $^ $(LDFLAGS)

$(EMBED_GUEST_WASM): $(EMBED_GUEST_OBJS) embed/test/gen/caller_component_type.o
	@mkdir -p $(dir $@)
	$(CC) $(P2_CFLAGS) -o $@ $^

$(EMBED_TEST_WASM): $(EMBED_GUEST_WASM) $(EMBED_WASM)
	$(WAC) plug $(EMBED_GUEST_WASM) --plug $(EMBED_WASM) -o $@

check-embed: $(EMBED_TEST_WASM)
	wasmtime run $(EMBED_TEST_WASM)
	wasmtime run $(EMBED_TEST_WASM) exit
	wasmtime run $(EMBED_TEST_WASM) output | diff - embed/test/output.expected

# A Python host calls the component. Needs `pip install wasmtime`.
check-embed-python: $(EMBED_WASM)
	python3 embed/python/example.py $(EMBED_WASM)

# Regenerate the bindings after editing embed/wit/io.wit
embed-bindings:
	$(WIT_BINDGEN) c embed/wit --world embed --out-dir embed/gen
	rm -rf $(BUILD)/embed/wit && mkdir -p $(BUILD)/embed/wit/deps/io
	cp embed/test/wit/caller.wit $(BUILD)/embed/wit/
	cp embed/wit/io.wit $(BUILD)/embed/wit/deps/io/
	$(WIT_BINDGEN) c $(BUILD)/embed/wit --world caller --out-dir embed/test/gen

# --- Browser (reactor module) ---

BROWSER_DIR  := browser
BROWSER_WASM := $(BROWSER_DIR)/io_browser.wasm
BROWSER_OBJS := $(OBJDIR)/browser/io_browser.o $(OBJDIR)/browser/io_js_bridge.o $(OBJDIR)/browser/io_future.o

BROWSER_CFLAGS := $(CFLAGS) -Ibrowser
BROWSER_LDFLAGS := -lwasi-emulated-process-clocks -lwasi-emulated-signal \
	-mexec-model=reactor \
	-Wl,--allow-undefined \
	-Wl,--export=io_init \
	-Wl,--export=io_eval \
	-Wl,--export=io_get_output \
	-Wl,--export=io_get_output_len \
	-Wl,--export=io_get_input_buf \
	-Wl,--export=io_get_input_buf_size \
	-Wl,--export=io_eval_input \
	-Wl,--export=io_get_bridge_buf \
	-Wl,--export=io_get_bridge_buf_size \
	-Wl,--export=io_send \
	-Wl,--export=io_release \
	-Wl,--export=io_get_lobby_handle \
	-Wl,--export=io_resolve_future \
	-Wl,--export=io_reject_future \
	-Wl,--export=io_tick \
	-Wl,--export=io_next_wake_ms \
	-Wl,--export=io_get_eval_output_len

browser: $(BROWSER_WASM)

$(BROWSER_WASM): $(BROWSER_OBJS) $(ALL_OBJS)
	$(CC) $(BROWSER_CFLAGS) -o $@ $^ $(BROWSER_LDFLAGS)

$(OBJDIR)/browser/%.o: browser/%.c
	@mkdir -p $(dir $@)
	$(CC) $(BROWSER_CFLAGS) $(DEPFLAGS) -c -o $@ $<

serve: $(BROWSER_WASM)
	@echo "Serving at http://localhost:8000"
	python3 -m http.server 8000 -d $(BROWSER_DIR)

check-browser-node: $(BROWSER_WASM)
	node --test browser/test/vm.test.mjs

check-browser: check-browser-node
	@test -d node_modules/playwright || npm install --no-save playwright
	node browser/run_tests.mjs

# NPM_TAG is an Io release tag (e.g. 2026.04.20-native-final); it sets the
# package version. Empty gives 0.0.0-dev.
npm-package: $(BROWSER_WASM)
	node browser/npm/pack.mjs $(NPM_TAG)

check-npm-package: npm-package
	node --test browser/npm/package.test.mjs

# --- Header dependencies ---
#
# The .d files written next to the objects. Missing ones (a first build) are
# skipped; -MP keeps a deleted header from breaking the build.

-include $(shell find $(BUILD) -name '*.d' 2>/dev/null)

# --- Directories ---

$(BINDIR):
	mkdir -p $@
