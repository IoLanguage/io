
// metadoc Message category Core
// metadoc Message copyright Steve Dekorte 2002
// metadoc Message license BSD revised
/*metadoc Message description
A Message object encapsulates the action of a message send.
Blocks are composed of a Message and its children.
<p>
Terminology
<pre>
Example:
  Io> msg := message(A B(C D); E F)
  ==> A B(C D); E F

In the above example:
  msg name            =>  A
  msg next            =>  B(C D); E F
  msg next arguments  =>  list(C D)
  msg next next name  =>  ;
  msg next next next  =>  E F
</pre>
Important: Modifying the message tree of a block currently in use may cause
a crash if a garbage collection cycle occurs. If the implementation were
changed to retain every called message, this could be avoided.
But the cost to performance seems to outweigh the need to cover this case for
now.
*/

/*cmetadoc Message description
C implementation of Io's first-class Message. An IoMessage is the AST
node and the runtime perform record rolled into one: it holds a name
(IoSymbol), an args List of sub-message trees, an optional cachedResult
(literal or inline-cache value), a `next` pointer to the rest of the
chain, a slot-lookup cache (inlineCacheProto / inlineCacheContext, valid
while the state's slotVersion is unchanged), and source-location fields
(label, lineNumber). Evaluation goes through IoMessage_locals_performOn_,
which delegates to the iterative evaluator in IoState_iterative.c
whenever a frame exists; a bootstrap-only recursive fallback handles
the short window before the first eval loop starts. Most Io-visible
getters/setters are thin wrappers around IoMessage_raw*_ helpers; the
raw helpers are also how IoMessage_parser and IoMessage_opShuffle
build and rewrite trees without running the perform machinery.
*/

#include "IoObject.h"
#include "IoMessage.h"
#include "IoSeq.h"
#include "IoMap.h"
#include "IoNumber.h"
#include "IoState.h"
#include "IoState_debug.h"
#include "IoCFunction.h"
#include "IoBlock.h"
#include "IoList.h"
#include "IoDate.h"
#include "IoSeq.h"
#include <ctype.h>
#include <stdarg.h>
#include "IoMessage_parser.h"
#include "IoMessage_opShuffle.h"

static const char *protoId = "Message";
#define DATA(self) ((IoMessageData *)IoObject_dataPointer(self))

/*
void IoMessage_writeToStream_(IoMessage *self, BStream *stream)
{
        UArray *ba = IoMessage_description(self);
        BStream_writeTaggedUArray_(stream, ba);
        UArray_free(ba);
}

void IoMessage_readFromStream_(IoMessage *self, BStream *stream)
{
        const char *code = BStream_readTaggedCString(stream);
        IoMessage *m = IoMessage_newFromText_label_(IOSTATE, (char *)code,
"[from store]"); IoMessage_copy_(self, m);
}
*/

/*cdoc Message IoMessage_activate(self, target, locals, m, slotContext)
Registered as the tag's activateFunc so that when a Message is stored
in a slot and looked up, evaluating it re-runs its chain in the caller's
locals. Simply delegates to IoMessage_locals_performOn_ — the target
argument is ignored because a Message activation evaluates the message
tree at `self`, not the containing slot's receiver.
*/
IoObject *IoMessage_activate(IoMessage *self, IoObject *target,
                             IoObject *locals, IoMessage *m,
                             IoObject *slotContext) {
    // printf("activating self %s\n", CSTRING(IoMessage_name(self)));
    // printf("activating m %s\n", CSTRING(IoMessage_name(m)));

    return IoMessage_locals_performOn_(self, locals, locals);
    // return IoObject_perform(locals, locals, self);
}

/*cdoc Message IoMessage_newTag(state)
Builds the Message tag with clone/free/mark/activate function pointers.
The activateFunc is what distinguishes Messages from most other tagged
primitives — it makes them callable as slot values.
*/
IoTag *IoMessage_newTag(void *state) {
    IoTag *tag = IoTag_newWithName_(protoId);
    IoTag_state_(tag, state);
    IoTag_cloneFunc_(tag, (IoTagCloneFunc *)IoMessage_rawClone);
    IoTag_freeFunc_(tag, (IoTagFreeFunc *)IoMessage_free);
    IoTag_markFunc_(tag, (IoTagMarkFunc *)IoMessage_mark);
    // IoTag_writeToStreamFunc_(tag, (IoTagWriteToStreamFunc
    // *)IoMessage_writeToStream_); IoTag_readFromStreamFunc_(tag,
    // (IoTagReadFromStreamFunc *)IoMessage_readFromStream_);
    IoTag_activateFunc_(tag, (IoTagActivateFunc *)IoMessage_activate);
    return tag;
}

/*cdoc Message IoMessage_proto(state)
Creates the Message proto: allocates IoMessageData with a fresh args
List, installs placeholder name/label symbols, tags it, and wires up
the Io-visible method table. Every subsequently-created Message is a
clone of this proto via IoMessage_new -> IoMessage_rawClone.
*/
IoMessage *IoMessage_proto(void *state) {
    IoMethodTable methodTable[] = {
        {"clone", IoMessage_clone},

        {"name", IoMessage_protoName},
        {"setName", IoMessage_protoSetName},

        {"next", IoMessage_next},
        {"setNext", IoMessage_setNext},
        {"isEndOfLine", IoMessage_isEOL},
        {"nextIgnoreEndOfLines", IoMessage_nextIgnoreEOLs},
        {"last", IoMessage_last},
        {"lastBeforeEndOfLine", IoMessage_lastBeforeEOL},

        {"argAt", IoMessage_argAt},
        {"arguments", IoMessage_arguments},
        {"setArguments", IoMessage_setArguments},
        {"appendArg", IoMessage_appendArg},
        {"appendCachedArg", IoMessage_appendCachedArg},
        {"argCount", IoMessage_argCount_},

        {"cachedResult", IoMessage_cachedResult},
        {"setCachedResult", IoMessage_setCachedResult},
        {"removeCachedResult", IoMessage_removeCachedResult},
        {"hasCachedResult", IoMessage_hasCachedResult},

        {"lineNumber", IoMessage_lineNumber},
        {"setLineNumber", IoMessage_setLineNumber},

        {"characterNumber", IoMessage_characterNumber},
        {"setCharacterNumber", IoMessage_setCharacterNumber},

        {"label", IoMessage_label},
        {"setLabel", IoMessage_setLabel},

        {"code", IoMessage_descriptionString},
        {"doInContext", IoMessage_doInContext},
        {"fromString", IoMessage_fromString},
        {"argsEvaluatedIn", IoMessage_argsEvaluatedIn},
        {"asString", IoMessage_asString},

        {"asMessageWithEvaluatedArgs", IoMessage_asMessageWithEvaluatedArgs},

        {"opShuffle", IoMessage_opShuffle},
        {"opShuffleC", IoMessage_opShuffle},

#ifdef IOMESSAGE_HASPREV
        {"previous", IoMessage_previous},
#endif

        {NULL, NULL},
    };

    IoObject *self = IoObject_new(state);
    IoMessageData *d;
    IoObject_setDataPointer_(self, io_calloc(1, sizeof(IoMessageData)));
    d = IoObject_dataPointer(self);

    IoObject_tag_(self, IoMessage_newTag(state));
    d->args = List_new();
    // no barrier: made inside the pause of IoMessage_new, before any marking step
    d->name = IOSYMBOL("[unnamed]");
    d->label = IOSYMBOL("[unlabeled]");
    // d->charNumber = -1;
    d->lineNumber = -1;
    IoState_registerProtoWithId_((IoState *)state, self, protoId);

    IoObject_addMethodTable_(self, methodTable);
    return self;
}

