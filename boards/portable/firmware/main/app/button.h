#pragma once

#include <stdint.h>

class Button {
 public:
  enum class Event { None, Pressed, Held, ClickReleased, HoldReleased };

  constexpr Event update(bool down, uint32_t now) {
    if (!observed_ || raw_ != down) {
      observed_ = true;
      raw_ = down;
      changedAt_ = now;
    }
    // Discard a press that was already present while the board was starting.
    if (!armed_) {
      armed_ = !raw_ && now - changedAt_ >= 250;
      return Event::None;
    }
    if (raw_ != pressed_ && now - changedAt_ >= 25) {
      pressed_ = raw_;
      if (!pressed_) return held_ ? Event::HoldReleased : Event::ClickReleased;
      pressedAt_ = changedAt_;
      held_ = false;
      return Event::Pressed;
    }
    if (raw_ && pressed_ && !held_ && now - pressedAt_ >= 450) {
      held_ = true;
      return Event::Held;
    }
    return Event::None;
  }

  constexpr bool active() const { return armed_ && (raw_ || pressed_); }

 private:
  bool observed_ = false;
  bool armed_ = false;
  bool raw_ = false;
  bool pressed_ = false;
  bool held_ = false;
  uint32_t changedAt_ = 0;
  uint32_t pressedAt_ = 0;
};
