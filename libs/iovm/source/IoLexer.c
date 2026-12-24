/*
Copyright (c) 2003, Steve Dekorte
All rights reserved. See _BSDLicense.txt.

Aug 2004 - removed {} from op chars
- changed identifier to stop after 1 colon
*/

/*cmetadoc Lexer description
Hand-written UTF-8 aware tokenizer that turns an Io source string into
a List of IoTokens. The lexer is driven by IoLexer_lex which kicks off
a recursive IoLexer_readMessage loop; each sub-reader (readIdentifier,
readOperator, readNumber, readQuote, readComment, ...) uses a
position-saving pushPos / popPos / popPosBack convention to implement
try-then-backtrack parsing without a separate parse state. Emitted
tokens are appended both to the flat tokenStream List (parallel
consumption order by the parser) and chained via nextToken links
inside IoToken itself. Nested `/ *...* /` comments, triple-quoted
strings, hex and decimal literals with exponents, backslash line
continuations, and synthesised group-name tokens for `[...]` and
`{...}` are all handled here. The parser in IoMessage_parser.c pops
tokens off the stream and routes them through IoMessage_ifPossibleCache
Token_.
*/

#include "IoLexer.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stddef.h>

//#define LEXER_DEBUG
//#define LEXER_DEBUG_TOKENS
//#define TEST_INLINE inline
#define TEST_INLINE

static IoToken *IoLexer_currentToken(IoLexer *self) {
    return List_top(self->tokenStream);
}

/*cdoc Lexer IoLexer_new(void)
Allocates a fresh IoLexer with an empty source buffer, the two
position/token backtrack stacks, and the tokenStream and charLineIndex
Lists. The lexer is not an IoObject; it is owned and freed by whoever
kicked off compilation (IoMessage_newFromText_labelSymbol_ or the
Compiler methods in IoCompiler.c).
*/
IoLexer *IoLexer_new(void) {
    IoLexer *self = (IoLexer *)io_calloc(1, sizeof(IoLexer));
    self->s = (char *)io_calloc(1, 1);
    self->s[0] = 0;
    self->posStack = Stack_new();
    self->tokenStack = Stack_new();
    self->tokenStream = List_new();
    self->droppedTokens = List_new();
    self->charLineIndex = List_new();
    return self;
}

/*cdoc Lexer IoLexer_free(self)
Clears all emitted tokens (each freed via IoToken_free), then releases
the source buffer, the two backtrack stacks, the charLineIndex, and
any cached error description. Safe to call multiple times on a lexer
that has been reused via IoLexer_string_ + IoLexer_lex.
*/
void IoLexer_free(IoLexer *self) {
    IoLexer_clear(self);
    io_free(self->s);
    Stack_free(self->posStack);
    Stack_free(self->tokenStack);
    List_free(self->tokenStream);
    List_free(self->droppedTokens);
    List_free(self->charLineIndex);
    if (self->errorDescription)
        io_free(self->errorDescription);
    io_free(self);
}

/*cdoc Lexer IoLexer_errorDescription(self)
Formats the current errorToken into a printable "<message> on line N
character M" string for display by the caller. The buffer is allocated
on first use and reused across calls, so the returned pointer is stable
for the lexer's lifetime.
*/
char *IoLexer_errorDescription(IoLexer *self) {
    IoToken *et = IoLexer_errorToken(self);

    if (!self->errorDescription) {
        self->errorDescription = io_calloc(1, 1024);
        self->errorDescription[0] = 0;
    }

    if (et) {
        sprintf(self->errorDescription, "\"%s\" on line %i character %i",
                et->error, IoToken_lineNumber(et), IoToken_charNumber(et));
    }

    return self->errorDescription;
}

/*cdoc Lexer IoLexer_buildLineIndex(self)
Scans the source text once and appends a pointer to the start of each
line (plus the trailing sentinel) into charLineIndex. IoLexer_current
LineNumber then does near-constant-time "which line is this offset on"
lookups via a hint-based scan rather than re-counting newlines from
the start.
*/
void IoLexer_buildLineIndex(IoLexer *self) {
    char *s = self->s;

    List_removeAll(self->charLineIndex);

    List_append_(self->charLineIndex, s);

    while (*s) {
        if (*s == '\n') {
            List_append_(self->charLineIndex, s);
        }
        s++;
    }

    List_append_(self->charLineIndex, s);
    self->lineHint = 0;
}

// next/prev character ------------------------

#define UTF8_SEQLEN(c)                                                         \
    ((c) < 0x80   ? 1                                                          \
     : (c) < 0xe0 ? 2                                                          \
     : (c) < 0xf0 ? 3                                                          \
     : (c) < 0xf8 ? 4                                                          \
     : (c) < 0xfc ? 5                                                          \
     : (c) < 0xfe ? 6                                                          \
                  : 1)
#define INVALID_CHAR 0xfffe