/*cdoc Message IoMessage_rawClone(proto)
Registered as the tag's cloneFunc. Gives the new message its own
IoMessageData and args List so sibling clones never share arg
references. Copies name and label; leaves cachedResult / next / source
location cleared — the parser or caller fills those in.
*/
IoMessage *IoMessage_rawClone(IoMessage *proto) {
    IoObject *self = IoObject_rawClonePrimitive(proto);

    IoObject_setDataPointer_(self, io_calloc(1, sizeof(IoMessageData)));
    DATA(self)->args = List_new();
    IoMessage_rawSetName_(self, DATA(proto)->name);
    IoMessage_rawSetLabel_(self, DATA(proto)->label);
    // DATA(self)->name = DATA(proto)->name;
    // DATA(self)->label = DATA(proto)->label;
    /* any clone really needs to be a deep copy */
    return self;
}

/*cdoc Message IoMessage_new(state)
Convenience constructor: look up the registered proto and clone it.
Preferred entry point in C when you need a fresh, nameless message
to populate.
*/
IoMessage *IoMessage_new(void *state) {
    IoObject *proto = IoState_protoWithId_((IoState *)state, protoId);
    IoObject *self = IOCLONE(proto);
    return self;
}

// Message shallowCopy := method(Message clone setName(name)
// setArguments(arguments))

/*cdoc Message IoMessage_copy_(self, other)
Shallow-copies name, args, next, cachedResult, and source location
from `other` into `self`. The args List is rebuilt with IOREFed
element pointers (no deep copy of the sub-trees). Use
IoMessage_deepCopyOf_ if recursive duplication is needed.
*/
void IoMessage_copy_(IoMessage *self, IoMessage *other) {
    IoMessage_rawSetName_(self, DATA(other)->name);

    {
        List *l1 = DATA(self)->args;
        List *l2 = DATA(other)->args;
        size_t i, max = List_size(l2);
        List_removeAll(l1);

        for (i = 0; i < max; i++) {
            List_append_(l1, IOREF(self, List_rawAt_(l2, i)));
        }
    }

    IoMessage_rawSetNext_(self, DATA(other)->next);
    IoMessage_rawSetCachedResult_(self, DATA(other)->cachedResult);
    IoMessage_rawCopySourceLocation(self, other);
}

/*cdoc Message IoMessage_rawCopySourceLocation(self, other)
Copies line number and label from `other` to `self`. Used by the
opShuffle rewriter when it synthesises new messages (e.g. the grouping
"()" wrappers) so the new nodes point back at the original source
position for debug output.
*/
void IoMessage_rawCopySourceLocation(IoMessage *self, IoMessage *other) {
    // DATA(self)->charNumber = DATA(other)->charNumber;
    DATA(self)->lineNumber = DATA(other)->lineNumber;
    IoMessage_rawSetLabel_(self, DATA(other)->label);
}

/*cdoc Message IoMessage_deepCopyOf_(self)
Recursively duplicates the entire message tree: a fresh IoMessage for
`self`, deep-copied args, deep-copied next chain, same name and
cachedResult. This is the semantics behind Io's `Message clone` and
is also used by the assign rewriter in IoMessage_opShuffle when it
must splice a subtree into a new argument position.
*/
IoMessage *IoMessage_deepCopyOf_(IoMessage *self) {
    IoMessage *child = IoMessage_new(IOSTATE);
    int i;

    /*printf("deep copying: %s\n",
     * UArray_asCString(IoMessage_description(self)));*/
    for (i = 0; i < IoMessage_argCount(self); i++) {
        List_append_(DATA(child)->args,
                     IoObject_addingRef_(child, IoMessage_deepCopyOf_(
                                     LIST_AT_(DATA(self)->args, i))));
    }

    IoMessage_rawSetName_(child, DATA(self)->name);
    IoMessage_rawSetCachedResult_(child, (IoObject *)DATA(self)->cachedResult);
    DATA(child)->shufflePending = DATA(self)->shufflePending;

    if (DATA(self)->next) {
        IoMessage_rawSetNext_(child, IoMessage_deepCopyOf_(DATA(self)->next));
    }
    /*printf("deep copy result: %s\n",
     * UArray_asCString(IoMessage_description(child)));*/
    return child;
}

/*cdoc Message IoMessage_newWithName_(state, symbol)
Fresh message with just a name set. The symbol should already be
interned via IoState_symbolWithCString_; the raw setter handles the
IOREF retain.
*/
IoMessage *IoMessage_newWithName_(void *state, IoSymbol *symbol) {
    IoMessage *self = IoMessage_new(state);
    IoMessage_rawSetName_(self, symbol);
    return self;
}

/*cdoc Message IoMessage_newWithName_label_(state, symbol, label)
As newWithName but also stamps a source label so error messages and
stack traces mention the right file.
*/
IoMessage *IoMessage_newWithName_label_(void *state, IoSymbol *symbol,
                                        IoSymbol *label) {
    IoMessage *self = IoMessage_new(state);
    IoMessage_rawSetName_(self, symbol);
    IoMessage_rawSetLabel_(self, label);
    return self;
}

/*cdoc Message IoMessage_newWithName_returnsValue_(state, symbol, v)
Builds a cached message: evaluating it yields `v` without any slot
lookup because cachedResult short-circuits the perform path. This is
how the parser synthesises pre-evaluated literal and nil/true/false
nodes, and how the opShuffler drops constant arguments into rewritten
assign expressions.
*/
IoMessage *IoMessage_newWithName_returnsValue_(void *state, IoSymbol *symbol,
                                               IoObject *v) {
    IoMessage *self = IoMessage_new(state);
    IoMessage_rawSetName_(self, symbol);
    IoMessage_rawSetCachedResult_(self, v);
    return self;
}

/*cdoc Message IoMessage_newWithName_andCachedArg_(state, symbol, arg)
Fresh message named `symbol` whose single argument carries `arg` as
its cached result. Convenience for constructors that want to emit
`setSlot("name", value)`-style expressions without building the arg
list by hand.
*/
IoMessage *IoMessage_newWithName_andCachedArg_(void *state, IoSymbol *symbol,
                                               IoObject *arg) {
    IoMessage *self = IoMessage_newWithName_(state, symbol);
    IoMessage_addCachedArg_(self, arg);
    return self;
}

