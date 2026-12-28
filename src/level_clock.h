#pragma once

#include <stdint.h>

/* Game-thread values, shared by every draw and actor in one level update. */
double recomp_level_ticks(void);
int recomp_level_due(uint32_t period, uint32_t offset);
