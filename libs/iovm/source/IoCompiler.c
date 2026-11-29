
// metadoc Compiler category Core
// metadoc Compiler copyright Steve Dekorte 2002
// metadoc Compiler license BSD revised
/*metadoc Compiler description
Contains methods related to the compiling code.
*/

/*cmetadoc Compiler description
Thin Io-facing facade over the C lexer (IoLexer) and the C recursive-
descent parser (IoMessage_parser). Exposes three Io-visible entry
points — tokensForString, messageForString, messageForString2 — that
run a source string through IoLexer_lex, surface any errorToken as an
Io "compile error" Exception, and either hand back a list of token
description objects or the root IoMessage of the parsed chain. The
Compiler proto itself is just a slot-holder; there is no compiled
bytecode representation in Io, so "compiling" means producing a
message tree.
*/

#include "IoCompiler.h"
#include "IoNumber.h"
#include "IoMessage_parser.h"
#include "IoLexer.h"
#include "IoToken.h"
#include "IoList.h"

/*cdoc Compiler IoCompiler_proto(state)
Creates the Compiler proto (a plain IoObject, not a tagged primitive)
and installs the Io-visible method table. Called once during IoState
init. A type slot is stamped so Compiler objects identify themselves
the way the rest of the VM expects.
*/
IoObject *IoCompiler_proto(void *state) {
    IoMethodTable methodTable[] = {
        {"tokensForString", IoObject_tokensForString},
        //{"messageForTokens", IoObject_messageForTokens},
        {"messageForString", IoObject_messageForString},
        {"messageForString2", IoObject_messageForString2},
        {NULL, NULL},
    };

    IoObject *self = IoObject_new(state);
    IoObject_setSlot_to_(self, IOSYMBOL("type"), IOSYMBOL("Compiler"));
    IoObject_addMethodTable_(self, methodTable);

    return self;
}

IO_METHOD(IoObject, tokensForString) {
    /*doc Compiler tokensForString(aString)
    Returns a list of token objects lexed from the input string.
    */

    IoSymbol *text = IoMessage_locals_seqArgAt_(m, locals, 0);
    if (IOSTATE->errorRaised) return IONIL(self);
    IoList *tokensList = IoList_new(IOSTATE);
    IoLexer *lexer = IoLexer_new();
    IoSymbol *name = IOSYMBOL("name");
    IoSymbol *line = IOSYMBOL("line");
    IoSymbol *character = IOSYMBOL("character");
    IoSymbol *type = IOSYMBOL("type");

    IoLexer_string_(lexer, CSTRING(text));
    IoLexer_lex(lexer);

    if (IoLexer_errorToken(lexer)) {
        IoSymbol *errorString = IOSYMBOL(IoLexer_errorDescription(lexer));
        IoLexer_free(lexer);
        IoState_error_(IOSTATE, NULL, "compile error: %s",
                       CSTRING(errorString));
        return IONIL(self);
    } else {
        IoToken *t;

        while ((t = IoLexer_pop(lexer))) {
            IoObject *tokenObject = IoObject_new(IOSTATE);

            IoObject_setSlot_to_(tokenObject, name, IOSYMBOL(IoToken_name(t)));
            IoObject_setSlot_to_(tokenObject, line,
                                 IONUMBER(IoToken_lineNumber(t)));
            IoObject_setSlot_to_(tokenObject, character,
                                 IONUMBER(IoToken_charNumber(t)));
            IoObject_setSlot_to_(tokenObject, type,
                                 IOSYMBOL(IoToken_typeName(t)));

            IoList_rawAppend_(tokensList, tokenObject);
        }
    }

    IoLexer_free(lexer);

    return tokensList;
}

IO_METHOD(IoObject, messageForTokens) {
    /*doc Compiler messageForTokens(aList)
    Returns the compiled message object for the given token list.
    */

    return m;
}

IO_METHOD(IoObject, messageForString) {
    /*doc Compiler messageForString(aString, optionalLabelString)
    Returns the compiled message object for aString.
    */

    IoSymbol *string = IoMessage_locals_seqArgAt_(m, locals, 0);
    if (IOSTATE->errorRaised) return IONIL(self);
    IoSymbol *label = IoMessage_rawLabel(m);

    if (IoMessage_argCount(m) > 1) {
        label = IoMessage_locals_symbolArgAt_(m, locals, 1);
        if (IOSTATE->errorRaised) return IONIL(self);
    }

    return IoMessage_newFromSeq_labelSymbol_lazy_(IOSTATE, (IoSeq *)string,
                                                  (IoSymbol *)label, 0);
}

IO_METHOD(IoObject, messageForString2) {
    /*doc Compiler messageForString2(aString)
    Returns the compiled message object for aString. (Runs raw string against
    lexer directly.)
    */

    char *text = IoMessage_locals_cStringArgAt_(m, locals, 0);
    if (IOSTATE->errorRaised) return IONIL(self);
    IoLexer *lexer;
    IoMessage *msg;

    if (IOSTATE->errorRaised) return IONIL(self);

    lexer = IoLexer_new();
    IoLexer_string_(lexer, text);
    IoLexer_lex(lexer);

    msg = IoMessage_newParse(IOSTATE, lexer);

    IoLexer_free(lexer);
    return msg;
}