/*cdoc Lexer _IoLexer_DecodeUTF8(s)
Decodes one UTF-8 sequence (1-6 bytes per RFC 3629 plus the legacy
5/6-byte extensions) into a uchar_t code point. Validates continuation
bytes and the disallowed-overlong ranges; returns INVALID_CHAR on
malformed input. Used only by IoLexer_nextChar / IoLexer_prevChar.
*/
static uchar_t _IoLexer_DecodeUTF8(const unsigned char *s) {
    if (*s < 0x80)
        return *s;
    else if (*s < 0xc2)
        return INVALID_CHAR;
    else if (*s < 0xe0) {
        if (!((s[1] ^ 0x80) < 0x40))
            return INVALID_CHAR;
        return ((uchar_t)(s[0] & 0x1f) << 6) | (uchar_t)(s[1] ^ 0x80);
    } else if (*s < 0xf0) {
        if (!((s[1] ^ 0x80) < 0x40 && (s[2] ^ 0x80) < 0x40 &&
              (s[0] >= 0xe1 || s[1] >= 0xa0)))
            return INVALID_CHAR;
        return ((uchar_t)(s[0] & 0x0f) << 12) | ((uchar_t)(s[1] ^ 0x80) << 6) |
               (uchar_t)(s[2] ^ 0x80);
    } else if (*s < 0xf8) {
        if (!((s[1] ^ 0x80) < 0x40 && (s[2] ^ 0x80) < 0x40 &&
              (s[3] ^ 0x80) < 0x40 && (s[0] >= 0xf1 || s[1] >= 0x90)))
            return INVALID_CHAR;
        return ((uchar_t)(s[0] & 0x07) << 18) | ((uchar_t)(s[1] ^ 0x80) << 12) |
               ((uchar_t)(s[2] ^ 0x80) << 6) | (uchar_t)(s[3] ^ 0x80);
    } else if (*s < 0xfc) {
        if (!((s[1] ^ 0x80) < 0x40 && (s[2] ^ 0x80) < 0x40 &&
              (s[3] ^ 0x80) < 0x40 && (s[4] ^ 0x80) < 0x40 &&
              (s[0] >= 0xf9 || s[1] >= 0x88)))
            return INVALID_CHAR;
        return ((uchar_t)(s[0] & 0x03) << 24) | ((uchar_t)(s[1] ^ 0x80) << 18) |
               ((uchar_t)(s[2] ^ 0x80) << 12) | ((uchar_t)(s[3] ^ 0x80) << 6) |
               (uchar_t)(s[4] ^ 0x80);
    } else if (*s < 0xfe) {
        if (!((s[1] ^ 0x80) < 0x40 && (s[2] ^ 0x80) < 0x40 &&
              (s[3] ^ 0x80) < 0x40 && (s[4] ^ 0x80) < 0x40 &&
              (s[5] ^ 0x80) < 0x40 && (s[0] >= 0xfd || s[1] >= 0x84)))
            return INVALID_CHAR;
        return ((uchar_t)(s[0] & 0x01) << 30) | ((uchar_t)(s[1] ^ 0x80) << 24) |
               ((uchar_t)(s[2] ^ 0x80) << 18) | ((uchar_t)(s[3] ^ 0x80) << 12) |
               ((uchar_t)(s[4] ^ 0x80) << 6) | (uchar_t)(s[5] ^ 0x80);
    } else
        return INVALID_CHAR;
}

/*cdoc Lexer IoLexer_nextChar(self)
Advances `current` past one code point and returns it. Fast path for
ASCII (no decode, single byte). For multi-byte sequences, runs
_IoLexer_DecodeUTF8 and advances by the sequence length; returns 0 on
end-of-input or invalid UTF-8 so the caller can treat it as a stop
signal.
*/
TEST_INLINE uchar_t IoLexer_nextChar(IoLexer *self) {
    unsigned char c = (unsigned char)*(self->current);
    int seqlen, i;
    uchar_t uch;

    if (c == 0) {
        return 0;
    } else if (c < 0x80) {
        self->current++;
        return c;
    }

    seqlen = UTF8_SEQLEN(c);

    for (i = 0; i < seqlen; i++) {
        if (self->current[i] == 0) {
            // XXX: invalid or incomplete sequence
            return 0;
        }
    }

    uch = _IoLexer_DecodeUTF8((unsigned char *)self->current);

    if (uch == INVALID_CHAR) {
        return 0;
    }

    self->current += seqlen;
    return uch;
}

/*cdoc Lexer IoLexer_prevChar(self)
Steps `current` back to the previous code point by walking backwards
over up to six continuation bytes until a non-continuation byte is
found. The counterpart to nextChar, used by the try-then-backtrack
predicates to un-consume a character when a match fails.
*/
TEST_INLINE uchar_t IoLexer_prevChar(IoLexer *self) {
    uchar_t uch;
    int len;

    for (len = 1; len <= 6 && self->current - len > self->s; len++) {
        unsigned char c = *(unsigned char *)(self->current - len);
        if (c < 0x80 || c >= 0xc2)
            break;
    }

    self->current -= len;
    uch = _IoLexer_DecodeUTF8((unsigned char *)self->current);
    if (uch == INVALID_CHAR)
        return 0;

    return uch;
}

TEST_INLINE char *IoLexer_current(IoLexer *self) { return self->current; }

TEST_INLINE int IoLexer_onNULL(IoLexer *self) {
    return (*(self->current) == 0);
}

// ------------------------------------------

/*cdoc Lexer IoLexer_currentLineNumberOld(self)
Legacy O(n) line-number calculator that rescans from the start of the
source counting newlines. Retained for cross-checking during debugging;
the production path uses IoLexer_currentLineNumber.
*/
size_t IoLexer_currentLineNumberOld(IoLexer *self) {
    size_t lineNumber = 1;
    char *s = self->s;

    while (s < self->current) {
        if (*s == '\n') {
            lineNumber++;
        }

        s++;
    }

    return lineNumber;
}

/*cdoc Lexer IoLexer_currentLineNumber(self)
Near-constant-time line-number lookup using charLineIndex. Starts from
the previously stored `lineHint` and walks forward or backward a few
steps until the hint bracket covers `current`. Because token emission
is monotonic, the average distance walked per call is ~1. The hint
is updated in place so successive queries are even cheaper.
*/
TEST_INLINE size_t IoLexer_currentLineNumber(IoLexer *self) {
    // this should be even faster than a binary search
    // since almost all results are very close to the last

    List *index = self->charLineIndex;
    size_t line = self->lineHint;
    size_t numLines = List_size(index);
    void *current = (void *)self->current;

    if (current < List_at_(index, line)) {
        // walk down lines until char is bigger than one
        while (line > 0 && !(current > List_at_(index, line))) {
            line--;
        }
        line++;
    } else {
        // walk up lines until char is less than or equal to one
        while (line < numLines && !(current <= List_at_(index, line))) {
            line++;
        }
    }

    self->lineHint = line;

    /*
    {
            size_t realLine = IoLexer_currentLineNumberOld(self);

            if (line != realLine)
            {
                    printf("mismatch on currentLine %i != %i\n", (int)line,
    (int)realLine);
            }
    }
    */
    // Lines are 1-based. When `current` is at the very first character
    // (before readSymbol has advanced it), the search returns 0 — but the
    // first line is line 1.
    return line == 0 ? 1 : line;
}

/*cdoc Lexer IoLexer_clear(self)
Frees every emitted IoToken (and those popPosBack dropped), empties the backtrack stacks, rewinds
`current` to the start of the source, and clears the error state.
Called at the top of IoLexer_lex so the lexer can be reused across
compilations of different source strings.
*/
void IoLexer_clear(IoLexer *self) {
    LIST_FOREACH(self->tokenStream, i, t, IoToken_free((IoToken *)t));
    List_removeAll(self->tokenStream);
    LIST_FOREACH(self->droppedTokens, i, t, IoToken_free((IoToken *)t));
    List_removeAll(self->droppedTokens);

    Stack_clear(self->posStack);
    Stack_clear(self->tokenStack);

    self->current = self->s;
    self->resultIndex = 0;
    self->maxChar = 0;
    self->errorToken = NULL;
}

