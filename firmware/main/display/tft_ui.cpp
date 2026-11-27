#include "display/tft_ui.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace TftUi {
namespace {

constexpr int CaptionWidth = 208;
constexpr int CaptionLines = 3;
constexpr int CaptionLineSpacing = 2;
constexpr uint32_t QrPaper = 0xFFFFFF;
// The default hotspot QR fits at 3 px per module on this canvas.
constexpr int QrCanvasSize = 111;
constexpr int QrTileSize = 119;

lv_obj_t *box(lv_obj_t *parent, int x, int y, int width, int height,
              uint32_t color, int radius = 0) {
  auto *obj = lv_obj_create(parent);
  lv_obj_remove_style_all(obj);
  lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_pos(obj, x, y);
  lv_obj_set_size(obj, width, height);
  lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
  lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(obj, radius, 0);
  return obj;
}

lv_obj_t *label(lv_obj_t *parent, int x, int y, int width, const lv_font_t *font,
                uint32_t color, const char *text, lv_text_align_t align = LV_TEXT_ALIGN_CENTER) {
  auto *obj = lv_label_create(parent);
  lv_obj_set_pos(obj, x, y);
  lv_obj_set_width(obj, width);
  lv_obj_set_style_text_font(obj, font, 0);
  lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
  lv_obj_set_style_text_align(obj, align, 0);
  lv_label_set_text(obj, text);
  return obj;
}

void updateText(lv_obj_t *obj, const char *text) {
  if (std::strcmp(lv_label_get_text(obj), text) != 0) lv_label_set_text(obj, text);
}

lv_obj_t *arc(lv_obj_t *parent, int x, int y, int size, int width,
              int start, int end, int value, uint32_t track, uint32_t color) {
  auto *obj = lv_arc_create(parent);
  lv_obj_set_pos(obj, x, y);
  lv_obj_set_size(obj, size, size);
  lv_arc_set_bg_angles(obj, start, end);
  lv_arc_set_value(obj, value);
  lv_obj_set_style_arc_width(obj, width, LV_PART_MAIN);
  lv_obj_set_style_arc_width(obj, width, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(obj, lv_color_hex(track), LV_PART_MAIN);
  lv_obj_set_style_arc_color(obj, lv_color_hex(color), LV_PART_INDICATOR);
  lv_obj_set_style_arc_rounded(obj, true, LV_PART_MAIN);
  lv_obj_set_style_arc_rounded(obj, true, LV_PART_INDICATOR);
  lv_obj_remove_style(obj, nullptr, LV_PART_KNOB);
  lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
  return obj;
}

size_t nextCharacter(std::string_view text, size_t at) {
  size_t next = at + 1;
  while (next < text.size() && (static_cast<unsigned char>(text[next]) & 0xC0) == 0x80) ++next;
  return next;
}

bool wordCharacter(std::string_view character) {
  return character.size() == 1 &&
         (std::isalnum(static_cast<unsigned char>(character.front())) || character == "_");
}

bool canWrapBetween(std::string_view left, std::string_view right, bool separated) {
  constexpr std::string_view opening = "（［｛《〈「『【〔〖“‘([{";
  constexpr std::string_view closing = "，。！？、；：）］｝》〉」』】〕〗”’…％,.!?;:)]}%";
  return opening.find(left) == opening.npos && closing.find(right) == closing.npos &&
         (separated || !(wordCharacter(left) && wordCharacter(right)));
}

// Insert explicit line breaks while keeping closing punctuation with its preceding text.
std::string wrapCaption(std::string_view text, const lv_font_t *font) {
  std::string wrapped;
  wrapped.reserve(text.size());
  std::string line;
  for (size_t paragraph = 0; paragraph < text.size();) {
    const size_t separator = text.find_first_of("\r\n", paragraph);
    const auto content = text.substr(paragraph, separator - paragraph);
    size_t start = 0;
    while (start < content.size()) {
      line.clear();
      size_t fit = start;
      size_t lastBreak = start;
      std::string_view previous = " ";
      while (fit < content.size()) {
        const size_t end = nextCharacter(content, fit);
        const auto character = content.substr(fit, end - fit);
        line.append(character);
        lv_point_t size{};
        lv_text_get_size(&size, line.c_str(), font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_EXPAND);
        if (size.x > CaptionWidth && fit > start) break;

        const bool space = character == " " || character == "\t";
        if (!space) previous = character;
        const size_t following = content.find_first_not_of(" \t", end);
        if (following == content.npos ||
            canWrapBetween(previous,
                           content.substr(following, nextCharacter(content, following) - following),
                           space || following != end)) {
          lastBreak = end;
        }
        fit = end;
      }
      const size_t end = fit == content.size() || lastBreak == start ? fit : lastBreak;
      const auto piece = content.substr(start, end - start);
      const size_t last = piece.find_last_not_of(" \t");
      if (last != piece.npos) wrapped.append(piece.substr(0, last + 1));
      start = content.find_first_not_of(" \t", end);
      if (start < content.size()) wrapped.push_back('\n');
    }
    if (separator == text.npos) break;
    wrapped.push_back('\n');
    paragraph = separator + (text.substr(separator, 2) == "\r\n" ? 2 : 1);
  }
  return wrapped;
}
}  // namespace

View::View(const Fonts &fonts) : fonts_(fonts) {}

void View::setLightTheme(bool enabled) {
  const auto *palette = &UiTheme::forLightMode(enabled);
  if (palette_ != palette) {
    palette_ = palette;
    themeChanged_ = true;
  }
}

void View::start(Page page) {
  if (!screen_) screen_ = lv_screen_active();
  lv_obj_clean(screen_);
  lv_obj_remove_style_all(screen_);
  lv_obj_remove_flag(screen_, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_color(screen_, lv_color_hex(palette_->background), 0);
  lv_obj_set_style_bg_opa(screen_, LV_OPA_COVER, 0);
  page_ = page;
  themeChanged_ = false;
  status_ = nullptr;
  toast_ = nullptr;
  qrPayload_.clear();
  captionSource_.clear();
  wrappedReply_.clear();
}

void View::statusBar(Status status) {
  if (status_ && status.aiReady == lastStatus_.aiReady && status.muted == lastStatus_.muted &&
      status.wifiBars == lastStatus_.wifiBars && status.wakeListening == lastStatus_.wakeListening) return;
  if (status_) lv_obj_delete(status_);
  lastStatus_ = status;
  const bool offline = page_ == Page::Clock && status.wifiBars == 0;
  status_ = box(screen_, 0, 0, Size, offline ? 51 : 30, palette_->background);
  const uint32_t aiColor = status.aiReady ? palette_->normal : palette_->secondary;
  box(status_, 12, 17, 6, 6, aiColor, LV_RADIUS_CIRCLE);
  label(status_, 24, 10, 40, fonts_.body, aiColor, status.wakeListening ? "监听" : "AI", LV_TEXT_ALIGN_LEFT);
  if (status.muted) label(status_, 66, 10, 108, fonts_.body, palette_->secondary, "静音");
  for (int i = 0; i < 4; ++i) {
    const int height = 4 + 3 * i;
    box(status_, 203 + 7 * i, 24 - height, 4, height,
        i < status.wifiBars ? palette_->accent : palette_->track, 1);
  }
  if (offline) {
    auto *banner = box(status_, 12, 30, 216, 21, palette_->track, 5);
    label(banner, 0, 1, 216, fonts_.body, palette_->warning, "Wi-Fi 已断开");
  }
}

void View::clock(const char *time, const char *date, const Reading &reading, Status status) {
  if (page_ != Page::Clock || themeChanged_) {
    start(Page::Clock);
    time_ = label(screen_, 12, 63, 216, fonts_.time, palette_->text, time);
    date_ = label(screen_, 12, 137, 216, fonts_.subtitle, palette_->secondary, date);
    box(screen_, 12, 177, 216, 1, palette_->track);
    temperature_ = label(screen_, 12, 193, 108, fonts_.title, palette_->accent, "");
    humidity_ = label(screen_, 120, 193, 108, fonts_.title, palette_->accent, "");
  }
  statusBar(status);
  updateText(time_, time);
  updateText(date_, date);
  char value[24];
  std::snprintf(value, sizeof(value), "%.1f °C", reading.temperature);
  updateText(temperature_, std::isfinite(reading.temperature) ? value : "— °C");
  std::snprintf(value, sizeof(value), "%.0f%%", reading.humidity);
  updateText(humidity_, std::isfinite(reading.humidity) ? value : "— %");
}

View::Gauge View::gauge(int x, const char *unit) {
  auto *track = arc(screen_, x, 90, 96, 7, 135, 45, 0, palette_->track, palette_->accent);
  auto *value = label(screen_, x, 115, 96, fonts_.title, palette_->text, "");
  label(screen_, x, 144, 96, fonts_.body, palette_->secondary, unit);
  auto *category = label(screen_, x, 181, 96, fonts_.body, palette_->normal, "");
  return {track, value, category};
}

void View::environment(const Reading &reading, Status status) {
  if (page_ != Page::Environment || themeChanged_) {
    start(Page::Environment);
    label(screen_, 12, 43, 216, fonts_.title, palette_->text, "室内环境");
    temperatureGauge_ = gauge(16, "温度 °C");
    humidityGauge_ = gauge(128, "湿度 %");
  }
  statusBar(status);
  auto update = [](const Gauge &gauge, float value, float percent,
                   const char *format, const char *category) {
    const bool valid = std::isfinite(value);
    char text[24] = "—";
    if (valid) std::snprintf(text, sizeof(text), format, value);
    updateText(gauge.value, text);
    updateText(gauge.category, valid && category ? category : "");
    lv_arc_set_value(gauge.arc, valid ? static_cast<int>(std::clamp(percent, 0.0f, 100.0f)) : 0);
  };
  update(temperatureGauge_, reading.temperature, (reading.temperature + 10) * 2,
         "%.1f", reading.temperatureLabel);
  update(humidityGauge_, reading.humidity, reading.humidity, "%.0f", reading.humidityLabel);
}

void View::connection(const char *ssid, const char *address, const char *qrPayload,
                      const char *wifi, Status status) {
  const bool newPage = page_ != Page::Connection || themeChanged_;
  if (newPage) {
    start(Page::Connection);
    label(screen_, 12, 28, 216, fonts_.title, palette_->text, "设备连接");
    qrTile_ = box(screen_, (Size - QrTileSize) / 2, 59, QrTileSize, QrTileSize, QrPaper);
    qr_ = lv_qrcode_create(qrTile_);
    lv_qrcode_set_size(qr_, QrCanvasSize);
    lv_qrcode_set_light_color(qr_, lv_color_white());
    lv_qrcode_set_dark_color(qr_, lv_color_black());
    lv_qrcode_set_quiet_zone(qr_, true);
    lv_obj_center(qr_);
    qrError_ = label(screen_, 12, 102, 216, fonts_.body, palette_->warning, "二维码不可用");
    ssid_ = label(screen_, 12, 181, 216, fonts_.body, palette_->text, "");
    lv_obj_set_height(ssid_, lv_font_get_line_height(fonts_.body));
    lv_label_set_long_mode(ssid_, LV_LABEL_LONG_DOT);
    address_ = label(screen_, 12, 199, 216, fonts_.body, palette_->accent, "");
    wifi_ = label(screen_, 12, 217, 216, fonts_.body, palette_->secondary, "");
    lv_label_set_long_mode(address_, LV_LABEL_LONG_CLIP);
    lv_label_set_long_mode(wifi_, LV_LABEL_LONG_CLIP);
  }
  statusBar(status);
  if (newPage || ssidSource_ != ssid) {
    ssidSource_ = ssid;
    lv_label_set_text(ssid_, ssid);
  }
  updateText(address_, address);
  updateText(wifi_, wifi);
  if (newPage || qrPayload_ != qrPayload) {
    qrPayload_ = qrPayload;
    const bool ready = !qrPayload_.empty() &&
        lv_qrcode_update(qr_, qrPayload_.data(), qrPayload_.size()) == LV_RESULT_OK;
    lv_obj_set_flag(qrTile_, LV_OBJ_FLAG_HIDDEN, !ready);
    lv_obj_set_flag(qrError_, LV_OBJ_FLAG_HIDDEN, ready);
  }
}

void View::device(const Firmware &firmware, Status status) {
  const bool newPage = page_ != Page::Device || themeChanged_;
  if (newPage) {
    start(Page::Device);
    label(screen_, 12, 26, 216, fonts_.title, palette_->text, "设备与更新");
    firmwareVersion_ = label(screen_, 12, 58, 216, fonts_.subtitle, palette_->accent, "");
    firmwarePartition_ = label(screen_, 12, 84, 216, fonts_.body, palette_->text, "");
    firmwareState_ = label(screen_, 12, 106, 216, fonts_.body, palette_->text, "");
    firmwareCheck_ = label(screen_, 12, 130, 216, fonts_.body, palette_->secondary, "");
    firmwareResult_ = label(screen_, 12, 150, 216, fonts_.body, palette_->secondary, "");
    lv_label_set_long_mode(firmwareResult_, LV_LABEL_LONG_DOT);
    firmwareBar_ = lv_bar_create(screen_);
    lv_obj_set_pos(firmwareBar_, 12, 180);
    lv_obj_set_size(firmwareBar_, 216, 8);
    lv_bar_set_range(firmwareBar_, 0, 100);
    lv_obj_set_style_bg_color(firmwareBar_, lv_color_hex(palette_->track), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(firmwareBar_, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(firmwareBar_, lv_color_hex(palette_->accent), LV_PART_INDICATOR);
    lv_obj_set_style_radius(firmwareBar_, 4, LV_PART_MAIN);
    lv_obj_set_style_radius(firmwareBar_, 4, LV_PART_INDICATOR);
    lv_obj_remove_flag(firmwareBar_, LV_OBJ_FLAG_CLICKABLE);
    firmwareHint_ = label(screen_, 12, 200, 216, fonts_.body, palette_->accent, "");
  }
  statusBar(status);
  char line[64];
  std::snprintf(line, sizeof(line), "版本 %s",
                firmware.version && *firmware.version ? firmware.version : "—");
  updateText(firmwareVersion_, line);
  std::snprintf(line, sizeof(line), "运行分区 %s%s",
                firmware.partition && *firmware.partition ? firmware.partition : "—",
                firmware.pendingVerify ? " · 待确认" : "");
  updateText(firmwarePartition_, line);
  if (firmware.busy) {
    std::snprintf(line, sizeof(line), "%s", firmware.stage ? firmware.stage : "正在更新");
  } else if (firmware.skipVersion && *firmware.skipVersion) {
    std::snprintf(line, sizeof(line), "已跳过 %s", firmware.skipVersion);
  } else if (firmware.candidate && *firmware.candidate) {
    std::snprintf(line, sizeof(line), "服务器新版本 %s", firmware.candidate);
  } else {
    std::snprintf(line, sizeof(line), "服务器版本 —");
  }
  updateText(firmwareState_, line);
  std::snprintf(line, sizeof(line), "上次检查 %s",
                firmware.check && *firmware.check ? firmware.check : "从未");
  updateText(firmwareCheck_, line);
  updateText(firmwareResult_, firmware.result ? firmware.result : "");
  lv_obj_set_flag(firmwareBar_, LV_OBJ_FLAG_HIDDEN, !firmware.busy);
  if (firmware.busy)
    lv_bar_set_value(firmwareBar_, std::min<unsigned>(firmware.progress, 100), LV_ANIM_OFF);
  updateText(firmwareHint_, firmware.busy ? "" : (firmware.hint ? firmware.hint : ""));
}

void View::showReplyPage(std::size_t start) {
  replyPageStart_ = start;
  std::size_t end = start;
  for (int line = 0; line < CaptionLines; ++line) {
    end = wrappedReply_.find('\n', end);
    if (end == std::string::npos) break;
    ++end;
  }
  const bool more = end < wrappedReply_.size();
  replyNextPage_ = more ? end : std::string::npos;
  const auto text = more ? wrappedReply_.substr(start, end - start - 1) : wrappedReply_.substr(start);
  updateText(caption_, text.c_str());
  updateText(voiceHint_, more ? "短按下一页" : start > 0 ? "短按回第一页" : "");
  lv_obj_set_y(caption_, 0);
  lv_obj_update_layout(captionWindow_);
  lv_obj_scroll_to_y(captionWindow_, 0, LV_ANIM_OFF);
  if (start == 0 && !more) {
    const int spare = lv_obj_get_height(captionWindow_) - lv_obj_get_height(caption_);
    lv_obj_set_y(caption_, std::max(0, spare / 2));
  }
}

bool View::nextReplyPage() {
  if (page_ != Page::Conversation || stage_ != Stage::Done ||
      (replyPageStart_ == 0 && replyNextPage_ == std::string::npos)) return false;
  showReplyPage(replyNextPage_ == std::string::npos ? 0 : replyNextPage_);
  return true;
}

void View::setupVoiceArt(Stage stage) {
  lv_obj_clean(voiceArt_);
  lv_obj_set_y(voiceArt_, stage == Stage::Listening ? 47 : 25);
  const auto accent = palette_->accent;
  const auto track = palette_->track;
  if (stage == Stage::Listening) {
    voiceParts_[0] = arc(voiceArt_, 3, 3, 114, 4, 0, 360, 100, track, accent);
    lv_arc_set_rotation(voiceParts_[0], 270);
    arc(voiceArt_, 20, 20, 80, 2, 0, 360, 100, track, track);
    arc(voiceArt_, 36, 36, 48, 2, 0, 360, 100, track, accent);
    voiceParts_[1] = box(voiceArt_, 0, 0, 12, 12, accent, LV_RADIUS_CIRCLE);
  } else if (stage == Stage::Thinking) {
    voiceParts_[0] = arc(voiceArt_, 27, 27, 66, 4, 0, 120, 100, track, accent);
    voiceParts_[1] = arc(voiceArt_, 39, 39, 42, 3, 0, 150, 100, track, accent);
    for (int i = 0; i < 2; ++i)
      lv_obj_set_style_arc_opa(voiceParts_[i], LV_OPA_TRANSP, LV_PART_MAIN);
    box(voiceArt_, 56, 56, 8, 8, accent, LV_RADIUS_CIRCLE);
  } else if (stage == Stage::Replying) {
    for (int i = 0; i < 7; ++i)
      voiceParts_[i] = box(voiceArt_, 27 + 10 * i, 57, 6, 6, accent, 3);
  } else if (stage == Stage::Done) {
    arc(voiceArt_, 28, 28, 64, 3, 0, 360, 100, track, palette_->normal);
    static const lv_point_precise_t check[] = {{43, 60}, {55, 72}, {77, 49}};
    auto *line = lv_line_create(voiceArt_);
    lv_line_set_points(line, check, 3);
    lv_obj_set_style_line_color(line, lv_color_hex(palette_->normal), 0);
    lv_obj_set_style_line_width(line, 4, 0);
    lv_obj_set_style_line_rounded(line, true, 0);
  } else {
    arc(voiceArt_, 28, 28, 64, 3, 0, 360, 100, track, palette_->warning);
    box(voiceArt_, 58, 42, 4, 21, palette_->warning, 2);
    box(voiceArt_, 57, 69, 6, 6, palette_->warning, LV_RADIUS_CIRCLE);
  }
}

void View::updateVoiceArt(const Conversation &state) {
  const int level = std::min(state.level, 100u);
  if (state.stage == Stage::Listening) {
    lv_arc_set_value(voiceParts_[0], std::min(state.remainingPercent, 100u));
    const int size = 10 + level / 8;
    lv_obj_set_size(voiceParts_[1], size, size);
    lv_obj_set_pos(voiceParts_[1], 60 - size / 2, 60 - size / 2);
  } else if (state.stage == Stage::Thinking) {
    const auto angle = (state.elapsedMs / 7) % 360;
    lv_arc_set_rotation(voiceParts_[0], angle);
    lv_arc_set_rotation(voiceParts_[1], (720 - angle) % 360);
  } else if (state.stage == Stage::Replying) {
    constexpr unsigned weights[] = {28, 55, 80, 100, 80, 55, 28};
    for (int i = 0; i < 7; ++i) {
      const int height = 6 + level * weights[i] / 210;
      lv_obj_set_height(voiceParts_[i], height);
      lv_obj_set_y(voiceParts_[i], 60 - height / 2);
    }
  }
}

void View::conversation(const Conversation &state) {
  const char *text = state.text ? state.text : "";
  const bool keepReplyPage = themeChanged_ && page_ == Page::Conversation &&
                             stage_ == Stage::Done && state.stage == Stage::Done &&
                             captionSource_ == text;
  const auto replyPage = keepReplyPage ? replyPageStart_ : 0;
  const bool newPage = page_ != Page::Conversation || themeChanged_;
  if (newPage) {
    start(Page::Conversation);
    voiceTitle_ = label(screen_, 12, 13, 216, fonts_.title, palette_->text, "");
    voiceArt_ = box(screen_, 60, 25, 120, 120, palette_->background);
    lv_obj_set_style_bg_opa(voiceArt_, LV_OPA_TRANSP, 0);
    const int captionHeight = CaptionLines * lv_font_get_line_height(fonts_.subtitle) +
                              (CaptionLines - 1) * CaptionLineSpacing;
    captionWindow_ = box(screen_, 16, 137, CaptionWidth, captionHeight, palette_->background);
    lv_obj_add_flag(captionWindow_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(captionWindow_, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(captionWindow_, LV_SCROLLBAR_MODE_OFF);
    caption_ = label(captionWindow_, 0, 0, CaptionWidth, fonts_.subtitle, palette_->text, "");
    lv_label_set_long_mode(caption_, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_line_space(caption_, CaptionLineSpacing, 0);
    voiceHint_ = label(screen_, 12, 218, 216, fonts_.body, palette_->accent, "");
  }
  const bool listening = state.stage == Stage::Listening;
  const bool thinking = state.stage == Stage::Thinking;
  const bool replying = state.stage == Stage::Replying;
  const bool error = state.stage == Stage::Error;
  const bool stageChanged = newPage || stage_ != state.stage;
  if (stageChanged) {
    stage_ = state.stage;
    switch (stage_) {
      case Stage::Listening: updateText(voiceTitle_, "正在聆听"); break;
      case Stage::Thinking: updateText(voiceTitle_, "正在思考"); break;
      case Stage::Replying: updateText(voiceTitle_, "正在回答"); break;
      case Stage::Done: updateText(voiceTitle_, "回答完成"); break;
      case Stage::Error: updateText(voiceTitle_, "对话出错"); break;
    }
    lv_obj_set_style_text_color(voiceTitle_, lv_color_hex(error ? palette_->warning : palette_->text), 0);
    setupVoiceArt(state.stage);
    lv_obj_set_flag(captionWindow_, LV_OBJ_FLAG_HIDDEN, listening);
    updateText(voiceHint_, listening ? "松开发送" : (thinking || replying) ? "短按打断" : "");
  }
  updateVoiceArt(state);

  if (listening) return;
  if (state.stage == Stage::Done) {
    if (stageChanged || captionSource_ != text) {
      captionSource_ = text;
      wrappedReply_ = wrapCaption(captionSource_, fonts_.subtitle);
      showReplyPage(replyPage);
    }
    return;
  }
  if (stageChanged || captionSource_ != text) {
    captionSource_ = text;
    auto wrapped = wrapCaption(captionSource_, fonts_.subtitle);
    if (thinking && !wrapped.empty()) wrapped.insert(0, "你说的话\n");
    updateText(caption_, wrapped.c_str());
    lv_obj_update_layout(captionWindow_);
    const int spare = lv_obj_get_height(captionWindow_) - lv_obj_get_height(caption_);
    lv_obj_set_y(caption_, std::max(0, spare / 2));
    lv_obj_update_layout(captionWindow_);
  }
  const auto overflow = std::max<int32_t>(0, lv_obj_get_height(caption_) -
                                             lv_obj_get_height(captionWindow_));
  const int lineHeight = lv_font_get_line_height(fonts_.subtitle) + CaptionLineSpacing;
  const int progress = replying ? std::min(state.playbackPercent, 100u) : 0;
  const int lineOffset = (overflow / lineHeight) * progress / 100;
  lv_obj_scroll_to_y(captionWindow_, lineOffset * lineHeight, LV_ANIM_OFF);
}

void View::boot(const char *sensor, const char *network) {
  start(Page::Boot);
  label(screen_, 12, 26, 216, fonts_.title, palette_->accent, "ESP32 Portable");
  label(screen_, 12, 81, 216, fonts_.subtitle, palette_->text, sensor);
  label(screen_, 12, 112, 216, fonts_.subtitle, palette_->text, network);
  label(screen_, 12, 172, 216, fonts_.body, palette_->secondary, "字体：HarmonyOS Sans");
  label(screen_, 12, 196, 216, fonts_.body, palette_->secondary, "Copyright 2021\nHuawei Device Co., Ltd.");
}

void View::toast(const char *text) {
  if (!toast_) {
    toast_ = box(screen_, 12, 192, 216, 36, palette_->track, 8);
    toastText_ = label(toast_, 8, 7, 200, fonts_.subtitle, palette_->text, "");
    toastTimer_ = lv_timer_create([](lv_timer_t *timer) {
      auto *bar = static_cast<lv_obj_t *>(lv_timer_get_user_data(timer));
      lv_obj_add_flag(bar, LV_OBJ_FLAG_HIDDEN);
      lv_timer_pause(timer);
    }, 1500, toast_);
    lv_obj_add_event_cb(toast_, [](lv_event_t *event) {
      lv_timer_delete(static_cast<lv_timer_t *>(lv_event_get_user_data(event)));
    }, LV_EVENT_DELETE, toastTimer_);
  }
  updateText(toastText_, text);
  lv_obj_remove_flag(toast_, LV_OBJ_FLAG_HIDDEN);
  lv_timer_reset(toastTimer_);
  lv_timer_resume(toastTimer_);
}

void View::blank() {
  start(Page::Blank);
  lv_obj_set_style_bg_color(screen_, lv_color_black(), 0);
}
}  // namespace TftUi