/*cdoc Message IoMessage_mark(self)
Registered as the tag's markFunc. Walks every GC-visible pointer:
name symbol, cachedResult, each arg, next, label, and the inline
slot-cache value/context. Missing an entry here would let a reachable
message dangle and crash on next perform.
*/
void IoMessage_mark(IoMessage *self) {
    IoObject_shouldMarkIfNonNull(DATA(self)->name);
    IoObject_shouldMarkIfNonNull(DATA(self)->cachedResult);

    if (DATA(self)->args) {
        LIST_FOREACH(DATA(self)->args, i, v, IoObject_shouldMark(v));
    }

    IoObject_shouldMarkIfNonNull((IoObject *)DATA(self)->next);
    IoObject_shouldMarkIfNonNull((IoObject *)DATA(self)->label);

    // Mark the lookup cache's objects. The proto is only compared, never
    // read, but it has to stay alive: if it were freed, a new object at the
    // same address would match the entry.
    IoObject_shouldMarkIfNonNull(DATA(self)->inlineCacheProto);
    IoObject_shouldMarkIfNonNull(DATA(self)->inlineCacheContext);
}

/*cdoc Message IoMessage_free(self)
Registered as the tag's freeFunc. Frees the args List and the
IoMessageData payload. The GC-managed IoObject header is released by
the collector; name/next/cachedResult are marked elsewhere, not freed
here.
*/
void IoMessage_free(IoMessage *self) {
    // IoMessageData *d = (IoMessageData *)IoObject_dataPointer(self);

    if (DATA(self)->args) {
        List_free(DATA(self)->args);
    }

    io_free(IoObject_dataPointer(self));
}

List *IoMessage_args(IoMessage *self) { return DATA(self)->args; }

/*cdoc Message IoMessage_rawSetCachedResult_(self, v)
Attaches `v` as the cached result (NULL clears). IOREFed to keep it
alive across collections. Reading back via DATA()->cachedResult is
the fast-path the evaluator checks before running the normal perform.
*/
void IoMessage_rawSetCachedResult_(IoMessage *self, IoObject *v) {
    DATA(self)->cachedResult = v ? IOREF(self, v) : NULL;
}

/*cdoc Message IoMessage_rawSetName_(self, v)
Installs the message's name symbol with IOREF retention.
*/
void IoMessage_rawSetName_(IoMessage *self, IoObject *v) {
    DATA(self)->name = v ? IOREF(self, v) : NULL;
    // The lookup cache is for the old name
    DATA(self)->inlineCacheProto = NULL;
    DATA(self)->localsMissVersion = 0;
}

/*cdoc Message IoMessage_rawSetLabel_(self, v)
Installs the source label symbol with IOREF retention. Paired with
IoMessage_label_ which also recurses into children.
*/
void IoMessage_rawSetLabel_(IoMessage *self, IoObject *v) {
    DATA(self)->label = v ? IOREF(self, v) : NULL;
}

/*cdoc Message IoMessage_label_(self, ioSymbol)
Sets the source label on `self` and recursively on every arg and every
message in the `next` chain. Used by the parser to stamp a file name
across a freshly compiled tree in one pass.
*/
void IoMessage_label_(IoMessage *self,
                      IoSymbol *ioSymbol) /* sets label for children too */
{
    IoMessage_rawSetLabel_(self, ioSymbol);
    List_do_with_(DATA(self)->args, (ListDoWithCallback *)IoMessage_label_,
                  ioSymbol);

    if (DATA(self)->next) {
        IoMessage_label_(DATA(self)->next, ioSymbol);
    }
}

int IoMessage_rawLineNumber(IoMessage *self) { return DATA(self)->lineNumber; }

void IoMessage_rawSetLineNumber_(IoMessage *self, int n) {
    DATA(self)->lineNumber = n;
}

void IoMessage_rawSetCharNumber_(IoMessage *self, int n) {
    // DATA(self)->charNumber = n;
}

int IoMessage_rawCharNumber(IoMessage *self) {
    return 0; // DATA(self)->charNumber;
}

List *IoMessage_rawArgList(IoMessage *self) { return DATA(self)->args; }

/*cdoc Message IoMessage_isNotCached(self)
Predicate: true if `self` has no cached result — i.e. evaluating it
will hit the normal slot-lookup path. A ListDetectCallback, so its type
is exactly that one: in WebAssembly a call through a pointer to a
function of another type traps.
*/
static int IoMessage_isNotCached(void *message) {
    IoMessage *self = (IoMessage *)message;
    return !(DATA(self)->cachedResult);
}

/*cdoc Message IoMessage_needsEvaluation(self)
Recursive predicate used by IoMessage_asMessageWithEvaluatedArgs to
decide whether any node in the tree has a non-cached arg that would
need to be run. Skips allocation when the entire tree is already
constant.
*/
unsigned char IoMessage_needsEvaluation(IoMessage *self) {
    List *args = DATA(self)->args;
    int a =
        List_detect_(args, IoMessage_isNotCached) != NULL;

    if (a) {
        return 1;
    }

    if (DATA(self)->next && IoMessage_needsEvaluation(DATA(self)->next)) {
        return 1;
    }

    return 0;
}

/*cdoc Message IoMessage_addCachedArg_(self, v)
Appends a fresh anonymous Message as a new arg and stores `v` on it
as a cachedResult. Lets C code inject pre-computed values into an
arg list without the parser/shuffler being involved.
*/
void IoMessage_addCachedArg_(IoMessage *self, IoObject *v) {
    IoMessage *m = IoMessage_new(IOSTATE);
    IoMessage_rawSetCachedResult_(m, v);
    IoMessage_addArg_(self, m);
}

/*cdoc Message IoMessage_setCachedArg_to_(self, n, v)
Stores `v` as the cached result of the nth arg, auto-extending the
args list with fresh anonymous messages if it's shorter than n. Used
by asMessageWithEvaluatedArgs to fill out evaluated-arg positions
by index.
*/
void IoMessage_setCachedArg_to_(IoMessage *self, int n, IoObject *v) {
    IoMessage *arg;

    while (!(arg = List_at_(DATA(self)->args, n))) {
        IoMessage_addArg_(self, IoMessage_new(IOSTATE));
    }

    IoMessage_rawSetCachedResult_(arg, v);
}

/*cdoc Message IoMessage_setCachedArg_toInt_(self, n, anInt)
Integer-specialised variant of setCachedArg_to_. Allocates the arg
slot without boxing the int upfront, then stamps an IONUMBER on it —
the early-exit ordering avoids boxing if the arg list still needs to
grow.
*/
void IoMessage_setCachedArg_toInt_(IoMessage *self, int n, int anInt) {
    // optimized to avoid creating a number unless necessary

    IoMessage *arg = NULL;

    while (!(arg = List_at_(DATA(self)->args, n))) {
        List_append_(DATA(self)->args, IOREF(self, IoMessage_new(IOSTATE)));
    }

    IoMessage_rawSetCachedResult_(arg, IONUMBER(anInt));
}