IoToken *IoLexer_errorToken(IoLexer *self) { return self->errorToken; }

// lexing -------------------------------------

/*cdoc Lexer IoLexer_string_(self, string)
Replaces the source buffer with a copy of `string`, resets `current`
to its start, and rebuilds the line index so currentLineNumber is
ready. Must be called before IoLexer_lex.
*/
void IoLexer_string_(IoLexer *self, const char *string) {
    self->s = strcpy((char *)io_realloc(self->s, strlen(string) + 1), string);
    self->current = self->s;
    IoLexer_buildLineIndex(self);
}

/*cdoc Lexer IoLexer_printLast_(self, max)
Debug helper: prints up to `max` bytes of source starting at `maxChar`
(the furthest forward the lexer has reached). Useful for pinpointing
where backtracking last saw good input after a lex failure.
*/
void IoLexer_printLast_(IoLexer *self, int max) {
    char *s = self->s + self->maxChar;
    int i;

    for (i = 0; i < max && s[i]; i++) {
        putchar(s[i]);
    }
}

// --- token and character position stacks ---

char *IoLexer_lastPos(IoLexer *self) { return Stack_top(self->posStack); }

/*cdoc Lexer IoLexer_pushPos(self)
Saves the current character position and token-stream size on the
parallel posStack / tokenStack so a speculative lexing attempt can be
undone via IoLexer_popPosBack. Also updates `maxChar` — the furthest
byte the lexer has ever reached — which is used for error reporting
when lexing dies in a dead end.
*/
TEST_INLINE void IoLexer_pushPos(IoLexer *self) {
    intptr_t index = self->current - self->s;

    if (index > (intptr_t)self->maxChar) {
        self->maxChar = index;
    }

    Stack_push_(self->tokenStack,
                (void *)(intptr_t)(List_size(self->tokenStream) - 1));
    Stack_push_(self->posStack, self->current);

#ifdef LEXER_DEBUG
    printf("push: ");
    IoLexer_print(self);
#endif
}

/*cdoc Lexer IoLexer_popPos(self)
Commits a successful speculative attempt: pops the saved position and
token-count markers without touching the text cursor or emitted
tokens. The parallel of `popPosBack` that fires on match success.
*/
TEST_INLINE void IoLexer_popPos(IoLexer *self) {
    Stack_pop(self->tokenStack);
    Stack_pop(self->posStack);
#ifdef LEXER_DEBUG
    printf("pop:	");
    IoLexer_print(self);
#endif
}

/*cdoc Lexer IoLexer_popPosBack(self)
Rolls back a failed speculative attempt: truncates tokenStream to the
size it had at pushPos time, unlinks any dangling nextToken pointer on
the new tail, and rewinds `current` to the saved byte offset. Restores
the lexer as if the attempt had never happened.
*/
TEST_INLINE void IoLexer_popPosBack(IoLexer *self) {
    intptr_t i = (intptr_t)Stack_pop(self->tokenStack);

    if (i > -1) {
        // The tokens past the saved size are dropped, but not freed yet:
        // the errorToken may be one of them, and is read after lexing.
        // IoLexer_clear frees them.
        intptr_t j;
        for (j = i + 1; j < (intptr_t)List_size(self->tokenStream); j++) {
            List_append_(self->droppedTokens, List_at_(self->tokenStream, j));
        }
        List_setSize_(self->tokenStream, i + 1);

        // Unlink the new last token from the dropped ones without freeing
        // its successor (IoToken_nextToken_ would): droppedTokens owns them
        {
            IoToken *parent = IoLexer_currentToken(self);

            if (parent) {
                parent->nextToken = NULL;
            }
        }
    }

    self->current = Stack_pop(self->posStack);
#ifdef LEXER_DEBUG
    printf("back: ");
    IoLexer_print(self);
#endif
}

// ------------------------------------------

/*cdoc Lexer IoLexer_lex(self)
Main entry point. Clears any prior state, then drives the top-level
grammar via IoLexer_messageChain. If the grammar stops before EOF an
error token is synthesised (or the current token is repurposed) and
tagged with "Syntax error near this location". Returns 0 on clean
lex, -1 on error.
*/
int IoLexer_lex(IoLexer *self) {
    IoLexer_clear(self);
    IoLexer_pushPos(self);

    IoLexer_messageChain(self);

    if (*(self->current)) {
        // printf("Lexing error after: ");
        // IoLexer_printLast_(self, 30);
        // printf("\n");

        if (!self->errorToken) {
            if (List_size(self->tokenStream)) {
                self->errorToken = IoLexer_currentToken(self);
            } else {
                self->errorToken = IoLexer_addTokenString_length_type_(
                    self, self->current, 30, NO_TOKEN);
            }

            IoToken_error_(self->errorToken, "Syntax error near this location");
        }
        return -1;
    }
    return 0;
}

// getting results --------------------------------

IoToken *IoLexer_top(IoLexer *self) {
    return List_at_(self->tokenStream, self->resultIndex);
}

IoTokenType IoLexer_topType(IoLexer *self) {
    if (!IoLexer_top(self)) {
        return 0;
    }

    return IoLexer_top(self)->type;
}

/*cdoc Lexer IoLexer_pop(self)
Returns the next unread token and advances the read cursor. Used by
the parser (IoMessage_parser) as its sole token-stream consumer. Does
not mutate the token — it stays in tokenStream for ownership, only
`resultIndex` moves.
*/
IoToken *IoLexer_pop(IoLexer *self) {
    IoToken *t = IoLexer_top(self);
    self->resultIndex++;
    return t;
}

// stack management --------------------------------

/*cdoc Lexer IoLexer_print(self)
Debug helper: prints only the first token. Mainly hooked in under
LEXER_DEBUG to trace how tokenStream grows through pushPos/popPos
cycles.
*/
void IoLexer_print(IoLexer *self) {
    IoToken *first = List_first(self->tokenStream);

    if (first) {
        IoToken_print(first);
    }

    printf("\n");
}

