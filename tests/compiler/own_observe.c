/* Host harness for constructed managed-ownership MIR.
 * Counts are sampled after the generated function returns and before
 * process teardown, so a leak cannot hide behind exit. */

#include "memory/native_class.h"

#include <stdint.h>
#include <stdio.h>

extern int64_t casprix_case(void);

int main(void) {
    int before;
    int after;
    int destroys_before;
    int destroys_after;
    int64_t result;

    casprix_native_reset_counts();
    before = casprix_native_live_objects();
    destroys_before = casprix_native_destroy_count();
    result = casprix_case();
    after = casprix_native_live_objects();
    destroys_after = casprix_native_destroy_count();
    printf("%lld %d %d\n", (long long)result, after - before,
           destroys_after - destroys_before);
    if (after != before) {
        fprintf(stderr, "live object leak: before=%d after=%d\n", before, after);
        return 2;
    }
    return 0;
}