IO_METHOD(IoMessage, lineNumber) {
    /*doc Message lineNumber
    Returns the line number of the message. The character number
    is typically the line number in the source text from which the message was
    read.
    */

    return IONUMBER(DATA(self)->lineNumber);
}

IO_METHOD(IoMessage, setLineNumber) {
    /*doc Message setLineNumber(aNumber)
    Sets the line number of the message. Returns self.
    */

    int lineNumber = IoMessage_locals_intArgAt_(m, locals, 0);
    if (IOSTATE->errorRaised) return IONIL(self);
    DATA(self)->lineNumber = lineNumber;
    return self;
}

IO_METHOD(IoMessage, characterNumber) {
    /*doc Message characterNumber
    Returns the message character number. The character number is typically
    the beginning character index in the source text from which the message was
    read.
    */

    return IONUMBER(0);
    // return IONUMBER(DATA(self)->charNumber);
}

IO_METHOD(IoMessage, setCharacterNumber) {
    /*doc Message setCharacterNumber(aNumber)
    Sets the character number of the message. Returns self.
    */

    // DATA(self)->charNumber = IoMessage_locals_intArgAt_(m , locals, 0);
    return self;
}

IO_METHOD(IoMessage, label) {
    /*doc Message label
    Returns the message label. The label is typically set to the
    name of the file from which the source code for the message was read.
    */

    return DATA(self)->label;
}

IO_METHOD(IoMessage, setLabel) {
    /*doc Message setLabel(aString)
    Sets the label of the message and its children. Returns self.
    */

    IoSymbol *value = IoMessage_locals_symbolArgAt_(m, locals, 0);
    if (IOSTATE->errorRaised) return IONIL(self);
    IoMessage_label_(self, value);
    return self;
}

// --- perform --------------------------------------------------------

IO_METHOD(IoMessage, doInContext) {
    /*doc Message doInContext(anObject, locals)
    Evaluates the receiver in the context of anObject. Optional <tt>locals</tt>
    object is used as message sender. <tt>anObject</tt> is used as sender
    otherwise.
    */

    IoObject *context = IoMessage_locals_valueArgAt_(m, (IoObject *)locals, 0);
    if (IoMessage_argCount(m) >= 2) {
        locals = IoMessage_locals_valueArgAt_(m, (IoObject *)locals, 1);
    } else {
        // Default to using the context as the locals so that the common case
        // of, call argAt(2) doInContext(call sender) is easier.
        locals = context;
    }
    return IoMessage_locals_performOn_(self, locals, context);
}

//#define IO_DEBUG_STACK

/*cdoc Message IoMessage_locals_performOn_(self, locals, target)
The canonical C-level evaluator entry point. When an eval loop is
running (state->currentFrame set) it delegates to the iterative
evaluator in IoState_iterative.c so C stack depth stays bounded. The
remaining body is a recursive fallback used only during VM bootstrap
before the first frame exists; it walks the chain node-by-node,
dispatching through the tag's performFunc and honouring
MESSAGE_STOP_STATUS_ / errorRaised unwinding signals.
*/
IoObject *IoMessage_locals_performOn_(IoMessage *self, IoObject *locals,
                                      IoObject *target) {
    IoState *state = IOSTATE;

    // Use the iterative eval loop for message evaluation.
    // This eliminates C stack recursion for message chains —
    // only bounded recursion remains (for CFunction argument evaluation).
    if (state->currentFrame) {
        return IoMessage_locals_performOn_iterative(self, locals, target);
    }

    // No eval loop running (bootstrap only). Use a simple recursive
    // evaluator as a fallback. This is only reached during VM
    // initialization before the first eval loop is started.
    IoMessage *m = self;
    IoObject *result = target;
    IoObject *cachedTarget = target;
    IoMessageData *md;

    if (state->receivedSignal) {
        IoState_callUserInterruptHandler(IOSTATE);
    }

    do {
        if (state->showAllMessages) {
            printf("M:%s:%s:%i\n", CSTRING(IoMessage_name(m)),
                   CSTRING(IoMessage_rawLabel(m)), IoMessage_rawLineNumber(m));
        }

        md = DATA(m);

        if (md->name == state->semicolonSymbol) {
            target = cachedTarget;
            if (md->shufflePending) {
                IoMessage_opShuffleNextStatement_(m);
                if (state->errorRaised) {
                    return state->ioNil;
                }
            }
        } else {
            result = md->cachedResult;

            if (!result) {
                IoState_pushRetainPool(state);
#ifdef IOMESSAGE_INLINE_PERFORM
                if (IoObject_tag(target)->performFunc == NULL) {
                    result = IoObject_perform(target, locals, m);
                } else {
                    result =
                        IoObject_tag(target)->performFunc(target, locals, m);
                }
#else
                result = IoObject_tag(target)->performFunc(target, locals, m);
#endif
                IoState_popRetainPoolExceptFor_(state, result);

                if (state->errorRaised) {
                    return state->ioNil;
                }
            }

            target = result;

            if (state->stopStatus != MESSAGE_STOP_STATUS_NORMAL) {
                return state->returnValue;
            }
        }
    } while ((m = md->next));

    return result;
}

// getting arguments ---------------------------

int IoMessage_argCount(IoMessage *self) {
    return (int)List_size(DATA(self)->args);
}

/*cdoc Message IoMessage_assertArgCount_receiver_(self, n, receiver)
Raises an Io-level error if the message has fewer than `n` args. Named
receiver is included in the message so stack traces identify the
offending call site.
*/
void IoMessage_assertArgCount_receiver_(IoMessage *self, int n,
                                        IoObject *receiver) {
    if (List_size(DATA(self)->args) < n) {
        IoState_error_(IOSTATE, self, "[%s %s] requires %i arguments\n",
                       IoObject_name(receiver), CSTRING(DATA(self)->name), n);
    }
}

/*cdoc Message IoMessage_locals_numberArgAt_errorForType_(self, locals, n, typeName)
Shared error reporter for the typed-arg accessors below. Raises
"argument N to method 'foo' must be a <typeName>, not a '<actual>'".
Called from every IoMessage_locals_<type>ArgAt_ helper on a type
mismatch.

Raising an error does not unwind the C stack: the helper returns, and so
does the CFunction that called it, before the eval loop sees the error.
A CFunction should check errorRaised after a typed fetch and return. As
a second line of defence, after reporting a wrongly typed argument the
typed helpers hand back a harmless value of the type that was asked for
(zero, an empty Sequence, a new Date...), never the wrong object or nil,
so a CFunction that carries on finishes on that value and its result is
discarded.
*/
void IoMessage_locals_numberArgAt_errorForType_(IoMessage *self,
                                                IoObject *locals, int n,
                                                const char *typeName) {
    IoObject *v = IoMessage_locals_valueArgAt_(self, locals, n);
    IoState_error_(IOSTATE, self,
                   "argument %i to method '%s' must be a %s, not a '%s'", n,
                   CSTRING(DATA(self)->name), typeName, IoObject_name(v));
}

