#pragma once
#include "cJSON.h"
#include <stddef.h>

// Device-side dispatcher for the v2 "commands" capability. Only the test command
// "echo" is registered by this plan; later plans add their own handlers.
namespace DeviceCommands {
using Handler = bool (*)(const cJSON *args, cJSON *data);

// Registers the commands built into this firmware. Safe to call more than once.
void begin();
bool supported(const char *name);
// Returns true on success and fills data with the result object. On failure the
// caller replies with *error ("UNSUPPORTED", "INVALID_ARGS", "BUSY", "FAILED").
bool dispatch(const char *name, const cJSON *args, cJSON *data, const char **error);
}
