#include "display/pages/pages.h"
#include "board/board_config.h"
#include "core/config.h"
// ---------- 设备信息页 ----------
namespace StatusScreen {
using namespace UiTheme;
constexpr int kResourceTop = 95;
constexpr int kResourceHeight = 212;
constexpr int kResourceFrameHeight = kResourceHeight - 3;
constexpr int kCardGap = 6;
constexpr int kStorageTop = kResourceTop + kResourceHeight + kCardGap;
constexpr int kDetailTop = 72;
constexpr int kDetailPitch = 19;
constexpr int kBottomPadding = 19;
constexpr int cardHeight(int rows) {
  return kDetailTop + (rows - 1) * kDetailPitch + 8 + kBottomPadding;
}
constexpr int kWifiHeight = cardHeight(3);
constexpr int kStorageHeight = 212;
constexpr int kStorageFrameHeight = kResourceFrameHeight;
constexpr int kWifiTop = kStorageTop + kStorageHeight + kCardGap;
constexpr int kClockHeight = cardHeight(4);
constexpr int kSensorHeight = cardHeight(3);
constexpr int kMicHeight = cardHeight(5);
constexpr int kClockTop = kWifiTop + kWifiHeight + kCardGap;
constexpr int kSensorTop = kClockTop + kClockHeight + kCardGap;
constexpr int kMicTop = kSensorTop + kSensorHeight + kCardGap;

void resourceText(GFXcanvas16 &canvas, const char *text, int x, int y,
                  uint16_t color) {
  canvas.setTextSize(1);
  canvas.setTextColor(color);
  canvas.setCursor(x, y);
  canvas.print(text);
}

void resourceRight(GFXcanvas16 &canvas, const char *text, int right, int y,
                   uint16_t color) {
  resourceText(canvas, text, right - static_cast<int>(strlen(text)) * 6, y, color);
}

void resourceMemoryRow(GFXcanvas16 &canvas, int top, const char *label,
                       uint32_t used, uint32_t total) {
  const uint16_t text = rgb(230, 246, 248);
  const uint16_t muted = rgb(146, 180, 190);
  const uint16_t accent = rgb(92, 217, 223);
  resourceText(canvas, label, 20, top, muted);
  char value[48];
  if (!total) {
    resourceRight(canvas, "NOT AVAILABLE / --%", 220, top, muted);
  } else {
    const uint8_t percent = static_cast<uint8_t>(
        min<uint64_t>(100, (static_cast<uint64_t>(used) * 100 + total / 2) / total));
    if (total >= 1024 * 1024) {
      const uint32_t usedTenths = (static_cast<uint64_t>(used) * 10 + 524288) / 1048576;
      const uint32_t totalTenths = (static_cast<uint64_t>(total) * 10 + 524288) / 1048576;
      snprintf(value, sizeof(value), "%lu.%lu/%lu.%lu MB / %2u%%",
               static_cast<unsigned long>(usedTenths / 10),
               static_cast<unsigned long>(usedTenths % 10),
               static_cast<unsigned long>(totalTenths / 10),
               static_cast<unsigned long>(totalTenths % 10),
               static_cast<unsigned>(percent));
    } else {
      snprintf(value, sizeof(value), "%lu/%lu KB / %2u%%",
               static_cast<unsigned long>(used / 1024),
               static_cast<unsigned long>(total / 1024),
               static_cast<unsigned>(percent));
    }
    resourceRight(canvas, value, 220, top, text);
  }
  canvas.fillRoundRect(20, top + 12, 200, 5, 2, rgb(32, 62, 72));
  const int filled = total ? min<uint64_t>(200, static_cast<uint64_t>(used) * 200 / total) : 0;
  if (filled > 0)
    canvas.fillRoundRect(20, top + 12, filled, 5, 2, accent);
}

void resourceTaskRow(GFXcanvas16 &canvas, const ResourceTaskUsage &task,
                     int y) {
  const uint16_t text = rgb(230, 246, 248);
  char value[32];
  resourceText(canvas, task.name, 20, y, text);
  if (task.cpuValid)
    snprintf(value, sizeof(value), "%u.%u",
             static_cast<unsigned>(task.cpuTenths / 10),
             static_cast<unsigned>(task.cpuTenths % 10));
  else snprintf(value, sizeof(value), "--");
  resourceRight(canvas, value, 145, y, text);
#if APP_DIAGNOSTICS_ENABLED
  snprintf(value, sizeof(value), "%lu",
           static_cast<unsigned long>(task.stackFreeMinimumBytes));
#else
  snprintf(value, sizeof(value), "--");
#endif
  resourceRight(canvas, value, 220, y, text);
}

void drawResources(GFXcanvas16 &canvas, const ResourceSnapshot &resources, int top) {
  if (top >= 307 || top + kResourceHeight <= 95) return;
  const uint16_t text = rgb(230, 246, 248);
  const uint16_t muted = rgb(146, 180, 190);
  const uint16_t border = rgb(44, 82, 94);
  const uint16_t accent = rgb(92, 217, 223);
  canvas.fillRoundRect(10, top, 220, kResourceFrameHeight, 6, rgb(15, 37, 48));
  canvas.drawRoundRect(10, top, 220, kResourceFrameHeight, 6, border);
  resourceText(canvas, "SYSTEM RESOURCES", 20, top + 14, muted);
  char value[32];
  for (uint8_t core = 0; core < 2; ++core) {
    const int x = 20 + core * 106;
    resourceText(canvas, core ? "CPU1" : "CPU0", x, top + 33, muted);
    if (resources.cpuValid[core])
      snprintf(value, sizeof(value), "%u%%",
               static_cast<unsigned>(resources.cpuPercent[core]));
    else snprintf(value, sizeof(value), "--%%");
    resourceRight(canvas, value, x + 94, top + 33, text);
    canvas.fillRoundRect(x, top + 45, 94, 5, 2, rgb(32, 62, 72));
    const int filled = resources.cpuValid[core]
        ? min(94, (static_cast<int>(resources.cpuPercent[core]) * 94 + 50) / 100) : 0;
    if (filled > 0)
      canvas.fillRoundRect(x, top + 45, filled, 5, 2, accent);
  }
  resourceMemoryRow(canvas, top + 55, "RAM", resources.ramUsed, resources.ramTotal);
  resourceMemoryRow(canvas, top + 77, "PSRAM", resources.psramUsed, resources.psramTotal);
  canvas.drawFastHLine(20, top + 104, 200, border);
  resourceText(canvas, "TASK", 20, top + 112, muted);
  resourceRight(canvas, "CPU%", 145, top + 112, muted);
  resourceRight(canvas, "STACK(B)", 220, top + 112, muted);
  if (!resources.tasksValid) {
    resourceText(canvas, "TASK STATS UNAVAILABLE", 20, top + 126, muted);
  } else {
    for (uint8_t i = 0; i < resources.listedTasks; ++i) {
      const ResourceTaskUsage &task = resources.tasks[i];
      const int y = top + 126 + i * 14;
      resourceTaskRow(canvas, task, y);
    }
  }
  snprintf(value, sizeof(value), "TOP %u/%u TASKS",
           static_cast<unsigned>(resources.listedTasks),
           static_cast<unsigned>(resources.taskCount));
  resourceText(canvas, value, 20, top + 188, muted);
  snprintf(value, sizeof(value), "UP %lu:%02lu:%02lu",
           static_cast<unsigned long>(resources.uptimeSeconds / 3600),
           static_cast<unsigned long>(resources.uptimeSeconds / 60 % 60),
           static_cast<unsigned long>(resources.uptimeSeconds % 60));
  resourceRight(canvas, value, 220, top + 188, muted);
}

void cardHeading(GFXcanvas16 &canvas, int top, int height,
                 const char *title, const char *state, uint16_t stateColor,
                 bool selected, uint16_t card, uint16_t border,
                 uint16_t muted, uint16_t accent) {
  canvas.fillRoundRect(10, top, 220, height, 6, card);
  canvas.drawRoundRect(10, top, 220, height, 6, border);
  canvas.setTextSize(1);
  canvas.setTextColor(muted);
  canvas.setCursor(20, top + 14);
  canvas.print(title);
  canvas.setTextSize(2);
  canvas.setTextColor(stateColor);
  canvas.setCursor(20, top + 33);
  canvas.print(state);
  canvas.drawFastHLine(20, top + 59, 200, border);
  if (selected) {
    canvas.drawRoundRect(10, top, 220, height, 6, accent);
    canvas.drawRoundRect(11, top + 1, 218, height - 2, 5, accent);
  }
}

void cardRow(GFXcanvas16 &canvas, int top, int row,
             const char *label, const char *value, uint16_t valueColor,
             uint16_t muted) {
  const int y = top + kDetailTop + row * kDetailPitch;
  canvas.setTextSize(1);
  canvas.setTextColor(muted);
  canvas.setCursor(20, y);
  canvas.print(label);
  canvas.setTextColor(valueColor);
  canvas.setCursor(95, y);
  canvas.print(value);
}

void storageSize(char *value, size_t length, uint32_t bytes) {
  if (bytes >= 1048576) {
    const uint32_t hundredths = (bytes * 100ULL + 524288) / 1048576;
    snprintf(value, length, "%lu.%02luM", static_cast<unsigned long>(hundredths / 100),
             static_cast<unsigned long>(hundredths % 100));
  }
  else
    snprintf(value, length, "%luK", static_cast<unsigned long>((bytes + 1023ULL) / 1024));
}

void drawStorage(GFXcanvas16 &canvas, const StorageReading &storage, int top,
                 bool selecting = false, uint8_t selected = 0) {
  if (top >= 307 || top + kStorageHeight <= 95) return;
  const uint16_t text = rgb(230, 246, 248);
  const uint16_t muted = rgb(146, 180, 190);
  const uint16_t accent = rgb(92, 217, 223);
  // 8 字符分区名；容量列各留 5 字符，列间至少 8px。
  constexpr int sizeRight = 106, usedRight = 144, availRight = 182, percentRight = 220;
  char value[32];
  if (storage.flashValid)
    snprintf(value, sizeof(value), "FLASH %lu MB", static_cast<unsigned long>(storage.flashBytes / 1048576));
  else snprintf(value, sizeof(value), "FLASH --");
  cardHeading(canvas, top, kStorageFrameHeight, "STORAGE / PARTITIONS", value, accent, false,
              rgb(15, 37, 48), rgb(44, 82, 94), muted, accent);
  resourceText(canvas, "PART", 20, top + 72, muted);
  resourceRight(canvas, "SIZE", sizeRight, top + 72, muted);
  resourceRight(canvas, "USED", usedRight, top + 72, muted);
  resourceRight(canvas, "AVAIL", availRight, top + 72, muted);
  resourceRight(canvas, "USE%", percentRight, top + 72, muted);
  canvas.drawFastHLine(20, top + 83, 200, rgb(44, 82, 94));
  const uint8_t first = selecting && selected >= 3 ? selected - 2 : 0;
  const uint8_t rows = min<uint8_t>(3, storage.partitionCount > first ? storage.partitionCount - first : 0);
  for (uint8_t row = 0; row < rows; ++row) {
    const uint8_t index = first + row;
    const StoragePartition &part = storage.partitions[index];
    const int y = top + 94 + row * 24;
    if (selecting && index == selected) canvas.fillRect(16, y - 4, 210, 17, rgb(32, 62, 72));
    snprintf(value, sizeof(value), "%.8s", part.name);
    resourceText(canvas, value, 20, y, text);
    storageSize(value, sizeof(value), part.size);
    resourceRight(canvas, value, sizeRight, y, text);
    const bool known = part.running && storage.firmwareValid;
    if (known) storageSize(value, sizeof(value), storage.firmwareBytes);
    else snprintf(value, sizeof(value), "--");
    resourceRight(canvas, value, usedRight, y, text);
    if (known) storageSize(value, sizeof(value), part.size - storage.firmwareBytes);
    else snprintf(value, sizeof(value), "--");
    resourceRight(canvas, value, availRight, y, text);
    if (known && part.size) snprintf(value, sizeof(value), "%u%%",
        static_cast<unsigned>(storage.firmwareBytes * 100ULL / part.size));
    else snprintf(value, sizeof(value), "--");
    resourceRight(canvas, value, percentRight, y, text);
  }
  if (!storage.partitionCount) resourceText(canvas, "NO PARTITION DATA", 20, top + 94, muted);
  canvas.drawFastHLine(20, top + 160, 200, rgb(44, 82, 94));
  resourceText(canvas, storage.partitionsTruncated ? "PARTITION LIST TRUNCATED" : "FAT: UNMOUNTED", 20, top + 188, muted);
}

void drawStorageDetail(GFXcanvas16 &canvas, const StorageReading &storage, uint8_t index) {
  canvas.fillScreen(STATUS_BG);
  canvas.setTextWrap(false);
  UiDrawing::pageHeader(canvas, "STORAGE DETAIL");
  if (index >= storage.partitionCount) return;
  const StoragePartition &part = storage.partitions[index];
  const bool nvs = part.type == 1 && part.subtype == 2;
  const bool knownNvs = nvs && strcmp(part.name, "nvs") == 0 && storage.nvsValid;
  const bool image = part.running && storage.firmwareValid;
  const bool fat = part.type == 1 && part.subtype == 0x81;
  const uint16_t text = rgb(230, 246, 248), muted = rgb(146, 180, 190), accent = rgb(92, 217, 223);
  char value[40];
  snprintf(value, sizeof(value), "PARTITION / %s", part.name);
  cardHeading(canvas, 95, 212, value, part.running ? "RUNNING APP" : nvs ? "KEY-VALUE" : fat ? "NOT MOUNTED" : "PARTITION",
              accent, false, rgb(15, 37, 48), rgb(44, 82, 94), muted, accent);
  auto row = [&](uint8_t i, const char *label, const char *content) {
    resourceText(canvas, label, 20, 168 + i * 18, muted);
    resourceRight(canvas, content, 220, 168 + i * 18, text);
  };
  if (part.type == 0 && part.subtype == 0) snprintf(value, sizeof(value), "app/factory");
  else if (nvs) snprintf(value, sizeof(value), "data/nvs");
  else if (fat) snprintf(value, sizeof(value), "data/fat");
  else snprintf(value, sizeof(value), "%02X/%02X", part.type, part.subtype);
  row(0, "TYPE", value);
  storageSize(value, sizeof(value), part.size); row(1, "CAPACITY", value);
  if (knownNvs) snprintf(value, sizeof(value), "%lu", static_cast<unsigned long>(storage.nvsUsedEntries));
  else if (image) storageSize(value, sizeof(value), storage.firmwareBytes);
  else snprintf(value, sizeof(value), "--");
  row(2, nvs ? "USED ENTRY" : "USED", value);
  if (knownNvs) snprintf(value, sizeof(value), "%lu", static_cast<unsigned long>(storage.nvsFreeEntries));
  else if (image) storageSize(value, sizeof(value), part.size - storage.firmwareBytes);
  else snprintf(value, sizeof(value), "--");
  row(3, nvs ? "FREE ENTRY" : "AVAIL", value);
  if (knownNvs && storage.nvsTotalEntries) snprintf(value, sizeof(value), "%u%%", static_cast<unsigned>(storage.nvsUsedEntries * 100ULL / storage.nvsTotalEntries));
  else if (image && part.size) snprintf(value, sizeof(value), "%u%%", static_cast<unsigned>(storage.firmwareBytes * 100ULL / part.size));
  else snprintf(value, sizeof(value), "--");
  row(4, nvs ? "ENTRY USE" : "USE", value);
  row(5, "MOUNT", fat ? "UNMOUNTED" : "N/A");
  snprintf(value, sizeof(value), "0x%lX", static_cast<unsigned long>(part.address)); row(6, "OFFSET", value);
  resourceText(canvas, "CLICK: BACK", 14, 311, muted);
}

void draw(GFXcanvas16 &canvas, const IndoorReading &indoor,
          const WifiStatus &wifi, const ClockReading &clock,
          const MicrophoneStatus &microphone, const ResourceSnapshot &resources,
          uint16_t scrollOffset,
          bool scrolling, bool microphonePage, bool selecting,
          uint8_t selection) {
  const uint16_t text = rgb(230, 246, 248);
  const uint16_t muted = rgb(146, 180, 190);
  const uint16_t accent = rgb(92, 217, 223);
  const uint16_t good = rgb(116, 219, 164);
  const uint16_t warning = rgb(255, 187, 104);
  const uint16_t card = rgb(15, 37, 48);
  const uint16_t border = rgb(44, 82, 94);
  canvas.fillScreen(STATUS_BG);
  canvas.setTextWrap(false);
  UiDrawing::pageHeader(canvas, selecting ? "SELECT DEVICE" : "DEVICE STATUS");

  if (selecting && selection == static_cast<uint8_t>(DisplayUI::DeviceCard::Resources)) {
    drawResources(canvas, resources, kResourceTop);
    canvas.drawRoundRect(10, kResourceTop, 220, kResourceFrameHeight, 6, accent);
    canvas.drawRoundRect(11, kResourceTop + 1, 218, kResourceFrameHeight - 2, 5, accent);
    resourceText(canvas, "TURN: DEVICE  CLICK: OPEN", 14, 311, muted);
    return;
  }

  if (selecting && selection == static_cast<uint8_t>(DisplayUI::DeviceCard::Storage)) {
    drawStorage(canvas, resources.storage, 95);
    canvas.drawRoundRect(10, 95, 220, kStorageFrameHeight, 6, accent);
    canvas.drawRoundRect(11, 96, 218, kStorageFrameHeight - 2, 5, accent);
    resourceText(canvas, "TURN: DEVICE  CLICK: OPEN", 14, 311, muted);
    return;
  }

  if (microphonePage) {
    constexpr int micTop = 95;
    cardHeading(canvas, micTop, kMicHeight, "INMP441 MICROPHONE",
                microphone.ready ? "I2S READY" : "I2S ERROR",
                microphone.ready ? good : warning,
                selecting && selection == static_cast<uint8_t>(DisplayUI::DeviceCard::Microphone),
                card, border, muted, accent);
    cardRow(canvas, micTop, 0, "SAMPLES",
            microphone.receiving ? "ACTIVE" : "NONE", text, muted);
    cardRow(canvas, micTop, 1, "CHANNEL",
            microphone.channel == 1 ? "LEFT" : microphone.channel == 2
                ? "RIGHT" : "--", text, muted);
    char value[24];
    snprintf(value, sizeof(value), "%u%%", static_cast<unsigned>(microphone.level));
    cardRow(canvas, micTop, 2, "LEVEL", value, text, muted);
    snprintf(value, sizeof(value), "%u%%", static_cast<unsigned>(microphone.peak));
    cardRow(canvas, micTop, 3, "PEAK", value, text, muted);
    snprintf(value, sizeof(value), "%lu", static_cast<unsigned long>(microphone.framesRead));
    cardRow(canvas, micTop, 4, "FRAMES", value, text, muted);
    resourceText(canvas, selecting ? "TURN: DEVICE  CLICK: OPEN"
                                   : "CLICK: PREV  HOLD: SELECT", 14, 311, muted);
    return;
  }

  // Every device uses the microphone card's title, state, divider and row grid.
  // In selection mode, keep the highlighted card fully inside the viewport.
  const int shift = selecting
      ? selection == 4 ? kSensorTop + kSensorHeight - 307
        : selection == 3 ? kClockTop + kClockHeight - 307
        : kWifiTop - 95
      : static_cast<int>(scrollOffset);
  if (!selecting) {
    drawResources(canvas, resources, kResourceTop - shift);
    drawStorage(canvas, resources.storage, kStorageTop - shift);
  }
  const int wifiTop = kWifiTop - shift;
  const char *wifiState = !wifi.enabled ? "DISABLED"
      : wifi.connected ? "CONNECTED" : "OFFLINE";
  cardHeading(canvas, wifiTop, kWifiHeight, "WI-FI",
              wifiState,
              wifi.connected ? good : warning,
              selecting && selection == 2, card, border, muted, accent);
  char wifiValue[32];
  snprintf(wifiValue, sizeof(wifiValue), "%.22s", wifi.enabled ? wifi.ssid : "--");
  cardRow(canvas, wifiTop, 0, "SSID", wifiValue, text, muted);
  cardRow(canvas, wifiTop, 1, "IP", wifi.connected ? wifi.ip : "--", text, muted);
  if (wifi.enabled && wifi.connected)
    snprintf(wifiValue, sizeof(wifiValue), "%d dBm / %u OF 4",
             wifi.rssi, static_cast<unsigned>(wifi.signalBars));
  else
    snprintf(wifiValue, sizeof(wifiValue), "%.22s", wifi.message);
  cardRow(canvas, wifiTop, 2, wifi.enabled && wifi.connected ? "SIGNAL" : "DETAIL",
          wifiValue, text, muted);

  const int clockTop = kClockTop - shift;
  const char *clockState = !clock.valid ? "NOT SET"
      : clock.ntpSynced ? "NTP CAL" : "RTC SEED";
  cardHeading(canvas, clockTop, kClockHeight, "CLOCK / UTC+8",
              clockState, clock.valid ? good : warning,
              selecting && selection == 3, card, border, muted, accent);
  cardRow(canvas, clockTop, 0, "TIME BASE", "ESP32 SYSTEM", text, muted);
  char rtcValue[24];
  if (!clock.rtcReady) snprintf(rtcValue, sizeof(rtcValue), "NO RTC");
  else if (clock.rtcWriteFailed) snprintf(rtcValue, sizeof(rtcValue), "FAIL %s", clock.lastRtc);
  else snprintf(rtcValue, sizeof(rtcValue), "%s", clock.lastRtc);
  cardRow(canvas, clockTop, 1, "RTC 0x68", rtcValue,
          (clock.rtcReady && !clock.rtcWriteFailed) ? text : warning,
          muted);
  cardRow(canvas, clockTop, 2, "LAST NTP",
          clock.ntpSynced ? clock.lastNtp : wifi.connected ? "WAITING" : "OFFLINE",
          clock.ntpSynced ? text : warning, muted);
  cardRow(canvas, clockTop, 3, "NTP SOURCE", AppSettings::NTP_SERVER, text, muted);

  const int sensorTop = kSensorTop - shift;
  cardHeading(canvas, sensorTop, kSensorHeight, "SHT41 SENSOR",
              indoor.connected ? "CONNECTED" : "OFFLINE",
              indoor.connected ? good : warning,
              selecting && selection == 4, card, border, muted, accent);
  cardRow(canvas, sensorTop, 0, "I2C ADDR", "0x44", text, muted);
  char value[24];
  if (indoor.valid) snprintf(value, sizeof(value), "%.1f C", indoor.temperature);
  else snprintf(value, sizeof(value), "--");
  cardRow(canvas, sensorTop, 1, "TEMP", value,
          indoor.valid ? text : warning, muted);
  if (indoor.valid) snprintf(value, sizeof(value), "%.1f%%", indoor.humidity);
  else snprintf(value, sizeof(value), "--");
  cardRow(canvas, sensorTop, 2, "HUMIDITY", value,
          indoor.valid ? text : warning, muted);

  if (!selecting) {
    const int micTop = kMicTop - shift;
    cardHeading(canvas, micTop, kMicHeight, "INMP441 MICROPHONE",
                microphone.ready ? "I2S READY" : "I2S ERROR",
                microphone.ready ? good : warning,
                false, card, border, muted, accent);
    cardRow(canvas, micTop, 0, "SAMPLES",
            microphone.receiving ? "ACTIVE" : "NONE", text, muted);
    cardRow(canvas, micTop, 1, "CHANNEL",
            microphone.channel == 1 ? "LEFT" : microphone.channel == 2
                ? "RIGHT" : "--", text, muted);
    snprintf(value, sizeof(value), "%u%%", static_cast<unsigned>(microphone.level));
    cardRow(canvas, micTop, 2, "LEVEL", value, text, muted);
    snprintf(value, sizeof(value), "%u%%", static_cast<unsigned>(microphone.peak));
    cardRow(canvas, micTop, 3, "PEAK", value, text, muted);
    snprintf(value, sizeof(value), "%lu",
             static_cast<unsigned long>(microphone.framesRead));
    cardRow(canvas, micTop, 4, "FRAMES", value, text, muted);
  }
  // Keep the fixed title and footer above the scrolling content.
  canvas.fillRect(0, 0, AppSettings::DISPLAY_WIDTH, 95, STATUS_BG);
  UiDrawing::pageHeader(canvas, selecting ? "SELECT DEVICE" : "DEVICE STATUS");
  canvas.fillRect(0, 307, AppSettings::DISPLAY_WIDTH, 13, STATUS_BG);
  canvas.setTextSize(1);
  canvas.setTextColor(muted);
  canvas.setCursor(14, 311);
  canvas.print(selecting ? "TURN: DEVICE  CLICK: OPEN"
                         : scrolling ? "TURN: SCROLL  CLICK: DONE"
                                     : "CLICK: SCROLL  HOLD: SELECT");
}
}


uint16_t StatusScreen::scrollLimit() { return kMicTop + kMicHeight - 307; }
uint8_t StatusScreen::cardAtScroll(uint16_t offset) {
  const int center = 201 + offset;
  return center >= kMicTop ? 5 : center >= kSensorTop ? 4
       : center >= kClockTop ? 3 : center >= kWifiTop ? 2
       : center >= kStorageTop ? 1 : 0;
}