/*cdoc Message IoMessage_locals_numberArgAt_(self, locals, n)
Evaluates arg n in `locals` and requires the result be an IoNumber.
On mismatch, raises via the shared error helper and returns the Number
0 (see above). All typed-arg accessors below follow the same pattern.
*/
IoObject *IoMessage_locals_numberArgAt_(IoMessage *self, IoObject *locals,
                                        int n) {
    IoObject *v = IoMessage_locals_valueArgAt_(self, locals, n);

    if (!ISNUMBER(v)) {
        IoMessage_locals_numberArgAt_errorForType_(self, locals, n, "Number");
        return IONUMBER(0); // see errorForType_
    }

    return v;
}

/*cdoc Message IoMessage_locals_boolArgAt_(self, locals, n)
Evaluates arg n and coerces to a C truthy/falsey int using Io's
semantics: nil and false are 0, everything else is 1. Skips type
validation deliberately — any Io value can act as a condition.
*/
int IoMessage_locals_boolArgAt_(IoMessage *self, IoObject *locals, int n) {
    IoObject *v = IoMessage_locals_valueArgAt_(self, locals, n);

    return !ISNIL(v) && !ISFALSE(v);
}

int IoMessage_locals_intArgAt_(IoMessage *self, IoObject *locals, int n) {
    return IoNumber_asInt(IoMessage_locals_numberArgAt_(self, locals, n));
}

long IoMessage_locals_longArgAt_(IoMessage *self, IoObject *locals, int n) {
    return IoNumber_asLong(IoMessage_locals_numberArgAt_(self, locals, n));
}

/*cdoc Message IoMessage_locals_sizetArgAt_(self, locals, n)
Typed arg accessor with an extra non-negativity check — useful for
counts and lengths. A negative value raises rather than silently
wrapping to a huge unsigned quantity.
*/
size_t IoMessage_locals_sizetArgAt_(IoMessage *self, IoObject *locals, int n) {
    long v = IoNumber_asLong(IoMessage_locals_numberArgAt_(self, locals, n));

    if (v < 0) {
        IoState_error_(IOSTATE, self,
                       "IoMessage_locals_sizetArgAt_ attempt to get size_t "
                       "value from negative number %i",
                       v);
        return 0;
    }

    return v;
}

double IoMessage_locals_doubleArgAt_(IoMessage *self, IoObject *locals, int n) {
    return IoNumber_asDouble(IoMessage_locals_numberArgAt_(self, locals, n));
}

float IoMessage_locals_floatArgAt_(IoMessage *self, IoObject *locals, int n) {
    return (float)IoNumber_asDouble(
        IoMessage_locals_numberArgAt_(self, locals, n));
}

char *IoMessage_locals_cStringArgAt_(IoMessage *self, IoObject *locals, int n) {
    return CSTRING(IoMessage_locals_symbolArgAt_(self, locals, n));
}

/*cdoc Message IoMessage_locals_seqArgAt_(self, locals, n)
Typed arg accessor requiring an IoSeq (mutable or immutable). Sister
helpers cover symbols, mutable sequences, blocks, dates, messages,
lists, and maps — each wraps valueArgAt_ with an ISfoo test and a
shared error path.
*/
IoObject *IoMessage_locals_seqArgAt_(IoMessage *self, IoObject *locals, int n) {
    IoObject *v = IoMessage_locals_valueArgAt_(self, locals, n);

    if (!ISSEQ(v)) {
        IoMessage_locals_numberArgAt_errorForType_(self, locals, n, "Sequence");
        return IOSYMBOL(""); // see errorForType_
    }

    return v;
}

/*cdoc Message IoMessage_locals_valueAsStringArgAt_(self, locals, n)
Evaluates arg n and forces the result through `asString` so callers
that want a description (not strict type checking) don't need to
branch on the value's type.
*/
IoObject *IoMessage_locals_valueAsStringArgAt_(IoMessage *self,
                                               IoObject *locals, int n) {
    return IoObject_asString_(IoMessage_locals_valueArgAt_(self, locals, n),
                              self);
}

IoObject *IoMessage_locals_symbolArgAt_(IoMessage *self, IoObject *locals,
                                        int n) {
    IoObject *v = IoMessage_locals_valueArgAt_(self, locals, n);

    if (!ISSEQ(v)) {
        IoMessage_locals_numberArgAt_errorForType_(self, locals, n, "Sequence");
        return IOSYMBOL(""); // see errorForType_
    }

    return IoSeq_rawAsSymbol(v);
}

IoObject *IoMessage_locals_mutableSeqArgAt_(IoMessage *self, IoObject *locals,
                                            int n) {
    IoObject *v = IoMessage_locals_valueArgAt_(self, locals, n);

    if (!ISMUTABLESEQ(v)) {
        IoMessage_locals_numberArgAt_errorForType_(self, locals, n,
                                                   "mutable Sequence");
        return IoSeq_new(IOSTATE); // see errorForType_
    }

    return v;
}

IoObject *IoMessage_locals_blockArgAt_(IoMessage *self, IoObject *locals,
                                       int n) {
    IoObject *v = IoMessage_locals_valueArgAt_(self, locals, n);
    if (!ISBLOCK(v)) {
        IoMessage_locals_numberArgAt_errorForType_(self, locals, n, "Block");
        return IOSTATE->ioNil;  // Return early after error
    }
    return v;
}

IoObject *IoMessage_locals_dateArgAt_(IoMessage *self, IoObject *locals,
                                      int n) {
    IoObject *v = IoMessage_locals_valueArgAt_(self, locals, n);
    if (!ISDATE(v)) {
        IoMessage_locals_numberArgAt_errorForType_(self, locals, n, "Date");
        return IoDate_new(IOSTATE); // see errorForType_
    }
    return v;
}

IoObject *IoMessage_locals_messageArgAt_(IoMessage *self, IoObject *locals,
                                         int n) {
    IoObject *v = IoMessage_locals_valueArgAt_(self, locals, n);
    if (!ISMESSAGE(v)) {
        IoMessage_locals_numberArgAt_errorForType_(self, locals, n, "Message");
        return IOSTATE->nilMessage; // see errorForType_
    }
    return v;
}

IoObject *IoMessage_locals_listArgAt_(IoMessage *self, IoObject *locals,
                                      int n) {
    IoObject *v = IoMessage_locals_valueArgAt_(self, locals, n);
    if (!ISLIST(v)) {
        IoMessage_locals_numberArgAt_errorForType_(self, locals, n, "List");
        return IoList_new(IOSTATE); // see errorForType_
    }
    return v;
}

