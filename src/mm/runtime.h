#ifndef MM_RUNTIME_H
#define MM_RUNTIME_H

#include "../platform.h"

/* Loads a mousemaster configuration and runs the mm engine. Blocking. */
int mm_runtime_run(struct platform *platform, const char *config_path);

/* Hint-selection capture; returns 1 when the key was consumed. */
int mm_runtime_hint_key(int key, int pressed);

#endif
