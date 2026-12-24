
// metadoc Collector copyright Steve Dekorte 2002
// metadoc Collector license BSD revised

#ifndef IoProfiler_DEFINED
#define IoProfiler_DEFINED 1

#include "IoObject.h"

#ifdef __cplusplus
extern "C" {
#endif

IoObject *IoProfiler_proto(void *state);
double IoProfiler_now(void);

#ifdef __cplusplus
}
#endif
#endif