IoObject *IoMessage_locals_mapArgAt_(IoMessage *self, IoObject *locals, int n) {
    IoObject *v = IoMessage_locals_valueArgAt_(self, locals, n);
    if (!ISMAP(v)) {
        IoMessage_locals_numberArgAt_errorForType_(self, locals, n, "Map");
        return IoMap_new(IOSTATE); // see errorForType_
    }
    return v;
}

// printing

/*cdoc Message IoMessage_print(self)
Debug-style print: builds a full description UArray and sends it to
the VM's print hook. No trailing newline.
*/
void IoMessage_print(IoMessage *self) {
    UArray *ba = IoMessage_description(self);

    // printf("%s\n", UArray_asCString(ba));
    IoState_print_(IOSTATE, UArray_asCString(ba));
    UArray_free(ba);
}

/*cdoc Message IoMessage_printWithReturn(self)
As IoMessage_print but follows with a newline. Used by the REPL.
*/
void IoMessage_printWithReturn(IoMessage *self) {
    IoMessage_print(self);
    IoState_print_(IOSTATE, "\n");
}

/*cdoc Message IoMessage_description(self)
Returns a freshly allocated UArray containing the decompiled source
text of the message and every message linked via `next`. Caller owns
the UArray.
*/
UArray *IoMessage_description(IoMessage *self) {
    UArray *ba = UArray_new();
    IoMessage_appendDescriptionTo_follow_(self, ba, 1);
    return ba;
}

/*cdoc Message IoMessage_descriptionJustSelfAndArgs(self)
Like IoMessage_description but stops at `self`'s args — does not
follow the next chain. Useful for rendering a single call site in a
stack trace without dumping the rest of its expression.
*/
UArray *IoMessage_descriptionJustSelfAndArgs(IoMessage *self) {
    UArray *ba = UArray_new();
    IoMessage_appendDescriptionTo_follow_(self, ba, 0);
    return ba;
}

IO_METHOD(IoMessage, asString) {
    /*doc Message asString
    Same as code().
    */

    return IoMessage_descriptionString(self, locals, m);
}

/*cdoc Message IoMessage_appendDescriptionTo_follow_(self, ba, follow)
Core printer. Appends the message name, optionally followed by
"(arg1, arg2, ...)" built via recursive calls, then either stops
(follow=0) or walks the `next` chain inserting spaces between
messages and newlines between semicolon-terminated statements.
*/
void IoMessage_appendDescriptionTo_follow_(IoMessage *self, UArray *ba,
                                           int follow) {
    do {
        IoMessageData *data = DATA(self);

        // A name holding a non-ASCII character (a string literal such as
        // "é") is stored wide; its bytes are not a C string.
        UArray_append_(ba, IoSeq_rawUArray(data->name));

        {
            size_t i, max = List_size(DATA(self)->args);

            if (max > 0) {
                UArray_appendCString_(ba, "(");

                for (i = 0; i < max; i++) {
                    IoMessage *arg = List_at_(DATA(self)->args, i);
                    IoMessage_appendDescriptionTo_follow_(arg, ba, 1);

                    if (i != max - 1) {
                        UArray_appendCString_(ba, ", ");
                    }
                }

                UArray_appendCString_(ba, ")");
            }
        }

        if (!follow) {
            return;
        }

        if (DATA(self)->next && DATA(self)->name != IOSTATE->semicolonSymbol)
            UArray_appendCString_(ba, " ");
        if (DATA(self)->name == IOSTATE->semicolonSymbol)
            UArray_appendCString_(ba, "\n");
    } while ((self = DATA(self)->next));
}

//  methods ---------------------------------------------------

IO_METHOD(IoMessage, clone) {
    /*doc Message clone
    Returns a Message that is a deep copy of the receiver.
    */

    return IoMessage_deepCopyOf_(self);
}

IO_METHOD(IoMessage, protoName) {
    /*doc Message name
    Returns the name of the receiver.
    */

    IoObject *s = DATA(self)->name;
    return s;
}

IO_METHOD(IoMessage, protoSetName) {
    /*doc Message setName(aString)
    Sets the name of the receiver. Returns self.
    */
    IoSymbol *value = IoMessage_locals_symbolArgAt_(m, locals, 0);
    if (IOSTATE->errorRaised) return IONIL(self);
    IoMessage_rawSetName_(self, value);
    // IoMessage_cacheIfPossible(self);
    return self;
}

IO_METHOD(IoMessage, descriptionString) {
    /*doc Message code
    Returns a String containing a decompiled code representation of the
    receiver.
    */

    UArray *ba =
        IoMessage_description(self); /* me must io_free the returned UArray */
    return IoState_symbolWithUArray_copy_(IOSTATE, ba, 0);
}

// next -------------------------

IO_METHOD(IoMessage, next) {
    /*doc Message next
    Returns the next message in the message chain or nil if there is no next
    message.
    */

    return DATA(self)->next ? (IoObject *)DATA(self)->next : IONIL(self);
}

IoMessage *IoMessage_rawNext(IoMessage *self) { return DATA(self)->next; }

IO_METHOD(IoMessage, setNext) {
    /*doc Message setNext(aMessageOrNil)
    Sets the next message in the message chain to aMessage (not a copy
    of it), or removes the next message if aMessage is nil. Returns self.
    */

    IoObject *v = IoMessage_locals_valueArgAt_(m, locals, 0);
    IOASSERT(ISMESSAGE(v) || ISNIL(v), "argument must be Message or Nil");

    if (ISNIL(v)) {
        v = NULL;
    }

    IoMessage_rawSetNext_(self, v);
    return self;
}

/*cdoc Message IoMessage_rawSetNext_(self, m)
Sets the `next` pointer with IOREF retention; NULL clears it. If
IOMESSAGE_HASPREV is defined, also updates the reverse link on `m`
so parent-lookup stays consistent. Called from the parser and
opShuffler to splice chain nodes without running perform.
*/
void IoMessage_rawSetNext_(IoMessage *self, IoMessage *m) {
    DATA(self)->next = m ? IOREF(self, m) : NULL;

#ifdef IOMESSAGE_HASPREV
    if (m) {
        DATA(m)->previous = self; // no barrier: previous is not marked
    }
#endif
}

IO_METHOD(IoMessage, isEOL) {
    /*doc Message isEndOfLine
    Returns true if the message marks the end of the line. A ';' message.
    */

    return IOBOOL(self, IoMessage_rawIsEOL(self));
}

/*cdoc Message IoMessage_rawIsEOL(self)
True when the message is the synthesised ";" statement separator.
Uses pointer identity against the interned semicolonSymbol rather
than a strcmp, so it's free.
*/
int IoMessage_rawIsEOL(IoMessage *self) {
    return IoMessage_name(self) == IOSTATE->semicolonSymbol;
}

/*cdoc Message IoMessage_rawNextIgnoreEOLs(self)
Walks `next` past any number of ";" EOL nodes and returns the first
non-EOL message. Used by code that wants the next "real" action
without caring about statement boundaries.
*/
IoMessage *IoMessage_rawNextIgnoreEOLs(IoMessage *self) {
    IoMessage *next = IoMessage_rawNext(self);

    while (next && IoMessage_rawIsEOL(next)) {
        next = IoMessage_rawNext(next);
    }

    return next;
}

