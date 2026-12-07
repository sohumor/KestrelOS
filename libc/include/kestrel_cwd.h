#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Initial working directory supplied at exec, or "/" when unspecified. */
const char *kestrel_startup_cwd(void);

#ifdef __cplusplus
}
#endif
