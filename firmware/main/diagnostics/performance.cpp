#include "diagnostics/performance.h"
#if APP_DIAGNOSTICS_ENABLED
namespace {
Performance::Measurement measurements[static_cast<unsigned>(Performance::Work::Count)];
}
void Performance::record(Work work, uint32_t elapsedUs) {
  auto &item = measurements[static_cast<unsigned>(work)];
  ++item.calls;
  item.lastUs = elapsedUs;
  item.totalUs += elapsedUs;
  if (elapsedUs > item.maximumUs) item.maximumUs = elapsedUs;
}
Performance::Measurement Performance::snapshot(Work work) {
  return measurements[static_cast<unsigned>(work)];
}
#endif
