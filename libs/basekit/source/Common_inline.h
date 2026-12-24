// metadoc Common copyright Steve Dekorte 2002
// metadoc Common license BSD revised

// IOINLINE marks a function defined in a header so that each file that
// includes it gets its own copy, which the compiler inlines where that
// pays. (It once picked the right keyword for each compiler.)
#ifndef IOINLINE
#define IOINLINE static inline
#define IOINLINE_RECURSIVE static inline
#endif
