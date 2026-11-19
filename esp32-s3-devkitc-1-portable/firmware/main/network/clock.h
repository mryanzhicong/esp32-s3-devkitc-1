#pragma once
#include "network/network.h"
namespace ClockService {
bool restoreFromRtc();
bool begin();
void update(uint32_t now);
ClockReading reading();
}
