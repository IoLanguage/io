// metadoc Common copyright Steve Dekorte 2002
// metadoc Common license BSD revised
/*metadoc Common description
This is a header that all other source files should include.
These defines are helpful for doing OS specific checks in the code.
 */

#ifndef IOCOMMON_DEFINED
#define IOCOMMON_DEFINED 1

/*#define LOW_MEMORY_SYSTEM 1*/
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#include <stdint.h>

#define BASEKIT_API

// The lexer once had a build option for ShiftJIS string literals, where
// a second byte can look like a backslash. Sources are UTF-8, so a byte
// is never part of a double-byte character.
#define ismbchar(c) 0
#define mbcharlen(c) 1

#ifdef __cplusplus
extern "C" {
#endif

//#define IO_CHECK_ALLOC

#ifdef IO_CHECK_ALLOC
BASEKIT_API size_t io_memsize(void *ptr);

#define io_malloc(size) io_real_malloc(size, __FILE__, __LINE__)
BASEKIT_API void *io_real_malloc(size_t size, char *file, int line);

#define io_calloc(count, size) io_real_calloc(count, size, __FILE__, __LINE__)
BASEKIT_API void *io_real_calloc(size_t count, size_t size, char *file,
                                 int line);

#define io_realloc(ptr, size) io_real_realloc(ptr, size, __FILE__, __LINE__)
BASEKIT_API void *io_real_realloc(void *ptr, size_t newSize, char *file,
                                  int line);

BASEKIT_API void io_free(void *ptr);
BASEKIT_API void io_show_mem(char *s);
BASEKIT_API size_t io_maxAllocatedBytes(void);
BASEKIT_API void io_resetMaxAllocatedBytes(void);
BASEKIT_API size_t io_frees(void);
BASEKIT_API size_t io_allocs(void);
BASEKIT_API size_t io_allocatedBytes(void);

BASEKIT_API void io_showUnfreed(void);
#else
#define io_memsize
// Defined below: inline, so the check costs one branch where they're used
#define io_free free
#define io_show_mem

#define io_maxAllocatedBytes() 0
#define io_frees() 0
#define io_allocs() 0
#define io_allocatedBytes() 0
#define io_resetMaxAllocatedBytes()
#endif

// Every allocation goes through io_malloc, io_calloc and io_realloc. They
// never return NULL: if memory runs out they report it and stop the VM.
// In WebAssembly address 0 is ordinary memory, so a NULL that was used
// would not crash but write over the VM's globals; and a C function that
// fails half-way through building an object can't safely raise an Io
// exception instead.
BASEKIT_API _Noreturn void io_outOfMemory_(size_t size);

#ifndef IO_CHECK_ALLOC
static inline void *io_malloc(size_t size) {
    void *p = malloc(size);
    if (__builtin_expect(!p && size, 0))
        io_outOfMemory_(size);
    return p;
}

static inline void *io_calloc(size_t count, size_t size) {
    void *p = calloc(count, size);
    if (__builtin_expect(!p && count && size, 0))
        io_outOfMemory_(count * size);
    return p;
}

static inline void *io_realloc(void *ptr, size_t size) {
    void *p = realloc(ptr, size);
    if (__builtin_expect(!p && size, 0))
        io_outOfMemory_(size);
    return p;
}
#endif

// A new block of size bytes holding a copy of p's (or zeros if p is NULL).
BASEKIT_API void *cpalloc(const void *p, size_t size);

int io_isBigEndian(void);
BASEKIT_API uint32_t io_uint32InBigEndian(uint32_t i);

#ifdef __cplusplus
}
#endif

#endif
