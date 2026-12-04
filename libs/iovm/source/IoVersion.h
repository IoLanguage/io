// The build writes IoVersionBuild.h with the release tag or `git describe`
// output (see "Version" in the Makefile). A build that doesn't go through
// the Makefile, or has no git to ask, gets "unknown".
#if defined(__has_include)
#if __has_include("IoVersionBuild.h")
#include "IoVersionBuild.h"
#endif
#endif

#ifndef IO_VERSION_STRING
#define IO_VERSION_STRING "unknown"
#endif
