#pragma once

// One internal include for every consumer of the project-level configuration.
#if FIRMWARE_LOCAL_CONFIG
#include "../../config.h"
#else
#include "../../config.h.example"
#endif

#ifndef APP_DIAGNOSTICS_ENABLED
#define APP_DIAGNOSTICS_ENABLED 1
#endif

#if APP_DIAGNOSTICS_ENABLED != 0 && APP_DIAGNOSTICS_ENABLED != 1
#error "APP_DIAGNOSTICS_ENABLED must be 0 or 1"
#endif
