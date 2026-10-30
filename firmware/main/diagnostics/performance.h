#pragma once
#include <stdint.h>
#include "core/config.h"
#if APP_DIAGNOSTICS_ENABLED
#include "esp_timer.h"
#endif

// Owned by the main/UI task; no cross-task mutation or extra sampling task.
namespace Performance {
enum class Work : uint8_t { MainLoop, Draw, Transfer, Count };
struct Measurement {
  uint32_t calls = 0;
  uint32_t lastUs = 0;
  uint32_t maximumUs = 0;
  uint64_t totalUs = 0;
};
#if APP_DIAGNOSTICS_ENABLED
void record(Work work, uint32_t elapsedUs);
Measurement snapshot(Work work);
class Scope {
 public:
  explicit Scope(Work work) : work_(work), started_(esp_timer_get_time()) {}
  ~Scope() { record(work_, static_cast<uint32_t>(esp_timer_get_time() - started_)); }
  Scope(const Scope &) = delete;
  Scope &operator=(const Scope &) = delete;
 private:
  Work work_;
  int64_t started_;
};
#else
inline void record(Work, uint32_t) {}
inline Measurement snapshot(Work) { return {}; }
class Scope {
 public:
  explicit constexpr Scope(Work) {}
  Scope(const Scope &) = delete;
  Scope &operator=(const Scope &) = delete;
};
#endif
}
