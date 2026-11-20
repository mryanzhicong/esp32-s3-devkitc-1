#include "display/tft_fonts.h"
#include "esp_partition.h"
#include <algorithm>
#include <cstring>

namespace {
constexpr uint32_t FontBytes = 8227312;
constexpr uint32_t ImageBytes = 8260080;
constexpr char FileName[] = "HarmonyOS_Sans_SC_Medium.ttf";
const esp_partition_t *partition = nullptr;
lv_fs_drv_t driver;

void *open(lv_fs_drv_t *, const char *path, lv_fs_mode_t mode) {
  if (*path == '/') ++path;
  if (mode != LV_FS_MODE_RD || std::strcmp(path, FileName)) return nullptr;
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
  if (size && esp_partition_read(partition, offset, buffer, size) != ESP_OK) return LV_FS_RES_FS_ERR;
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

bool TftFonts::available() {
  partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, PartitionSubtype, "font");
  return imageBytes(partition) != 0;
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
  lv_fs_drv_init(&driver);
  driver.letter = 'F';
  driver.cache_size = 4096;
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
  fonts = {font(16), font(20), font(24), font(72)};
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
}

void TftFonts::warmClock(const lv_font_t *font) {
  for (const char digit : "0123456789:") {
    lv_font_glyph_dsc_t glyph{};
    if (digit && lv_font_get_glyph_dsc(font, &glyph, digit, 0)) {
      lv_font_get_glyph_bitmap(&glyph, nullptr);
      lv_font_glyph_release_draw_data(&glyph);
    }
  }
}
