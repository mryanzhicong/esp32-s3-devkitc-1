#include "display/pages/pages.h"
#include "display/screen.h"
#include "diagnostics/performance.h"
using DisplayUI::Page;
namespace {
bool hasNumber(Page page) {
  return page == Page::Ai || page == Page::Indoor || page == Page::Weather || page == Page::Device;
}
bool isMenu(Page page) { return page >= Page::Menu && page <= Page::EditLightBrightness; }
bool isEditing(Page page) { return page >= Page::EditStyle && page <= Page::EditLightBrightness; }
bool isSettings(Page page) { return page == Page::Settings || isMenu(page); }
}
// ---------- 顶部时钟与页面切换 ----------
void ClockWidget::draw(GFXcanvas16 &canvas, const ClockReading &clock,
                       const WifiStatus &wifi, uint16_t background,
                       DisplayUI::Page page) {
  using namespace UiTheme;
  canvas.fillRect(0, 0, 240, 24, background);
  const uint16_t headerText = rgb(223, 239, 241);
  canvas.setTextSize(2);
  canvas.setTextColor(headerText);
  canvas.setCursor(8, 4);
  canvas.print(clock.time);
  if (hasNumber(page)) {
    char counter[6];
    snprintf(counter, sizeof(counter), "%02u/04",
             static_cast<unsigned>(page == Page::Ai ? 1 : page == Page::Indoor ? 2 :
                                   page == Page::Weather ? 3 : 4));
    canvas.setTextSize(1);
    canvas.setTextColor(rgb(146, 184, 180));
    // 小号页码与 2 倍字体的页面标题底边对齐。
    canvas.setCursor(198, 55);
    canvas.print(counter);
  }
  // 数字和单位分为两行，共用中心，位数变化时仍上下居中。
  constexpr int speedCenterX = 191;
  char speed[16];
  const bool megabytes = wifi.bytesPerSecond >= 1024UL * 1024;
  const uint32_t divisor = megabytes ? 1024UL * 1024 : 1024;
  if (wifi.speedAvailable) {
    const uint32_t tenths = static_cast<uint64_t>(wifi.bytesPerSecond) * 10 / divisor;
    snprintf(speed, sizeof(speed), "%lu.%lu",
             static_cast<unsigned long>(tenths / 10),
             static_cast<unsigned long>(tenths % 10));
  } else snprintf(speed, sizeof(speed), "--");
  canvas.setTextSize(1);
  canvas.setTextColor(headerText);
  canvas.setCursor(speedCenterX - static_cast<int>(strlen(speed)) * 3, 3);
  canvas.print(speed);
  canvas.setCursor(speedCenterX - 9, 12);
  canvas.print(megabytes ? "M/s" : "K/s");
  const uint16_t active = headerText;
  const uint16_t inactive = rgb(76, 101, 108);
  // 图标约 16px 高，与 2 倍字体的时间等高；弧线为单像素。
  canvas.fillCircle(220, 18, 1, wifi.signalBars >= 1 ? active : inactive);
  UiDrawing::colorArc(canvas, 220, 18, 5, 0, 210, 330,
                      wifi.signalBars >= 2 ? active : inactive);
  UiDrawing::colorArc(canvas, 220, 18, 9, 0, 210, 330,
                      wifi.signalBars >= 3 ? active : inactive);
  UiDrawing::colorArc(canvas, 220, 18, 14, 0, 210, 330,
                      wifi.signalBars >= 4 ? active : inactive);
  if (!wifi.connected) canvas.drawLine(208, 4, 232, 20, headerText);
}
bool DisplayUI::begin() {
  return DisplayDriver::begin();
}

