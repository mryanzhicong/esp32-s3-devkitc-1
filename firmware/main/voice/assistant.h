#pragma once

#include <stdint.h>

enum class VoiceStage : uint8_t {
  Unconfigured, Disabled, Ready, Recording, Uploading, Playing, Done, Error, Cancelling
};

struct VoiceStatus {
  VoiceStage stage = VoiceStage::Unconfigured;
  uint32_t stageStartedMs = 0;
  bool workerActive = false;  // HTTP/I2S 清理完成前禁止启动下一轮对话。
  uint16_t recordedMs = 0;
  uint16_t httpStatus = 0;
  uint8_t speakerLevel = 0;
  uint32_t playedMs = 0;
  uint8_t playbackPercent = 0;
  bool playbackDurationKnown = false;
  char message[32] = "CONFIGURE GATEWAY";
};

namespace VoiceAssistant {
struct ConfigurationInfo {
  const char *mode;
  const char *state;
};
// Returns fixed diagnostic labels only, never the endpoint or token.
ConfigurationInfo configuration();
bool begin(bool enabled, uint8_t protocol);
const char *prepareProtocol(uint8_t protocol);
// Rebuilds the transport after the gateway config changes. Must only be called
// from the main task. Returns a Chinese error message, or nullptr on success.
const char *applyGateway(const char *http, const char *ws, const char *token);
// Erases the stored gateway config, falls back to the compile-time values and
// rebuilds the transport. Main task only; returns a Chinese error or nullptr.
const char *clearGateway();
enum class SwitchState { Pending, Ready, Failed };
SwitchState protocolState();
void finishProtocol(bool commit);
bool setEnabled(bool enabled);
void setNetworkConnected(bool connected);
enum class Trigger { Hold, Wake };
bool autoEndReady();
void start(bool wifiConnected, Trigger trigger = Trigger::Hold);
void finish();
bool cancel();
void update(uint32_t now);
VoiceStatus status();
bool busy();
}
