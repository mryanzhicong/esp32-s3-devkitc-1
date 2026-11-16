#pragma once
#include "voice/audio_format.h"

// A bounded PCM view. The owner allocates storage once and serializes access.
class RecordingBuffer {
 public:
  constexpr void attach(int16_t *data, size_t capacity = VoiceFormat::MAX_RECORD_FRAMES) {
    data_ = data;
    capacity_ = capacity < VoiceFormat::MAX_RECORD_FRAMES ? capacity : VoiceFormat::MAX_RECORD_FRAMES;
    frames_ = 0;
  }
  constexpr void reset() { frames_ = 0; }
  constexpr void append(const int16_t *pcm, size_t count) {
    if (!data_ || !pcm) return;
    const size_t left = capacity_ - frames_;
    if (count > left) count = left;
    for (size_t i = 0; i < count; ++i) data_[frames_ + i] = pcm[i];
    frames_ += count;
  }
  constexpr int16_t *data() const { return data_; }
  constexpr size_t frames() const { return frames_; }
  constexpr uint16_t milliseconds() const {
    return static_cast<uint16_t>(frames_ * 1000 / VoiceFormat::INPUT_RATE);
  }
 private:
  int16_t *data_ = nullptr;
  size_t frames_ = 0;
  size_t capacity_ = 0;
};
