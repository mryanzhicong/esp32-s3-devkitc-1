#pragma once

#include "display/tft_ui.h"
#include "esp_partition.h"

namespace TftFonts {
constexpr auto PartitionSubtype = static_cast<esp_partition_subtype_t>(0x40);
uint32_t imageBytes(const esp_partition_t *partition);
bool load(TftUi::Fonts &fonts);
void release(TftUi::Fonts &fonts);
}
