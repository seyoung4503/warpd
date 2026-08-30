/* Key events consumed by the mm engine. Times are monotonic milliseconds. */

#ifndef MM_EVENT_H
#define MM_EVENT_H

#include "mm.h"

struct mm_key_event {
	long time_ms;
	int key;
	int pressed; /* 1 press, 0 release */
};

#endif