/*cdoc Lexer IoLexer_printTokens(self)
Debug helper: dumps every emitted token with its name and type name,
comma-separated. Useful for inspecting what the parser will see before
IoMessage_opShuffle rearranges it.
*/
void IoLexer_printTokens(IoLexer *self) {
    int i;

    for (i = 0; i < List_size(self->tokenStream); i++) {
        IoToken *t = List_at_(self->tokenStream, i);

        printf("'%s'", t->name);
        printf(" %s ", IoToken_typeName(t));

        if (i < List_size(self->tokenStream) - 1) {
            printf(", ");
        }
    }

    printf("\n");
}

// grabbing ---------------------------------------------

/*cdoc Lexer IoLexer_grabLength(self)
Returns the byte length of the span between the most recent pushPos
save and the current cursor. Predicates use a non-zero result as the
"we matched at least one byte" signal before calling grabTokenType_.
*/
int IoLexer_grabLength(IoLexer *self) {
    char *s1 = IoLexer_lastPos(self);
    char *s2 = IoLexer_current(self);

    return (int)(s2 - s1);
}

/*cdoc Lexer IoLexer_grabTokenType_(self, type)
Emits a token of the given type spanning from the most recent pushPos
to the current cursor. An empty span here is treated as a lexer bug
and aborts the process — every emit site is expected to verify length
via IoLexer_grabLength first.
*/
void IoLexer_grabTokenType_(IoLexer *self, IoTokenType type) {
    char *s1 = IoLexer_lastPos(self);
    char *s2 = IoLexer_current(self);
    size_t len = (s2 - s1);

    if (!len) {
        printf("IoLexer fatal error: empty token\n");
        exit(1);
    }

    IoLexer_addTokenString_length_type_(self, s1, len, type);
}

/*cdoc Lexer IoLexer_addTokenString_length_type_(self, s1, len, type)
Builds a new IoToken from an arbitrary source span, stamps it with
the current line number and cursor-relative char number, links it
onto the previous token's nextToken chain, and appends it to
tokenStream. This is the one chokepoint through which every token
the parser will ever see is born, so both emission paths (grab and
synthetic group-name tokens) land here.
*/
IoToken *IoLexer_addTokenString_length_type_(IoLexer *self, const char *s1,
                                             size_t len, IoTokenType type) {
    IoToken *top = IoLexer_currentToken(self);
    IoToken *t = IoToken_new();

    t->lineNumber = (int)IoLexer_currentLineNumber(self);
    // t->charNumber = (int)(s1 - self->s);
    t->charNumber = (int)(self->current - self->s);

    if (t->charNumber < 0) {
        printf("bad t->charNumber = %i\n", t->charNumber);
    }

    IoToken_name_length_(t, s1, len);
    IoToken_type_(t, type);

    if (top) {
        IoToken_nextToken_(top, t);
    }

    List_push_(self->tokenStream, t);
#ifdef LEXER_DEBUG_TOKENS
    printf("token '%s' %s\n", t->name, IoToken_typeName(t));
#endif

    return t;
}

// reading ------------------------------------

/*cdoc Lexer IoLexer_messageChain(self)
Top-level grammar rule: one or more messages separated by terminators,
separators, or comments. Alternates between stripping whitespace/
terminator/comment runs and reading a single IoLexer_readMessage,
stopping when readMessage reports no match. Called once from lex()
and recursively from readMessage when descending into (...)/[...]/{...}.
*/
void IoLexer_messageChain(IoLexer *self) {
    do {
        while (IoLexer_readTerminator(self) || IoLexer_readSeparator(self) ||
               IoLexer_readComment(self)) {
        }
    } while (IoLexer_readMessage(self));
}

// message -------------------------------

/*cdoc Lexer IoLexer_readMessage_error(self, name)
Rolls the current readMessage attempt back and marks the token at the
restored position as the errorToken with the given description. Keeps
partial output out of tokenStream so the parser never sees half-built
messages.
*/
static void IoLexer_readMessage_error(IoLexer *self, const char *name) {
    IoLexer_popPosBack(self);
    self->errorToken = IoLexer_currentToken(self);
    IoToken_error_(self->errorToken, name);
}

/*cdoc Lexer IoLexer_readTokenChars_type_(self, chars, type)
Tries each character in `chars` in turn and emits the first that
matches as a single-char token of the given type. Used for reading
matched-bracket families like "([{" or ")]}".
*/
int IoLexer_readTokenChars_type_(IoLexer *self, const char *chars,
                                 IoTokenType type) {
    while (*chars) {
        if (IoLexer_readTokenChar_type_(self, *chars, type))
            return 1;
        chars++;
    }

    return 0;
}

/*cdoc Lexer IoLexer_nameForGroupChar_(self, groupChar)
Maps an open-group character to the synthesised message name that
readMessage prepends before recursing: `(` produces an empty-name
(grouping), `[` produces "squareBrackets", `{` produces "curlyBrackets".
Those names are the hooks Io code uses to implement List and Map literals.
Fatal-aborts on an unexpected character.
*/
const char *IoLexer_nameForGroupChar_(IoLexer *self, char groupChar) {
    switch (groupChar) {
    case '(':
        return "";
    case '[':
        return "squareBrackets";
    case '{':
        return "curlyBrackets";
    }

    printf("IoLexer: fatal error - invalid group char %c\n", groupChar);
    exit(1);
}

// static char *specialChars = ":._";
static char *specialChars = "._";

