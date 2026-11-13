#pragma once
#include "voice/assistant.h"
#include "voice/recording_buffer.h"

// Protocol workers own a session and protect it with their existing lock.
// Transport-specific connection/ACK flags stay with the transport.
struct VoiceSession {
  VoiceStatus status;
  RecordingBuffer recording;

  constexpr bool busy() const {
    return status.workerActive || status.stage == VoiceStage::Recording ||
           status.stage == VoiceStage::Uploading || status.stage == VoiceStage::Playing ||
           status.stage == VoiceStage::Cancelling;
  }

  constexpr void transition(VoiceStage stage, uint32_t now, const char *message,
                  uint16_t httpStatus = 0) {
    status.stage = stage;
    status.stageStartedMs = now;
    status.httpStatus = httpStatus;
    size_t i = 0;
    while (i + 1 < sizeof(status.message) && message[i]) {
      status.message[i] = message[i];
      ++i;
    }
    status.message[i] = 0;
  }
  constexpr void start(uint32_t now, bool workerActive) {
    recording.reset();
    status = {};
    status.workerActive = workerActive;
    transition(VoiceStage::Recording, now, "RECORDING");
  }
  constexpr void beginUpload(uint32_t now) {
    status.workerActive = true;
    transition(VoiceStage::Uploading, now, "THINKING");
  }
  constexpr void capture(const int16_t *samples, size_t frames) {
    if (status.stage != VoiceStage::Recording) return;
    recording.append(samples, frames);
    status.recordedMs = recording.milliseconds();
  }
};
