#if defined(__arm64__) || defined(__aarch64__)
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
// Coro.h asks for _XOPEN_SOURCE, which hides pthread_get_stackaddr_np
#define _DARWIN_C_SOURCE 1
#endif
#include "Coro.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#if defined(__APPLE__)
#include <pthread.h>
#endif

// External functions implemented in asm.S
extern int coro_arm64_getcontext(void *context) __asm("coro_arm64_getcontext");
extern int coro_arm64_setcontext(void *context) __asm("coro_arm64_setcontext");

// Custom context implementation for ARM64
typedef struct {
    unsigned long x19_x20[2];  // x19, x20
    unsigned long x21_x22[2];  // x21, x22
    unsigned long x23_x24[2];  // x23, x24
    unsigned long x25_x26[2];  // x25, x26
    unsigned long x27_x28[2];  // x27, x28
    unsigned long fp_lr[2];    // x29 (fp), x30 (lr)
    unsigned long sp;          // stack pointer
    // d8-d15: the low halves of v8-v15 are callee-saved too. Without them a
    // double the compiler keeps in one across a call that switches
    // coroutines (a loop counter, say) comes back as another coroutine's.
    unsigned long d8_d15[8];
} arm64_context_t;

// The context lives in Coro's env field
typedef char arm64_context_fits_in_env[
    (sizeof(arm64_context_t) <= sizeof(((Coro *)0)->env)) ? 1 : -1];

typedef struct CallbackBlock {
    void *context;
    CoroStartCallback *func;
} CallbackBlock;

static CallbackBlock globalCallbackBlock;

static void Coro_StartWithArg(void) {
    //fprintf(stderr, "Coro_StartWithArg called\n");
    CallbackBlock *block = &globalCallbackBlock;
    //fprintf(stderr, "Function pointer: %p\n", block->func);
    block->func(block->context);
    fprintf(stderr, "Scheduler error: returned from coro start function\n");
    exit(-1);
}

void Coro_free(Coro *self) {
    if (self->stack) {
        free(self->stack);
    }
    free(self);
}

void Coro_initializeMainCoro(Coro *self) {
    self->isMain = 1;
}

Coro *Coro_new(void) {
    Coro *c = (Coro *)calloc(1, sizeof(Coro));
    if (c) {
        c->requestedStackSize = CORO_DEFAULT_STACK_SIZE;
        c->allocatedStackSize = 0;
        c->stack = NULL;
    }
    return c;
}

void Coro_setStackSize_(Coro *self, size_t size) {
    self->requestedStackSize = size;
}

static void Coro_allocStackIfNeeded(Coro *self) {
    if (self->stack && self->requestedStackSize < self->allocatedStackSize) {
        free(self->stack);
        self->stack = NULL;
        self->allocatedStackSize = 0;
    }
    if (!self->stack) {
        // Make sure stack is 16-byte aligned for ARM64
        self->stack = calloc(1, self->requestedStackSize + 16);
        self->allocatedStackSize = self->requestedStackSize;
    }
}

// This function initializes the context with a new stack and entry point
void Coro_setup(Coro *self, void *arg) {
    arm64_context_t *context = (arm64_context_t *)&self->env;
    memset(context, 0, sizeof(*context));
    
    Coro_allocStackIfNeeded(self);
    
    // Initialize stack pointer to top of stack (ARM64 full descending stack)
    unsigned long sp = (unsigned long)self->stack + self->allocatedStackSize - 16;
    // Ensure 16-byte alignment
    sp &= ~15UL;
    
    // Store stack pointer in context
    context->sp = sp;
    
    // Store entry point in link register (x30)
    context->fp_lr[1] = (unsigned long)Coro_StartWithArg;
}

// The stack pointer now, not the one saved at the last switch: these are
// asked about the coroutine that is running, and its saved context is stale
// (or, before its first switch, empty).
#if defined(__GNUC__)
static uintptr_t Coro_currentStackPointer(void) __attribute__((noinline));
#endif

static uintptr_t Coro_currentStackPointer(void) {
    volatile unsigned char here;
    return (uintptr_t)&here;
}

// The lowest address of the stack the coroutine runs on. The main coroutine
// runs on the thread's own stack and has none of its own.
static uintptr_t Coro_stackBase(Coro *self) {
    if (self->stack) {
        return (uintptr_t)self->stack;
    }
#if defined(__APPLE__)
    {
        pthread_t thread = pthread_self();
        return (uintptr_t)pthread_get_stackaddr_np(thread) -
               pthread_get_stacksize_np(thread);
    }
#else
    return 0; // unknown: report plenty, as Coro.c does for the main coroutine
#endif
}

size_t Coro_bytesLeftOnStack(Coro *self) {
    uintptr_t sp = Coro_currentStackPointer();
    uintptr_t base = Coro_stackBase(self);
    return sp > base ? (size_t)(sp - base) : 0;
}

int Coro_stackSpaceAlmostGone(Coro *self) {
    return Coro_bytesLeftOnStack(self) < CORO_STACK_SIZE_MIN;
}

void Coro_startCoro_(Coro *self, Coro *other, void *context, CoroStartCallback *callback) {
    globalCallbackBlock.context = context;
    globalCallbackBlock.func = callback;
    Coro_setup(other, &globalCallbackBlock);
    Coro_switchTo_(self, other);
}

void Coro_switchTo_(Coro *self, Coro *next) {
    // Get the context pointers
    arm64_context_t *from_context = (arm64_context_t *)&self->env;
    arm64_context_t *to_context = (arm64_context_t *)&next->env;
    
    // Save current context, if successful (returns 0), then restore the next context
    if (coro_arm64_getcontext((void*)from_context) == 0) {
        coro_arm64_setcontext((void*)to_context);
    }
    
}
#endif
