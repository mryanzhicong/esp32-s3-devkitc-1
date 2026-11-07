#pragma once
#include <time.h>

// Earliest plausible wall-clock time: 2025-01-01T00:00:00Z.
// RTC values at or before this instant are treated as unset.
constexpr time_t kEarliestValidTime = 1735689600;
