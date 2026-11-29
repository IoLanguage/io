#if defined(__APPLE__) && (defined(__arm64__) || defined(__aarch64__))
// Coroutines for Apple Silicon.
//
// macOS deprecated its ucontext functions, so the switch is done by the
// routines in asm.S, which save and restore what the arm64 calling
// convention makes a callee preserve: x19-x30, sp and d8-d15. Other arm64
// systems use the ucontext implementation in Coro.c.

#if !defined(_DARWIN_C_SOURCE)
// Coro.h asks for _XOPEN_SOURCE, which hides pthread_get_stackaddr_np
#define _DARWIN_C_SOURCE 1
#endif
#include "Coro.h"
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Implemented in asm.S. Like setjmp, getcontext returns a second time (with
// 1) when the context it saved is resumed.
extern int coro_arm64_getcontext(void *context) __asm(
    "coro_arm64_getcontext") __attribute__((returns_twice));
extern int coro_arm64_setcontext(void *context) __asm("coro_arm64_setcontext");
// Where a new coroutine starts: calls the function in x19 with x20
extern void coro_arm64_start(void) __asm("coro_arm64_start");
void coro_arm64_returned(void) __asm("coro_arm64_returned");

typedef struct {
    unsigned long x19_x20[2]; // x19, x20
    unsigned long x21_x22[2]; // x21, x22
    unsigned long x23_x24[2]; // x23, x24
    unsigned long x25_x26[2]; // x25, x26
    unsigned long x27_x28[2]; // x27, x28
    unsigned long fp_lr[2];   // x29 (fp), x30 (lr)
    unsigned long sp;         // stack pointer
    // d8-d15: the low halves of v8-v15 are callee-saved too. Without them a
    // double the compiler keeps in one across a call that switches
    // coroutines (a loop counter, say) comes back as another coroutine's.
    unsigned long d8_d15[8];
} arm64_context_t;

// The context lives in Coro's env field
typedef char arm64_context_fits_in_env
    [(sizeof(arm64_context_t) <= sizeof(((Coro *)0)->env)) ? 1 : -1];

typedef struct CallbackBlock {
    void *context;
    CoroStartCallback *func;
} CallbackBlock;

// A coroutine's start function must not return: there is nothing to return
// to. coro_arm64_start calls this if it does.
void coro_arm64_returned(void) {
    fprintf(stderr, "Scheduler error: returned from coro start function\n");
    exit(-1);
}

Coro *Coro_new(void) {
    Coro *self = (Coro *)io_calloc(1, sizeof(Coro));
    self->requestedStackSize = CORO_DEFAULT_STACK_SIZE;
    self->allocatedStackSize = 0;
    self->stack = NULL;
    return self;
}

void Coro_free(Coro *self) {
    if (self->stack) {
        io_free(self->stack);
    }
    io_free(self);
}

void Coro_initializeMainCoro(Coro *self) { self->isMain = 1; }

// stack

void *Coro_stack(Coro *self) { return self->stack; }

size_t Coro_stackSize(Coro *self) { return self->requestedStackSize; }

void Coro_setStackSize_(Coro *self, size_t sizeInBytes) {
    self->requestedStackSize = sizeInBytes;
}

static void Coro_allocStackIfNeeded(Coro *self) {
    if (self->stack && self->requestedStackSize != self->allocatedStackSize) {
        io_free(self->stack);
        self->stack = NULL;
        self->allocatedStackSize = 0;
    }

    if (!self->stack) {
        self->stack = io_calloc(1, self->requestedStackSize + 16);
        self->allocatedStackSize = self->requestedStackSize;
    }
}

// The stack pointer now, not the one saved at the last switch: these are
// asked about the coroutine that is running, and its saved context is stale
// (or, before its first switch, empty).
static uintptr_t Coro_currentStackPointer(void) __attribute__((noinline));

static uintptr_t Coro_currentStackPointer(void) {
    volatile unsigned char here;
    return (uintptr_t)&here;
}

// The lowest address of the stack the coroutine runs on. The main coroutine
// runs on the thread's own stack and has none of its own.
static uintptr_t Coro_stackBase(Coro *self) {
    pthread_t thread;

    if (self->stack) {
        return (uintptr_t)self->stack;
    }

    thread = pthread_self();
    return (uintptr_t)pthread_get_stackaddr_np(thread) -
           pthread_get_stacksize_np(thread);
}

size_t Coro_bytesLeftOnStack(Coro *self) {
    uintptr_t sp = Coro_currentStackPointer();
    uintptr_t base = Coro_stackBase(self);
    return sp > base ? (size_t)(sp - base) : 0;
}

// How much stack must be left for the VM to carry on in this coroutine. It
// has to cover everything the VM does between one check and the next, plus
// starting the coroutine it continues in. Measured under deep recursion, an
// unoptimized arm64 build uses a little over 9K there (an optimized one
// about 2K), so the 8K of CORO_STACK_SIZE_MIN is not enough.
#define CORO_ARM64_STACK_MARGIN (32 * 1024)

int Coro_stackSpaceAlmostGone(Coro *self) {
    return Coro_bytesLeftOnStack(self) < CORO_ARM64_STACK_MARGIN;
}

// starting and switching

// Give the coroutine a fresh stack and a context that, when switched to,
// calls block->func(block->context). The two values travel in x19 and x20,
// so nothing is shared between coroutines being started (or between VMs on
// different threads) and the block need not outlive this call.
void Coro_setup(Coro *self, void *arg) {
    CallbackBlock *block = (CallbackBlock *)arg;
    arm64_context_t *context = (arm64_context_t *)&self->env;
    uintptr_t sp;

    memset(context, 0, sizeof(*context));
    Coro_allocStackIfNeeded(self);

    // The stack grows down from the top, and sp must stay 16-byte aligned
    sp = (uintptr_t)self->stack + self->allocatedStackSize - 16;
    sp &= ~(uintptr_t)15;

    context->sp = sp;
    context->x19_x20[0] = (unsigned long)block->func;
    context->x19_x20[1] = (unsigned long)block->context;
    context->fp_lr[1] = (unsigned long)coro_arm64_start;
}

void Coro_startCoro_(Coro *self, Coro *other, void *context,
                     CoroStartCallback *callback) {
    CallbackBlock block;
    block.context = context;
    block.func = callback;
    Coro_setup(other, &block);
    Coro_switchTo_(self, other);
}

void Coro_switchTo_(Coro *self, Coro *next) {
    arm64_context_t *from = (arm64_context_t *)&self->env;
    arm64_context_t *to = (arm64_context_t *)&next->env;

    // Returns 0 now, and 1 when something switches back to this coroutine
    if (coro_arm64_getcontext((void *)from) == 0) {
        coro_arm64_setcontext((void *)to);
    }
}
#endif