/*cdoc Lexer IoLexer_readMessage(self)
Reads one message: an optional symbol (via readSymbol) followed by an
optional argument list enclosed in matching brackets. Empty argument
slots and unmatched brackets raise via IoLexer_readMessage_error.
Synthesises a group-name identifier before `[` and `{` so `[a,b]`
becomes `squareBrackets(a,b)`. Returns 1 if it consumed anything.
*/
int IoLexer_readMessage(IoLexer *self) {
    char foundSymbol;

    IoLexer_pushPos(self);
    IoLexer_readPadding(self);

    foundSymbol = IoLexer_readSymbol(self);

    {
        char groupChar;
        while (IoLexer_readSeparator(self) || IoLexer_readComment(self)) {
        }

        groupChar = *IoLexer_current(self);

        if (groupChar &&
            (strchr("[{", groupChar) || (!foundSymbol && groupChar == '('))) {
            char *groupName =
                (char *)IoLexer_nameForGroupChar_(self, groupChar);
            IoLexer_addTokenString_length_type_(
                self, groupName, strlen(groupName), IDENTIFIER_TOKEN);
        }

        if (IoLexer_readTokenChars_type_(self, "([{", OPENPAREN_TOKEN)) {
            IoLexer_readPadding(self);
            do {
                IoTokenType type = IoLexer_currentToken(self)->type;

                IoLexer_readPadding(self);
                // Empty argument: (... ,)
                if (COMMA_TOKEN == type) {
                    char c = *IoLexer_current(self);

                    if (',' == c || strchr(")]}", c)) {
                        IoLexer_readMessage_error(
                            self, "missing argument in argument list");
                        return 0;
                    }
                }

                // if (groupChar == '[') specialChars = "._";
                IoLexer_messageChain(self);
                // if (groupChar == '[') specialChars = ":._";
                IoLexer_readPadding(self);

            } while (IoLexer_readTokenChar_type_(self, ',', COMMA_TOKEN));

            if (!IoLexer_readTokenChars_type_(self, ")]}", CLOSEPAREN_TOKEN)) {
                /*
                char c = *IoLexer_current(self);

                if (strchr("([{", c))
                {
                        IoLexer_readMessage_error(self, "expected a message but
                instead found a open group character");
                }
                else
                {
                        IoLexer_readMessage_error(self, "missing closing group
                character for argument list");
                }
                */
                if (groupChar == '(') {
                    IoLexer_readMessage_error(self, "unmatched ()s");
                } else if (groupChar == '[') {
                    IoLexer_readMessage_error(self, "unmatched []s");
                } else if (groupChar == '{') {
                    IoLexer_readMessage_error(self, "unmatched {}s");
                }
                // printf("Token %p error: %s - %s\n", t, t->error,
                // IoToken_error(t));
                return 0;
            }

            IoLexer_popPos(self);
            return 1;
        }

        if (foundSymbol) {
            IoLexer_popPos(self);
            return 1;
        }
    }
    IoLexer_popPosBack(self);
    return 0;
}

/*cdoc Lexer IoLexer_readPadding(self)
Consumes any run of whitespace and comments without emitting tokens.
The lexer uses this between structurally significant tokens so line
breaks and block comments are transparent to the parser.
*/
int IoLexer_readPadding(IoLexer *self) {
    int r = 0;

    while (IoLexer_readWhitespace(self) || IoLexer_readComment(self)) {
        r = 1;
    }

    return r;
}

// symbols ------------------------------------------

/*cdoc Lexer IoLexer_readSymbol(self)
Tries each symbol kind in sequence (number, operator, identifier,
quote) and returns 1 on the first match. Order matters: numbers and
operators are checked before identifiers so `-1` doesn't get eaten
as an identifier and `0x10` beats the generic digit-letter run.
*/
int IoLexer_readSymbol(IoLexer *self) {
    if (IoLexer_readNumber(self) || IoLexer_readOperator(self) ||
        IoLexer_readIdentifier(self) || IoLexer_readQuote(self))
        return 1;
    return 0;
}

/*cdoc Lexer IoLexer_readIdentifier(self)
Reads the maximal run of letters, digits, and specialChars (underscore
and dot) and emits one IDENTIFIER_TOKEN. Note that readLetter also
matches non-ASCII code points, so Io identifiers can contain Unicode.
Returns 0 and rolls back if the run is empty.
*/
int IoLexer_readIdentifier(IoLexer *self) {
    IoLexer_pushPos(self);

    while (IoLexer_readLetter(self) || IoLexer_readDigit(self) ||
           IoLexer_readSpecialChar(self)) {
    }

    if (IoLexer_grabLength(self)) {
        // avoid grabing : on last character if followed by =

        /*
                        char *current = IoLexer_current(self);

                        if (*(current - 1) == ':' && *current == '=')
                        {
                                IoLexer_prevChar(self);
                        }
                        */

        IoLexer_grabTokenType_(self, IDENTIFIER_TOKEN);
        IoLexer_popPos(self);
        return 1;
    }

    IoLexer_popPosBack(self);

    return 0;
}

/*cdoc Lexer IoLexer_readOperator(self)
Reads the maximal run of operator characters (from the opChars set)
and emits it as an IDENTIFIER_TOKEN. Binary operators are syntactically
just identifiers; their specialness comes later when IoMessage_opShuffle
consults the OperatorTable precedence map.
*/
int IoLexer_readOperator(IoLexer *self) {
    uchar_t c;
    IoLexer_pushPos(self);
    // ok if first character is a colon
    c = IoLexer_nextChar(self);
    // printf("IoLexer_nextChar(self) = %c %i\n", c, c);

    if (c == 0) {
        IoLexer_popPosBack(self);
        return 0;
    } else {
        IoLexer_prevChar(self);
    }
    /*
    if (c != ':')
    {
            IoLexer_prevChar(self);
    }
    */

    while (IoLexer_readOpChar(self)) {
    }

    if (IoLexer_grabLength(self)) {
        IoLexer_grabTokenType_(self, IDENTIFIER_TOKEN);
        IoLexer_popPos(self);
        return 1;
    }

    IoLexer_popPosBack(self);
    return 0;
}

// comments ------------------------------------------

/*cdoc Lexer IoLexer_readComment(self)
Tries each comment style in turn: C-style slash-star, slash-slash line
comment, and pound-line comment. Io accepts all three.
*/
int IoLexer_readComment(IoLexer *self) {
    return (IoLexer_readSlashStarComment(self) ||
            IoLexer_readSlashSlashComment(self) ||
            IoLexer_readPoundComment(self));
}

