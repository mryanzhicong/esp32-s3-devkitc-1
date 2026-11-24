#pragma once
#include <stddef.h>

// Runtime AI-gateway configuration. NVS is the only source: values saved from
// the management page are used as-is, and missing values stay empty. The token
// is never exposed; only its presence is reported.
namespace GatewayConfig {
// Reads http/ws/token from NVS (namespace "voice"). Call once after nvs_flash_init
// and before VoiceAssistant::begin().
void load();

const char *httpUrl();
const char *wsUrl();
const char *token();
bool tokenSet();

// Writes http/ws/token to NVS without touching the in-memory values. An empty
// token keeps the current token. Returns false when NVS cannot be written.
bool persist(const char *http, const char *ws, const char *token);
// Publishes http/ws/token to the in-memory buffers. Empty http/ws stay empty;
// an empty token keeps the current token.
void apply(const char *http, const char *ws, const char *token);
// Erases the stored values and reloads the compile-time fallbacks.
bool clear();
}
