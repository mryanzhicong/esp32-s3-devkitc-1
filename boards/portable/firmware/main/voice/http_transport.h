#pragma once
#include "voice/assistant.h"
namespace VoiceHttp {
bool begin(const char *url, const char *token, const char *session);
void start(bool wifiConnected);
void finish();
void cancel();
void end();
void attachMicrophone();
void update(uint32_t now);
VoiceStatus status();
bool busy();
}