/*cdoc Lexer IoLexer_readSlashStarComment(self)
Consumes a `/ * ... * /` block comment, including nested openers — the
nesting counter lets code embed a block comment inside another. On
unterminated input, attaches "unterminated comment" to the current or
synthesised error token.
*/
int IoLexer_readSlashStarComment(IoLexer *self) {
    IoLexer_pushPos(self);

    if (IoLexer_readString_(self, "/*")) {
        unsigned int nesting = 1;

        while (nesting > 0) {
            if (IoLexer_readString_(self, "/*")) {
                IoLexer_nextChar(self);
                nesting++;
            } else if (IoLexer_readString_(self, "*/")) {
                // otherwise we end up trimming the last char
                if (nesting > 1)
                    IoLexer_nextChar(self);
                nesting--;
            } else {
                uchar_t c = IoLexer_nextChar(self);
                if (c == 0) {
                    self->errorToken = IoLexer_currentToken(self);

                    if (!self->errorToken) {
                        IoLexer_grabTokenType_(self, NO_TOKEN);
                        self->errorToken = IoLexer_currentToken(self);
                    }

                    if (self->errorToken) {
                        IoToken_error_(self->errorToken,
                                       "unterminated comment");
                    }

                    IoLexer_popPosBack(self);
                    return 0;
                }
            }
        }
        IoLexer_popPos(self);
        return 1;
    }

    IoLexer_popPosBack(self);
    return 0;
}

/*cdoc Lexer IoLexer_readSlashSlashComment(self)
Consumes `// ... \n` line comments. The trailing newline is left in
the stream so readTerminator can still treat it as a statement end.
*/
int IoLexer_readSlashSlashComment(IoLexer *self) {
    IoLexer_pushPos(self);

    if (IoLexer_nextChar(self) == '/') {
        if (IoLexer_nextChar(self) == '/') {
            while (IoLexer_readNonReturn(self)) {
            }
            // IoLexer_grabTokenType_(self, COMMENT_TOKEN);
            IoLexer_popPos(self);
            return 1;
        }
    }

    IoLexer_popPosBack(self);
    return 0;
}

/*cdoc Lexer IoLexer_readPoundComment(self)
Consumes `# ... \n` line comments (shebang-style). Same newline
handling as readSlashSlashComment.
*/
int IoLexer_readPoundComment(IoLexer *self) {
    IoLexer_pushPos(self);

    if (IoLexer_nextChar(self) == '#') {
        while (IoLexer_readNonReturn(self)) {
        }
        // IoLexer_grabTokenType_(self, COMMENT_TOKEN);
        IoLexer_popPos(self);
        return 1;
    }

    IoLexer_popPosBack(self);
    return 0;
}

// quotes -----------------------------------------

/*cdoc Lexer IoLexer_readQuote(self)
Dispatches to triquote first (so `"""..."""` wins over `""`) and
falls back to the regular double-quoted string.
*/
int IoLexer_readQuote(IoLexer *self) {
    return (IoLexer_readTriQuote(self) || IoLexer_readMonoQuote(self));
}

/*cdoc Lexer IoLexer_readMonoQuote(self)
Reads a standard `"..."` string literal with backslash escapes
recognised but not yet decoded — that happens later in
IoMessage_ifPossibleCacheToken_ via IoSeq_rawAsUnescapedSymbol. Emits
MONOQUOTE_TOKEN on success, attaches "unterminated quote" on EOF.
*/
int IoLexer_readMonoQuote(IoLexer *self) {
    IoLexer_pushPos(self);

    if (IoLexer_nextChar(self) == '"') {
        for (;;) {
            uchar_t c = IoLexer_nextChar(self);

            if (c == '"') {
                break;
            }

            if (c == '\\') {
                IoLexer_nextChar(self);
                continue;
            }

            if (c == 0) {
                self->errorToken = IoLexer_currentToken(self);

                if (self->errorToken) {
                    IoToken_error_(self->errorToken, "unterminated quote");
                }

                IoLexer_popPosBack(self);
                return 0;
            }
        }

        IoLexer_grabTokenType_(self, MONOQUOTE_TOKEN);
        IoLexer_popPos(self);
        return 1;
    }

    IoLexer_popPosBack(self);
    return 0;
}

/*cdoc Lexer IoLexer_readTriQuote(self)
Reads a `"""..."""` raw-string literal. Backslashes are left untouched
in the span; the parser hands it to IoSeq_rawAsUntriquotedSymbol to
strip the triple delimiters. Emits TRIQUOTE_TOKEN on success.
*/
int IoLexer_readTriQuote(IoLexer *self) {
    IoLexer_pushPos(self);

    if (IoLexer_readString_(self, "\"\"\"")) {
        while (!IoLexer_readString_(self, "\"\"\"")) {
            uchar_t c = IoLexer_nextChar(self);

            if (c == 0) {
                IoLexer_popPosBack(self);
                return 0;
            }
        }

        IoLexer_grabTokenType_(self, TRIQUOTE_TOKEN);
        IoLexer_popPos(self);
        return 1;
    }

    IoLexer_popPosBack(self);
    return 0;
}

// helpers ----------------------------

/*cdoc Lexer IoLexer_readTokenChar_type_(self, c, type)
If the next byte is `c`, emit a one-byte token of the given type.
Used for punctuation: `(`, `,`, `)`, `[`, `]`, `{`, `}`.
*/
int IoLexer_readTokenChar_type_(IoLexer *self, char c, IoTokenType type) {
    IoLexer_pushPos(self);

    if (IoLexer_readChar_(self, c)) {
        IoLexer_grabTokenType_(self, type);
        IoLexer_popPos(self);
        return 1;
    }

    IoLexer_popPosBack(self);
    return 0;
}

/*cdoc Lexer IoLexer_readTokenString_(self, s)
If the source starts with literal string `s`, advance and emit it as
an IDENTIFIER_TOKEN. Currently unused in the main grammar path but
available for extension lexers.
*/
int IoLexer_readTokenString_(IoLexer *self, const char *s) {
    IoLexer_pushPos(self);

    if (IoLexer_readString_(self, s)) {
        IoLexer_grabTokenType_(self, IDENTIFIER_TOKEN);
        IoLexer_popPos(self);
        return 1;
    }

    IoLexer_popPosBack(self);
    return 0;
}

/*cdoc Lexer IoLexer_readString_(self, s)
Byte-level prefix match against `s`. On match, advances `current` by
len(s) and returns 1; on mismatch returns 0 without moving. Used by
the quote and comment readers to detect openers / closers.
*/
int IoLexer_readString_(IoLexer *self, const char *s) {
    size_t len = strlen(s);

    if (IoLexer_onNULL(self)) {
        return 0;
    }

    if (strncmp(self->current, s, len) == 0) {
        self->current += len;
        return 1;
    }

    return 0;
}

