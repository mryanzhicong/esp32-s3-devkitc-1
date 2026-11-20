#pragma once

// One-time USB configuration entry. The OTA download account is written to NVS so
// the firmware never needs it in config.h; see docs/01-ota/usage.md.
namespace ConsoleConfig {
bool begin();
}