IO_METHOD(IoMessage, nextIgnoreEOLs) {
    /*doc Message nextIgnoreEndOfLines
    Returns the next message in the message chain which is not an
    EndOfLine or nil if there is no next message.
    */

    IoMessage *next = IoMessage_rawNextIgnoreEOLs(self);
    return next ? next : IONIL(self);
}

/*cdoc Message IoMessage_rawLastBeforeEOL(self)
Walks `next` until the next message is an EOL (or chain end) and
returns the message just before that. Used to rewrite statement-local
tails without crossing a `;` boundary.
*/
IoMessage *IoMessage_rawLastBeforeEOL(IoMessage *self) {
    IoMessage *last = self;
    IoMessage *next;

    while ((next = IoMessage_rawNext(last))) {
        if (IoMessage_rawIsEOL(next)) {
            break;
        }
        last = next;
    }

    return last;
}

IO_METHOD(IoMessage, lastBeforeEOL) {
    /*doc Message lastBeforeEndOfLine
    Returns the last message in the chain before the EndOfLine or nil.
    */

    return IoMessage_rawLastBeforeEOL(self);
}

/*cdoc Message IoMessage_rawLast(self)
Walks to the last message in the chain. O(n); used by code that needs
to append to an existing chain.
*/
IoMessage *IoMessage_rawLast(IoMessage *self) {
    IoMessage *last = self;
    IoMessage *next;

    while ((next = IoMessage_rawNext(last))) {
        last = next;
    }

    return last;
}

IO_METHOD(IoMessage, last) {
    /*doc Message last
    Returns the last message in the chain.
    */

    return IoMessage_rawLast(self);
}

// previous -------------------------

IO_METHOD(IoMessage, previous) {
    /*doc Message previous
    Returns the previous message in the message chain or Nil if there is no
    previous message.
    */

#ifdef IOMESSAGE_HASPREV
    return DATA(self)->previous ? (IoObject *)DATA(self)->previous
                                : IONIL(self);
#else
    return IONIL(self);
#endif
}

IoMessage *IoMessage_rawPrevious(IoMessage *self) {
#ifdef IOMESSAGE_HASPREV
    return DATA(self)->previous;
#else
    return IONIL(self);
#endif
}

IO_METHOD(IoMessage, setPrevious) {
    /*doc Message setPrevious(aMessageOrNil)
    Sets the previous message in the message chain to a deep copy of
    aMessage or it removes the previous message if aMessage is Nil.
    */

    IoObject *v = IoMessage_locals_valueArgAt_(m, locals, 0);
    IOASSERT(ISMESSAGE(v) || ISNIL(v), "argument must be Message or Nil");

    if (ISNIL(v)) {
        v = NULL;
    }

    IoMessage_rawSetPrevious(self, v);

    return self;
}

/*cdoc Message IoMessage_rawSetPrevious(self, m)
Sets the reverse `previous` link under IOMESSAGE_HASPREV builds, with
an IOREF retain and the symmetric forward wiring on `m`. A no-op when
the reverse-chain feature is disabled at compile time.
*/
void IoMessage_rawSetPrevious(IoMessage *self, IoMessage *m) {
#ifdef IOMESSAGE_HASPREV
    DATA(self)->previous = m ? IOREF(self, m) : NULL;

    if (m) {
        IOSET(m, DATA(m)->next, self);
    }
#endif
}

// ------------------------------------------------------

IO_METHOD(IoMessage, argAt) {
    /*doc Message argAt(indexNumber)
    Returns Message object for the specified argument or Nil if none exists.
    */

    int index = IoNumber_asInt(IoMessage_locals_numberArgAt_(m, locals, 0));
    if (IOSTATE->errorRaised) return IONIL(self);
    IoObject *v = List_at_(DATA(self)->args, index);
    return v ? v : IONIL(self);
}

IO_METHOD(IoMessage, arguments) {
    /*doc Message arguments
    Returns a list of the message objects that act as the
    receiver's arguments. Modifying this list will not alter the actual
    list of arguments. Use the arguments_() method to do that.
    */

    IoList *argsList = IoList_new(IOSTATE);
    IoList_rawAddBaseList_(argsList, DATA(self)->args);
    return argsList;
}

IO_METHOD(IoMessage, setArguments) {
    /*doc Message setArguments(aListOfMessages)
    Sets the arguments of the receiver to the messages in
    aListOfMessages (not copies of them). Returns self.
    */

    IoList *ioList = IoMessage_locals_listArgAt_(m, locals, 0);
    if (IOSTATE->errorRaised) return IONIL(self);
    List *newArgs = IoList_rawList(ioList);

    LIST_FOREACH(
        newArgs, i, argMessage,

        if (!ISMESSAGE((IoMessage *)argMessage)) {
            IoState_error_(
                IOSTATE, m,
                "arguments_() takes a list containing only Message objects");
            return IONIL(self);
        });

    List_removeAll(DATA(self)->args);

    LIST_FOREACH(
        newArgs, i, argMessage,
        List_append_(DATA(self)->args, IOREF(self, (IoMessage *)argMessage)););

    return self;
}

IO_METHOD(IoMessage, appendArg) {
    /*doc Message appendArg(aMessage)
    Adds aMessage to the argument list of receiver. Examples:
    <pre>
    Io> message(a) appendArg(message(b))
    ==> a(b)

    Io> message(a(1,2)) appendArg(message(3))
    ==> a(1, 2, 3)
    </pre>
    */

    IoMessage *msg = IoMessage_locals_messageArgAt_(m, locals, 0);
    if (IOSTATE->errorRaised) return IONIL(self);
    IoMessage_addArg_(self, msg);
    return self;
}

IO_METHOD(IoMessage, appendCachedArg) {
    /*doc Message appendCachedArg(aValue)
    Adds aValue to the argument list of receiver as a cachedResult.
    */

    IoObject *v = IoMessage_locals_valueArgAt_(m, locals, 0);
    IoMessage_addCachedArg_(self, v);
    return self;
}

IO_METHOD(IoMessage, argCount_) {
    /*doc Message argCount
    Returns the number of arguments this message has. A faster way to do, msg
    arguments size. Examples, <pre> Io> message(a(1,2,3)) argCount
    ==> 3

    Io> message(a) argCount
    ==> 0
    </pre>
    */

    return IONUMBER(IoMessage_argCount(self));
}

IO_METHOD(IoMessage, fromString) {
    /*doc Message fromString(aString)
    Returns a new Message object for the compiled(but not executed)
    result of aString.
    */

    IoSymbol *string = IoMessage_locals_symbolArgAt_(m, locals, 0);
    if (IOSTATE->errorRaised) return IONIL(self);
    IoSymbol *label = DATA(m)->label;

    if (IoMessage_argCount(m) > 1) {
        label = IoMessage_locals_symbolArgAt_(m, locals, 1);
        if (IOSTATE->errorRaised) return IONIL(self);
    }

    return IoMessage_newFromSeq_labelSymbol_lazy_(IOSTATE, string, label, 0);
}