/*cdoc Lexer IoLexer_readCharIn_(self, s)
Reads one code point; if it's ASCII and appears in `s`, keep it
consumed. Otherwise back up. ASCII-only intentionally — used for
punctuation and operator character classes.
*/
TEST_INLINE int IoLexer_readCharIn_(IoLexer *self, const char *s) {
    if (!IoLexer_onNULL(self)) {
        uchar_t c = IoLexer_nextChar(self);

        if (c < 0x80 && strchr(s, c)) {
            return 1;
        }

        IoLexer_prevChar(self);
    }
    return 0;
}

/*cdoc Lexer IoLexer_readCharInRange_(self, first, last)
Reads one code point; if it lies in [first, last] consume it, otherwise
back up. Powers readDigit and readLetter ASCII-range checks.
*/
TEST_INLINE int IoLexer_readCharInRange_(IoLexer *self, uchar_t first,
                                         uchar_t last) {
    if (!IoLexer_onNULL(self)) {
        uchar_t c = IoLexer_nextChar(self);

        if (c >= first && c <= last) {
            return 1;
        }

        IoLexer_prevChar(self);
    }
    return 0;
}

/*cdoc Lexer IoLexer_readChar_(self, c)
Exact match for a single byte. Returns 1 and consumes on match, 0 and
rewinds on mismatch.
*/
int IoLexer_readChar_(IoLexer *self, char c) {
    if (!IoLexer_onNULL(self)) {
        uchar_t nc = IoLexer_nextChar(self);

        if (nc && nc == c) {
            return 1;
        }

        IoLexer_prevChar(self);
    }
    return 0;
}

/*cdoc Lexer IoLexer_readCharAnyCase_(self, c)
Case-insensitive single-byte match. Used for reading the `e` in
exponent notation and the `x` in hex literals.
*/
int IoLexer_readCharAnyCase_(IoLexer *self, char c) {
    if (!IoLexer_onNULL(self)) {
        uchar_t nc = IoLexer_nextChar(self);

        if (nc && tolower(nc) == tolower(c)) {
            return 1;
        }

        IoLexer_prevChar(self);
    }
    return 0;
}

/*cdoc Lexer IoLexer_readNonASCIIChar_(self)
Reads one code point and keeps it consumed if it's outside ASCII.
Lets readLetter accept Unicode identifier characters without listing
every range.
*/
int IoLexer_readNonASCIIChar_(IoLexer *self) {
    if (!IoLexer_onNULL(self)) {
        uchar_t nc = IoLexer_nextChar(self);

        if (nc >= 0x80)
            return 1;

        IoLexer_prevChar(self);
    }
    return 0;
}

/*cdoc Lexer IoLexer_readNonReturn(self)
Reads one code point as long as it isn't `\n`. Body of the line-
comment loops — it runs until end-of-line or EOF.
*/
int IoLexer_readNonReturn(IoLexer *self) {
    if (IoLexer_onNULL(self))
        return 0;
    if (IoLexer_nextChar(self) != '\n')
        return 1;
    IoLexer_prevChar(self);
    return 0;
}

/*cdoc Lexer IoLexer_readNonQuote(self)
Reads one code point as long as it isn't `"`. Currently unused by the
main grammar (readMonoQuote handles escapes inline) but retained for
hosted lexers.
*/
int IoLexer_readNonQuote(IoLexer *self) {
    if (IoLexer_onNULL(self))
        return 0;
    if (IoLexer_nextChar(self) != '"')
        return 1;
    IoLexer_prevChar(self);
    return 0;
}

// character definitions ----------------------------

/*cdoc Lexer IoLexer_readCharacters(self)
Greedy run of readCharacter: letters, digits, specialChars, and
opChars all bundled. Used by readHexNumber so a hex literal can
include letters a-f and mixed case without a bespoke predicate.
*/
int IoLexer_readCharacters(IoLexer *self) {
    int read = 0;

    while (IoLexer_readCharacter(self)) {
        read = 1;
    }

    return read;
}

int IoLexer_readCharacter(IoLexer *self) {
    return (IoLexer_readLetter(self) || IoLexer_readDigit(self) ||
            IoLexer_readSpecialChar(self) || IoLexer_readOpChar(self));
}

int IoLexer_readOpChar(IoLexer *self) {
    // return IoLexer_readCharIn_(self, ":'~!@$%^&*-+=|\\<>?/");
    return IoLexer_readCharIn_(self, ":'~!@$%^&*-+=|\\<>?/");
}

int IoLexer_readSpecialChar(IoLexer *self) {
    return IoLexer_readCharIn_(self, specialChars);
}

int IoLexer_readDigit(IoLexer *self) {
    return IoLexer_readCharInRange_(self, '0', '9');
}

/*cdoc Lexer IoLexer_readLetter(self)
Matches an identifier letter: ASCII A-Z, a-z, or any non-ASCII byte.
A colon is not a letter (it once was, for the Objective-C bridge's
`at:put:` names), so `a:=2` lexes as `a`, `:=`, `2`.
*/
int IoLexer_readLetter(IoLexer *self) {
    return IoLexer_readCharInRange_(self, 'A', 'Z') ||
           IoLexer_readCharInRange_(self, 'a', 'z') ||
           IoLexer_readNonASCIIChar_(self);
}

// terminator -------------------------------

/*cdoc Lexer IoLexer_readTerminator(self)
Recognises statement terminators (newline or semicolon runs, possibly
interleaved with separator whitespace) and emits a single synthesised
";" TERMINATOR_TOKEN. Collapses adjacent terminators so a blank line
doesn't produce two semicolons for the parser to deal with.
*/
int IoLexer_readTerminator(IoLexer *self) {
    int terminated = 0;
    IoLexer_pushPos(self);
    IoLexer_readSeparator(self);

    while (IoLexer_readTerminatorChar(self)) {
        terminated = 1;
        IoLexer_readSeparator(self);
    }

    if (terminated) {
        IoToken *top = IoLexer_currentToken(self);

        // avoid double terminators
        if (top && IoToken_type(top) == TERMINATOR_TOKEN) {
            return 1;
        }

        IoLexer_addTokenString_length_type_(self, ";", 1, TERMINATOR_TOKEN);
        IoLexer_popPos(self);
        return 1;
    }

    IoLexer_popPosBack(self);
    return 0;
}

int IoLexer_readTerminatorChar(IoLexer *self) {
    return IoLexer_readCharIn_(self, ";\n");
}

// separator --------------------------------