void DisplayUI::draw(const Frame &frame, const View &view) {
  const auto &[now, indoor, wifi, clock, weather, microphone, voice, resources] = frame;
  const auto &[page, indoorStyle, theme, deviceScrollOffset, deviceScrolling,
               menuSelection, menuScrollOffset, deviceSelection, logOffset,
               soundEnabled, soundVolume, voiceEnabled, voiceStopping,
               reverseKnob, rotated180, screenTimeout,
               lightEnabled, lightColor, lightBrightness] = view;
  if (!DisplayDriver::ready()) return;
  Performance::Scope measured(Performance::Work::Draw);
  GFXcanvas16 &canvas = DisplayDriver::canvas();
  static Page previousPage = Page::Indoor;
  static uint8_t previousStyle = 2;
  static uint8_t previousTheme = 0;
  static VoiceStage previousVoiceStage = VoiceStage::Unconfigured;
  static uint32_t previousClockSecond = 0;
  static char previousHomeDate[sizeof(clock.date)] = {};
  static uint8_t previousMenuSelection = 0;
  static uint16_t previousMenuScrollOffset = 0;
  const bool microphonePage = page == Page::DeviceSelect &&
      deviceSelection == static_cast<uint8_t>(DisplayUI::DeviceCard::Microphone);
  const uint16_t background = page == Page::Weather ? UiTheme::WEATHER_BG
                              : page == Page::Device || page == Page::Ai || page == Page::DeviceSelect || page == Page::DeviceLog || page == Page::ResourceTasks || page == Page::StorageList || page == Page::StorageDetail || page == Page::Wifi
                                  ? UiTheme::STATUS_BG
                              : isSettings(page) ? UiTheme::MENU_BG
                              : indoorStyle == 0 ? UiTheme::STATUS_BG
                              : indoorStyle == 1 ? UiTheme::SCALE_BG
                                                 : UiTheme::COLUMN_BG;
  const bool fullRefresh = DisplayDriver::takeRotationChanged() || page != previousPage || theme != previousTheme ||
                           (page == Page::Ai && voice.stage != previousVoiceStage) ||
                           (page == Page::Home && strcmp(clock.date, previousHomeDate) != 0) ||
                           (page == Page::Indoor && indoorStyle != previousStyle);
  if (page == Page::Home) HomeScreen::draw(canvas, clock, now);
  else if (page == Page::Weather) WeatherScreen::draw(canvas, weather, wifi);
  else if (page == Page::Ai) AiScreen::draw(canvas, now, voice, microphone);
  else if (page == Page::ResourceTasks) ResourceTaskScreen::draw(canvas, resources, logOffset);
  else if (page == Page::StorageList) {
    canvas.fillScreen(UiTheme::STATUS_BG);
    canvas.setTextWrap(false);
    UiDrawing::pageHeader(canvas, "STORAGE");
    StatusScreen::drawStorage(canvas, resources.storage, 95, true, logOffset);
    StatusScreen::resourceText(canvas, "TURN:SEL CLICK:OPEN HOLD:BACK", 14, 311, UiTheme::rgb(146, 180, 190));
  }
  else if (page == Page::StorageDetail) StatusScreen::drawStorageDetail(canvas, resources.storage, logOffset);
  else if (page == Page::Wifi) WifiScreen::draw(canvas);
  else if (page == Page::Device || page == Page::DeviceSelect)
    StatusScreen::draw(canvas, indoor, wifi, clock, microphone, resources,
                       deviceScrollOffset, deviceScrolling,
                       microphonePage, page == Page::DeviceSelect, deviceSelection);
  else if (page == Page::DeviceLog)
    DeviceLogScreen::draw(canvas, static_cast<DeviceKind>(deviceSelection - 2), logOffset);
  else if (page == Page::Settings || isMenu(page))
    SettingsMenu::draw(canvas, indoorStyle, theme, wifi, menuSelection,
                       menuScrollOffset,
                       soundEnabled,
                       soundVolume, voiceEnabled, voiceStopping,
                       reverseKnob, rotated180, screenTimeout,
                       lightEnabled, lightColor, lightBrightness,
                       isMenu(page), isEditing(page));
  else if (indoorStyle == 0) InstrumentDashboard::draw(canvas, indoor);
  else if (indoorStyle == 1) HorizontalScales::draw(canvas, indoor);
  else VerticalMeters::draw(canvas, indoor);
  if (hasNumber(page) || page == Page::DeviceSelect || page == Page::DeviceLog || page == Page::ResourceTasks || page == Page::StorageList || page == Page::StorageDetail || page == Page::Wifi)
    ClockWidget::draw(canvas, clock, wifi, background, page);
  if (page == Page::Home && !fullRefresh) {
    DisplayDriver::presentRows(100, 65, theme);
  } else if (page == Page::Ai && (voice.stage == VoiceStage::Recording ||
                           voice.stage == VoiceStage::Uploading ||
                           voice.stage == VoiceStage::Playing ||
                           (voice.stage == VoiceStage::Done &&
                            now - voice.stageStartedMs < 1000)) && !fullRefresh) {
    if (now / 1000 != previousClockSecond)
      DisplayDriver::presentRows(0, 49, theme);
    DisplayDriver::presentRows(95, 75, theme);
    if (voice.stage == VoiceStage::Recording || voice.stage == VoiceStage::Playing)
      DisplayDriver::presentRows(200, 82, theme);
  } else if (isMenu(page) && !fullRefresh) {
    // 滚动时只传内容区；编辑值时只传当前行，标题和底栏保持固定。
    DisplayDriver::presentRows(0, 49, theme);
    if (menuScrollOffset != previousMenuScrollOffset) {
      DisplayDriver::presentRows(49, 248, theme);
    } else {
      if (menuSelection != previousMenuSelection) {
        const int oldTop = SettingsMenu::rowTop(previousMenuSelection) - menuScrollOffset;
        const int oldStart = max(49, oldTop);
        const int oldEnd = min(297, oldTop + 30);
        if (oldEnd > oldStart)
          DisplayDriver::presentRows(oldStart, oldEnd - oldStart, theme);
      }
      const int top = SettingsMenu::rowTop(menuSelection) - menuScrollOffset;
      const int start = max(49, top);
      const int end = min(297, top + 30);
      if (end > start) DisplayDriver::presentRows(start, end - start, theme);
    }
  } else {
    DisplayDriver::present(theme);
  }
  previousPage = page;
  previousStyle = indoorStyle;
  previousTheme = theme;
  previousVoiceStage = voice.stage;
  previousClockSecond = now / 1000;
  snprintf(previousHomeDate, sizeof(previousHomeDate), "%s", clock.date);
  previousMenuSelection = menuSelection;
  previousMenuScrollOffset = menuScrollOffset;
}

void DisplayUI::setAwake(bool awake) { DisplayDriver::setAwake(awake); }
bool DisplayUI::setRotation(bool rotated180) {
  return DisplayDriver::setRotation(rotated180);
}
int DisplayUI::menuRowTop(uint8_t index) {
  return SettingsMenu::rowTop(index);
}
uint16_t DisplayUI::deviceScrollLimit() { return StatusScreen::scrollLimit(); }
uint8_t DisplayUI::deviceAtScroll(uint16_t offset) { return StatusScreen::cardAtScroll(offset); }
