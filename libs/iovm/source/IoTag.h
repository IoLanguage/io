
// metadoc Tag copyright Steve Dekorte 2002
// metadoc Tag license BSD revised

#ifndef IOTAG_DEFINED
#define IOTAG_DEFINED 1

#include "Common.h"
//#include "Stack.h"
#include "BStream.h"

#include "IoVMApi.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void *(IoTagCloneFunc)(void *);              // self
typedef void(IoTagFreeFunc)(void *);                 // self
typedef void(IoTagMarkFunc)(void *);                 // self
typedef void(IoTagNotificationFunc)(void *, void *); // self, notification
typedef void(IoTagCleanupFunc)(void *);              // self

/*
typedef struct
{
        IoTagCursorFirstFunc *nextFunc;
        IoTagCursorNextFunc *nextFunc;
        IoTagCursorPreviousFunc *nextFunc;
        IoTagCursorJumpFunc *nextFunc;
        IoTagCursorLastFunc *nextFunc;
}
*/

/*
typedef void * (IoTagGetFunc)(void *, void *); // self, symbol -> object or 0x0
typedef void   (IoTagSetFunc)(void *, void *, void *); // self, symbol, object
typedef void   (IoTagGetAfterFunc)(void *, void *); // self, symbol -> object or
0x0

typedef void * (IoTagGetMetaFunc)(void *, void *); // self, symbol -> object or
0x0 typedef void   (IoTagSetMetaFunc)(void *, void *, void *); // self, symbol,
object
*/

typedef void *(IoTagPerformFunc)(void *, void *,
                                 void *); // self, locals, message
typedef void *(
    IoTagActivateFunc)(void *, void *, void *, void *,
                       void *); // self, target, locals, message, slotContext
typedef int(IoTagCompareFunc)(void *, void *); // self and another IoObject

typedef void(IoTagWriteToStreamFunc)(void *, BStream *); // self, store, stream
typedef void *(IoTagAllocFromStreamFunc)(void *,
                                         BStream *);      // self, store, stream
typedef void(IoTagReadFromStreamFunc)(void *, BStream *); // self, store, stream

/*
What a tag's memory functions may assume, and must do. An object's own C
data (its data pointer) belongs to it alone. Its slots and protos are
handled for every object; these functions handle the rest of the data.

cloneFunc(proto) makes a new object of the type, copying or sharing what
  the proto's data holds. It runs with the collector paused (IOCLONE), and
  the new object is not yet reachable or marked, so it may fill the new
  data without the write barrier.

markFunc(self) is called when the collector traverses self, after its
  slots and protos. It must call IoObject_shouldMark on every Io object the
  data refers to, and nothing else: no allocation, no changes, no Io code.
  Marking is incremental, so it may already have run when the data changes
  later: every later store of an object reference into the data goes
  through IOREF or IOSET (see "Storing object references" in CLAUDE.md).

freeFunc(self) releases the data, and is called once self is unreachable:
  in a sweep, or when the VM is freed. Other objects freed with it go in
  no particular order, so one it refers to may be gone already: it must
  not use another Io object unless something guarantees that one is still
  there, and must not allocate one or run Io code. Without a freeFunc the
  data pointer is io_free'd. (WeakLink's freeFunc does use its target, to
  stop listening: a target freed first has told it, and it holds NULL.)

notificationFunc(self, other) tells a listener (a WeakLink) that other is
  about to be freed; the same limits as freeFunc apply.

tagCleanupFunc(tag) frees what the tag itself holds, when the VM is freed.
*/
typedef struct {
    void *state;
    char *name;

    // memory management

    IoTagCloneFunc *cloneFunc;
    IoTagFreeFunc *freeFunc;
    IoTagCleanupFunc *tagCleanupFunc;
    IoTagMarkFunc *markFunc;
    IoTagNotificationFunc *notificationFunc;

    // actions

    // IoTagTouchFunc *touchFunc; // if present, call before type check
    IoTagPerformFunc *performFunc; // lookup and activate, return result
    IoTagActivateFunc
        *activateFunc; // return the receiver or compute and return a value
    IoTagCompareFunc *compareFunc;

    /*
    IoTagSetFunc *setFunc
    IoTagGetFunc *getFunc
    IoTagCursorFunc *cursorFunc
    */

    // persistence

    IoTagWriteToStreamFunc *writeToStreamFunc;
    IoTagAllocFromStreamFunc *allocFromStreamFunc;
    IoTagReadFromStreamFunc *readFromStreamFunc;

    // Stack *recyclableInstances;
    // int maxRecyclableInstances;
    int referenceCount;
} IoTag;

IOVM_API IoTag *IoTag_new(void);
IOVM_API IoTag *IoTag_newWithName_(const char *name);
IOVM_API void IoTag_free(IoTag *self);
IOVM_API int IoTag_reference(IoTag *self);

IOVM_API void IoTag_name_(IoTag *self, const char *name);
IOVM_API const char *IoTag_name(IoTag *self);

IOVM_API void IoTag_mark(IoTag *self);

#include "IoTag_inline.h"

#ifdef __cplusplus
}
#endif
#endif
