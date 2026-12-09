#ifndef IO_JS_BRIDGE_H
#define IO_JS_BRIDGE_H

#include "IoObject.h"

IoObject *IoJSObject_proto(void *state);
IoObject *IoJSObject_newWithHandle_(void *state, int handle);
void IoJSObject_disownHandle(IoObject *self);
void IoJSBridge_releaseJsHandle(int handle);
void IoJSBridge_markIoHandles(void);

// A Sequence's text as UTF-8: its own bytes, or for one held wide (UCS-2,
// UCS-4) a converted copy, which the caller frees through *owned. NULL if
// there isn't the memory.
const unsigned char *IoJSBridge_seqAsUTF8(IoObject *seq, size_t *len, void **owned);

// JsTypes undefined singleton (set during IoJSObject_proto)
extern IoObject *ioUndefined;

#endif

