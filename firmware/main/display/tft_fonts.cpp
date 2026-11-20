#include "display/tft_fonts.h"
#include "diagnostics/logging.h"
#include "esp_partition.h"
#include <algorithm>
#include <cstring>

namespace {
constexpr uint32_t FontBytes = 8227312;
constexpr uint32_t ImageBytes = 8260080;
constexpr char FileName[] = "HarmonyOS_Sans_SC_Medium.ttf";
const uint8_t *mappedFont = nullptr;
esp_partition_mmap_handle_t fontMapping = 0;
lv_fs_drv_t driver;

void *open(lv_fs_drv_t *, const char *path, lv_fs_mode_t mode) {
  if (*path == '/') ++path;
  if (!mappedFont || mode != LV_FS_MODE_RD || std::strcmp(path, FileName)) return nullptr;
  return lv_malloc_zeroed(sizeof(uint32_t));
}

lv_fs_res_t close(lv_fs_drv_t *, void *file) {
  lv_free(file);
  return LV_FS_RES_OK;
}

lv_fs_res_t read(lv_fs_drv_t *, void *file, void *buffer, uint32_t count, uint32_t *actual) {
  auto &offset = *static_cast<uint32_t *>(file);
  *actual = 0;
  const auto size = std::min(count, FontBytes - offset);
  if (size) std::memcpy(buffer, mappedFont + offset, size);
  offset += size;
  *actual = size;
  return LV_FS_RES_OK;
}

lv_fs_res_t seek(lv_fs_drv_t *, void *file, uint32_t position, lv_fs_whence_t origin) {
  auto &offset = *static_cast<uint32_t *>(file);
  int64_t next = position;
  if (origin == LV_FS_SEEK_CUR) next = offset + static_cast<int64_t>(static_cast<int32_t>(position));
  if (origin == LV_FS_SEEK_END) next = FontBytes + static_cast<int64_t>(static_cast<int32_t>(position));
  if (next < 0 || next > FontBytes) return LV_FS_RES_INV_PARAM;
  offset = static_cast<uint32_t>(next);
  return LV_FS_RES_OK;
}

lv_fs_res_t tell(lv_fs_drv_t *, void *file, uint32_t *position) {
  *position = *static_cast<uint32_t *>(file);
  return LV_FS_RES_OK;
}
}

uint32_t TftFonts::imageBytes(const esp_partition_t *candidate) {
  const uint8_t signature[] = {0, 1, 0, 0};
  constexpr char LicenseMarker[] = "License Notice";
  uint8_t header[sizeof(signature)];
  char marker[sizeof(LicenseMarker) - 1];
  if (!candidate || candidate->size < ImageBytes ||
      esp_partition_read(candidate, 0, header, sizeof header) != ESP_OK ||
      std::memcmp(header, signature, sizeof header) != 0 ||
      esp_partition_read(candidate, FontBytes, marker, sizeof marker) != ESP_OK ||
      std::memcmp(marker, LicenseMarker, sizeof marker) != 0) return 0;
  return ImageBytes;
}

bool TftFonts::load(TftUi::Fonts &fonts) {
  const auto *partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, PartitionSubtype, "font");
  if (!imageBytes(partition)) return false;

  // Font reads during rendering go through the mapped Flash cache instead
  // of issuing SPI Flash operations that may allocate internal bounce buffers.
  const void *mapping = nullptr;
  const esp_err_t error = esp_partition_mmap(partition, 0, FontBytes, ESP_PARTITION_MMAP_DATA,
                                             &mapping, &fontMapping);
  if (error != ESP_OK) {
    ESP_LOGE(LogTags::Display, "TFT font mapping failed: %s", esp_err_to_name(error));
    return false;
  }
  mappedFont = static_cast<const uint8_t *>(mapping);

  lv_fs_drv_init(&driver);
  driver.letter = 'F';
  driver.open_cb = open;
  driver.close_cb = close;
  driver.read_cb = read;
  driver.seek_cb = seek;
  driver.tell_cb = tell;
  lv_fs_drv_register(&driver);
  const auto font = [](unsigned size) {
    return lv_freetype_font_create("F:/HarmonyOS_Sans_SC_Medium.ttf",
                                   LV_FREETYPE_FONT_RENDER_MODE_BITMAP, size,
                                   LV_FREETYPE_FONT_STYLE_NORMAL);
  };
  fonts = {font(16), font(20), font(24), font(52)};
  if (fonts.body && fonts.subtitle && fonts.title && fonts.time) return true;
  release(fonts);
  return false;
}

void TftFonts::release(TftUi::Fonts &fonts) {
  const lv_font_t *all[] = {fonts.body, fonts.subtitle, fonts.title, fonts.time};
  for (auto *font : all) {
    if (font) lv_freetype_font_delete(const_cast<lv_font_t *>(font));
  }
  fonts = {};
  if (mappedFont) {
    esp_partition_munmap(fontMapping);
    mappedFont = nullptr;
  }
}
