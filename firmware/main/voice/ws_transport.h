#pragma once
#include "voice/assistant.h"

namespace VoiceWs {
bool configFits(const char *url, const char *token);
bool begin(const char *url, const char *token, const char *session, bool connected);
void setNetworkConnected(bool connected);
bool autoEndReady();
void start(bool wifiConnected, VoiceAssistant::Trigger trigger);
void finish();
void cancel();
void end();
void attachMicrophone();
bool ready();
void update(uint32_t now);
VoiceStatus status();
bool busy();
}