/*cdoc Lexer IoLexer_readSeparator(self)
Consumes in-line whitespace (spaces, tabs, form-feed, vertical tab,
carriage return) and backslash-newline line continuations without
emitting anything. The "\" line continuation lets Io code split a
long message across lines.
*/
int IoLexer_readSeparator(IoLexer *self) {
    IoLexer_pushPos(self);

    while (IoLexer_readSeparatorChar(self)) {
    }

    if (IoLexer_grabLength(self)) {
        // IoLexer_grabTokenType_(self, SEPERATOR_TOKEN);
        IoLexer_popPos(self);
        return 1;
    }

    IoLexer_popPosBack(self);
    return 0;
}

/*cdoc Lexer IoLexer_readSeparatorChar(self)
One iteration of readSeparator: either a whitespace character (excluding
newline) or a `\` followed by optional whitespace and a newline. The
backslash-newline sequence is what gives Io its explicit line
continuation.
*/
int IoLexer_readSeparatorChar(IoLexer *self) {
    if (IoLexer_readCharIn_(self, " \f\r\t\v")) {
        return 1;
    } else {
        IoLexer_pushPos(self);
        if (IoLexer_readCharIn_(self, "\\")) {
            while (IoLexer_readCharIn_(self, " \f\r\t\v")) {
            }

            if (IoLexer_readCharIn_(self, "\n")) {
                IoLexer_popPos(self);
                return 1;
            }
        }
        IoLexer_popPosBack(self);
        return 0;
    }
}

// whitespace -----------------------------------

/*cdoc Lexer IoLexer_readWhitespace(self)
Consumes any run of whitespace (including newlines) without emitting
tokens. Unlike readSeparator this swallows newlines, so it is used
only where line breaks are insignificant — inside readPadding between
structural tokens.
*/
int IoLexer_readWhitespace(IoLexer *self) {
    IoLexer_pushPos(self);

    while (IoLexer_readWhitespaceChar(self)) {
    }

    if (IoLexer_grabLength(self)) {
        // IoLexer_grabTokenType_(self, WHITESPACE_TOKEN);
        IoLexer_popPos(self);
        return 1;
    }

    IoLexer_popPosBack(self);
    return 0;
}

int IoLexer_readWhitespaceChar(IoLexer *self) {
    return IoLexer_readCharIn_(self, " \f\r\t\v\n");
}

/*cdoc Lexer IoLexer_readDigits(self)
Reads one or more ASCII digits. Returns 0 and rewinds if none match —
important so readDecimal can distinguish `.5` (no leading digits) from
`42.5` without corrupting the cursor on the first failed try.
*/
int IoLexer_readDigits(IoLexer *self) {
    int read = 0;

    IoLexer_pushPos(self);

    while (IoLexer_readDigit(self)) {
        read = 1;
    }

    if (!read) {
        IoLexer_popPosBack(self);
        return 0;
    }

    IoLexer_popPos(self);
    return read;
}

/*cdoc Lexer IoLexer_readNumber(self)
Tries hex first (so `0x10` isn't eaten as the decimal 0 followed by
`x10`), then decimal.
*/
int IoLexer_readNumber(IoLexer *self) {
    return (IoLexer_readHexNumber(self) || IoLexer_readDecimal(self));
}

/*cdoc Lexer IoLexer_readExponent(self)
Parses an optional `e[+|-]digits` exponent. Returns 1 on a valid
exponent, 0 if there's no `e`, -1 on malformed (e.g. `e` with no
following digits) — the -1 signals readDecimal to abort the number.
*/
int IoLexer_readExponent(IoLexer *self) {
    if (IoLexer_readCharAnyCase_(self, 'e')) {
        if (!IoLexer_readChar_(self, '-')) {
            IoLexer_readChar_(self, '+');
        }

        if (!IoLexer_readDigits(self)) {
            return -1;
        }

        return 1;
    }
    return 0;
}

/*cdoc Lexer IoLexer_readDecimalPlaces(self)
Parses an optional `.digits` fractional part. Same tri-state return
convention as readExponent: 0 no match, 1 good, -1 malformed.
*/
int IoLexer_readDecimalPlaces(IoLexer *self) {
    if (IoLexer_readChar_(self, '.')) {
        if (!IoLexer_readDigits(self)) {
            return -1;
        }

        return 1;
    }
    return 0;
}

/*cdoc Lexer IoLexer_readDecimal(self)
Reads a decimal literal supporting `42`, `42.5`, `.5`, `4.2e3`, and
`4E-3` forms. Requires either leading digits or a fractional part;
uses the -1 return from readDecimalPlaces / readExponent as a
"definitely malformed" signal to roll back cleanly. Emits
NUMBER_TOKEN on success.
*/
int IoLexer_readDecimal(IoLexer *self) {
    IoLexer_pushPos(self);

    if (IoLexer_readDigits(self)) {
        if (IoLexer_readDecimalPlaces(self) == -1) {
            goto error;
        }
    } else {
        if (IoLexer_readDecimalPlaces(self) != 1) {
            goto error;
        }
    }

    if (IoLexer_readExponent(self) == -1) {
        goto error;
    }

    if (IoLexer_grabLength(self)) {
        IoLexer_grabTokenType_(self, NUMBER_TOKEN);
        IoLexer_popPos(self);
        return 1;
    }
error:
    IoLexer_popPosBack(self);
    return 0;
}

/*cdoc Lexer IoLexer_readHexNumber(self)
Reads a `0x...` hex literal. Uses readCharacters for the digit body
so letters `a`-`f` / `A`-`F` pass through; actual hex-digit validation
happens later in IoMessage_ifPossibleCacheToken_ via
IoSeq_rawAsDoubleFromHex. Emits HEXNUMBER_TOKEN on success.
*/
int IoLexer_readHexNumber(IoLexer *self) {
    int read = 0;

    IoLexer_pushPos(self);

    if (IoLexer_readChar_(self, '0') && IoLexer_readCharAnyCase_(self, 'x')) {
        while (IoLexer_readDigits(self) || IoLexer_readCharacters(self)) {
            read++;
        }
    }

    if (read && IoLexer_grabLength(self)) {
        IoLexer_grabTokenType_(self, HEXNUMBER_TOKEN);
        IoLexer_popPos(self);
        return 1;
    }

    IoLexer_popPosBack(self);
    return 0;
}