IO_METHOD(IoMessage, cachedResult) {
    /*doc Message cachedResult
    Returns the cached result of the Message or Nil if there is none.
    */

    return (DATA(self)->cachedResult ? DATA(self)->cachedResult : IONIL(self));
}

IO_METHOD(IoMessage, setCachedResult) {
    /*doc Message setCachedResult(anObject)
    Sets the cached result of the message. Returns self.
    */
    IoObject *v = IoMessage_locals_valueArgAt_(m, locals, 0);
    IoMessage_rawSetCachedResult_(self, v);
    return self;
}

IO_METHOD(IoMessage, removeCachedResult) {
    /*doc Message removeCachedResult
    Removes the cached result of the Message.
    */
    IoMessage_rawSetCachedResult_(self, 0x0);
    return self;
}

IO_METHOD(IoMessage, hasCachedResult) {
    /*doc Message hasCachedResult
    Returns true if there is a cached result. Nil is a valid cached result.
    */

    return IOBOOL(self, IoMessage_rawCachedResult(self) != NULL);
}

IO_METHOD(IoMessage, argsEvaluatedIn) {
    /*doc Message argsEvaluatedIn(anObject)
    Returns a List containing the argument messages evaluated in the
    context of anObject.
    */

    IoObject *context = IoMessage_locals_valueArgAt_(m, locals, 0);
    IoList *args = IoList_new(IOSTATE);
    int i;

    for (i = 0; i < List_size(DATA(self)->args); i++) {
        IoObject *arg = IoMessage_locals_valueArgAt_(self, context, i);
        IoList_rawAppend_(args, arg);
    }
    return args;
}

IO_METHOD(IoMessage, evaluatedArgs) {
    /*doc Message evaluatedArgs
    Returns a List containing the argument messages evaluated in the context.
    */

    IoList *args = IoList_new(IOSTATE);
    int i;

    for (i = 0; i < List_size(DATA(self)->args); i++) {
        IoObject *arg = IoMessage_locals_valueArgAt_(self, locals, i);
        IoList_rawAppend_(args, arg);
    }

    return args;
}

// ------------------------------

/*
IoSymbol *IoMessage_name(IoMessage *self)
{
        return DATA(self)->name;
}
*/

IoSymbol *IoMessage_rawLabel(IoMessage *self) { return DATA(self)->label; }

List *IoMessage_rawArgs(IoMessage *self) { return DATA(self)->args; }

/*cdoc Message IoMessage_rawArgAt_(self, n)
Returns the nth arg sub-message with a stackRetain so it stays alive
for the duration of the current retain pool. Returns NULL if n is
out of range — callers must check.
*/
IoMessage *IoMessage_rawArgAt_(IoMessage *self, int n) {
    IoMessage *result = List_at_(DATA(self)->args, n);
    IoState_stackRetain_(IOSTATE, result);
    return result;
}

/*cdoc Message IoMessage_addArg_(self, m)
Appends `m` to the args List with an IOREF retain. The one primitive
every tree builder (parser, opShuffler, C extensions) ultimately
calls through.
*/
void IoMessage_addArg_(IoMessage *self, IoMessage *m) {
    List_append_(DATA(self)->args, IOREF(self, m));
}

// -------------------------------

/*cdoc Message IoMessage_asMinimalStackEntryDescription(self)
Formats a message as "file:line name" for a single stack-trace entry.
Used by the error/backtrace path to render frames without dumping the
full message tree.
*/
UArray *IoMessage_asMinimalStackEntryDescription(IoMessage *self) {
    IoSymbol *name = IoMessage_name(self);
    IoSymbol *label = IoMessage_rawLabel(self);
    int lineNumber = IoMessage_rawLineNumber(self);
    return UArray_newWithFormat_("%s:%i %s", CSTRING(label), lineNumber,
                                 CSTRING(name));
}

/*cdoc Message IoMessage_foreachArgs(self, receiver, indexSlotName, valueSlotName, doMessage)
Parses the arg list of a `foreach`-style call into its three logical
pieces (optional index slot name, value slot name, body message). If
fewer than two args are present it reports the count error via
assertArgCount and bails out with NULLs, since IoState_error_ no
longer longjmps and the caller must not continue into the arg-access
code.
*/
void IoMessage_foreachArgs(IoMessage *self, IoObject *receiver,
                           IoSymbol **indexSlotName, IoSymbol **valueSlotName,
                           IoMessage **doMessage) {
    int offset;

    IoMessage_assertArgCount_receiver_(self, 2, receiver);

    // IoState_error_ no longer longjmps — it returns normally.
    // Must bail out before accessing args that may not exist.
    if (IOSTATE->errorRaised) {
        *indexSlotName = NULL;
        *valueSlotName = NULL;
        *doMessage = NULL;
        return;
    }

    if (IoMessage_argCount(self) > 2) {
        *indexSlotName = IoMessage_name(IoMessage_rawArgAt_(self, 0));
        offset = 1;
    } else {
        *indexSlotName = NULL; // IONIL(self);
        offset = 0;
    }

    *valueSlotName = IoMessage_name(IoMessage_rawArgAt_(self, 0 + offset));
    *doMessage = IoMessage_rawArgAt_(self, 1 + offset);
}

/*cdoc Message IoMessage_asMessageWithEvaluatedArgs(self, locals, m)
Returns a copy of `self` whose args have been evaluated (in the sender
context, or an optional explicit context arg from `m`) and stashed as
cachedResults so the caller can hand the resulting message off without
triggering re-evaluation. If the tree is already fully constant the
original is returned directly (no copy needed).
*/
IoMessage *IoMessage_asMessageWithEvaluatedArgs(IoMessage *self,
                                                IoObject *locals,
                                                IoMessage *m) {
    /*doc Message asMessageWithEvaluatedArgs(optionalContext)
          Returns a copy of receiver with arguments evaluated in the context of
       sender if optionalContext is nil.
          */
    IoState *state = IOSTATE;
    IoMessage *sendMessage;
    int i, max = IoMessage_argCount(self);
    IoObject *context = locals;

    if (IoMessage_argCount(m) > 0) {
        context = IoMessage_locals_valueArgAt_(m, locals, 0);
    }

    if (!IoMessage_needsEvaluation(self)) {
        return self;
    }

    sendMessage = IoMessage_newWithName_(state, IoMessage_name(self));
    for (i = 0; i < max; i++) {
        IoMessage *arg = IoMessage_rawArgAt_(self, i);
        IoObject *result = IoMessage_locals_performOn_(arg, context, context);
        IoMessage_setCachedArg_to_(sendMessage, i, result);
    }

    return sendMessage;
}
