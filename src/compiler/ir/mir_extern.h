/**
 * mir_extern.h - the C library functions Casprix knows the signatures of
 */
#ifndef CASPRIX_MIR_EXTERN_H
#define CASPRIX_MIR_EXTERN_H

#include <stdbool.h>

/** True if the C library defines `name` and its signature is checked. */
bool mir_is_c_function(const char* name);

#endif /* CASPRIX_MIR_EXTERN_H */
