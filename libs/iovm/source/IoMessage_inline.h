
// metadoc Message copyright Steve Dekorte 2002
// metadoc Message license BSD revised

#include "Common_inline.h"

/*
#include "IoObject.h"

#define IOMESSAGEDATA(self) ((IoMessageData *)IoObject_dataPointer(self))

IOINLINE IoSymbol *IoMessage_name(IoMessage *self)
{
        return IOMESSAGEDATA(self)->name;
}

IOINLINE void IoMessage_addArg_(IoMessage *self, IoMessage *m)
{
        List_append_(IOMESSAGEDATA(self)->args, IOREF(self, m));
}

IOINLINE IoMessage *IoMessage_rawArgAt_(IoMessage *self, int n)
{
        return List_at_(IOMESSAGEDATA(self)->args, n);
}

IOINLINE IoSymbol *IoMessage_rawLabel(IoMessage *self)
{
        return IOMESSAGEDATA(self)->label;
}

IOINLINE List *IoMessage_rawArgs(IoMessage *self)
{
        return IOMESSAGEDATA(self)->args;
}

IOINLINE IoObject *IoMessage_name(self)
{
        return (((IoMessageData *)IoObject_dataPointer(self))->name);
}

*/

