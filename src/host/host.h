#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Host entry points set the working directory, then apply defaults before
 * opening a window. The thread running the guest owns its register state. */
void boomstick_defaults(void);
int boomstick_run(const char *save_directory);
void host_default(const char *key, const char *value);
void host_error(const char *message);
int host_pad_connected(void);

#ifdef __cplusplus
}
#endif
