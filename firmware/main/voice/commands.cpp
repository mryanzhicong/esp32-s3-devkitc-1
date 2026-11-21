#include "voice/commands.h"
#include <string.h>

namespace {
constexpr size_t MaxCommands = 8;
struct Entry {
  const char *name;
  DeviceCommands::Handler handler;
};
Entry entries[MaxCommands];
size_t entryCount = 0;

// Test command: returns the argument object unchanged under "echo".
bool echo(const cJSON *args, cJSON *data) {
  if (!data) return false;
  if (args && cJSON_IsObject(args)) {
    cJSON *copy = cJSON_Duplicate(args, 1);
    if (!copy) return false;
    cJSON_AddItemToObject(data, "echo", copy);
  } else {
    cJSON_AddObjectToObject(data, "echo");
  }
  return true;
}

void registerCommand(const char *name, DeviceCommands::Handler handler) {
  if (!name || !handler || entryCount >= MaxCommands) return;
  for (size_t i = 0; i < entryCount; ++i)
    if (!strcmp(entries[i].name, name)) {
      entries[i].handler = handler;
      return;
    }
  entries[entryCount++] = {name, handler};
}
}  // namespace

void DeviceCommands::begin() {
  entryCount = 0;
  registerCommand("echo", echo);
}

bool DeviceCommands::supported(const char *name) {
  if (!name) return false;
  for (size_t i = 0; i < entryCount; ++i)
    if (!strcmp(entries[i].name, name)) return true;
  return false;
}

bool DeviceCommands::dispatch(const char *name, const cJSON *args, cJSON *data,
                              const char **error) {
  if (!error) return false;
  *error = "UNSUPPORTED";
  if (!name || !data) {
    *error = "INVALID_ARGS";
    return false;
  }
  for (size_t i = 0; i < entryCount; ++i) {
    if (strcmp(entries[i].name, name)) continue;
    *error = nullptr;
    if (entries[i].handler(args, data)) return true;
    *error = "FAILED";
    return false;
  }
  return false;
}
