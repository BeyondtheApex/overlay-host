#include "meeting_native.h"
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            fprintf(stderr, "line %d: %s\n", __LINE__, #x);                                        \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)
_Static_assert(sizeof(mn_token) == 40, "token ABI layout");
_Static_assert(sizeof(mn_activity) == 56, "activity ABI layout");
_Static_assert(offsetof(mn_event_view, sequence) == 16, "event ABI alignment");
_Static_assert(sizeof(mn_engine_config) == 56, "engine config ABI");
_Static_assert(sizeof(mn_stream_config) == 64, "stream config ABI");
_Static_assert(sizeof(mn_event_view) == 120, "event ABI");
_Static_assert(sizeof(mn_stats) == 216, "stats ABI");
int main(void) {
    mn_engine_config c;
    mn_engine *e = (mn_engine *)1;
    CHECK(mn_abi_version() == MN_ABI_VERSION);
    CHECK(mn_engine_config_init(&c, sizeof(c)) == MN_OK);
    CHECK(mn_engine_config_init(&c, 4) == MN_ABI_MISMATCH);
    struct {
        mn_engine_config config;
        uint64_t future;
    } larger = {0};
    larger.future = 0x12345678u;
    CHECK(mn_engine_config_init(&larger.config, sizeof(larger)) == MN_OK);
    CHECK(larger.future == 0x12345678u);
    CHECK(mn_engine_create(&c, &e) == MN_INVALID && e == NULL);
    c.abi_version = 0;
    c.asr_model = "missing";
    CHECK(mn_engine_create(&c, &e) == MN_ABI_MISMATCH && e == NULL);
    CHECK(strlen(mn_last_error()) > 0);
    CHECK(mn_stream_push(NULL, NULL, 0) == MN_INVALID);
    CHECK(mn_device_count(NULL) == 0);
    CHECK(mn_monotonic_ns() > 0);
    puts("C ABI error/layout tests passed");
    return 0;
}
