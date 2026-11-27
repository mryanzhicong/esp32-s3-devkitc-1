#pragma once
#include <stddef.h>
#include <stdint.h>

// Builds the optional "context" object of the v2 start message from the clock,
// the indoor sensor and the saved settings. Nothing is sent when the data is
// unavailable, so the object is omitted from the message.
namespace DeviceContext {
// Writes a JSON object into out. Returns false when no field was available or
// the object does not fit.
bool build(char *out, size_t size, uint8_t volume, bool lightEnabled);
}
