#pragma once

#include <stdint.h>

enum class VoiceStage : uint8_t {
  Unconfigured, Disabled, Ready, Recording, Uploading, Playing, Done, Error
};

struct VoiceStatus {
  VoiceStage stage = VoiceStage::Unconfigured;
  uint32_t stageStartedMs = 0;
  bool workerActive = false;  // HTTP/I2S 清理完成前禁止启动下一轮对话。
  uint16_t recordedMs = 0;
  uint16_t httpStatus = 0;
  uint8_t speakerLevel = 0;
  char message[32] = "CONFIGURE GATEWAY";
};

namespace VoiceAssistant {
struct ConfigurationInfo {
  const char *mode;
  const char *state;
};
// Returns fixed diagnostic labels only, never the endpoint or token.
ConfigurationInfo configuration();
bool begin(bool enabled);
bool setEnabled(bool enabled);
bool enabled();
void setNetworkConnected(bool connected);
void start(bool wifiConnected);
void finish();
void update(uint32_t now);
VoiceStatus status();
bool busy();
}
