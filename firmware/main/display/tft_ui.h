#pragma once

#include "display/theme.h"
#include "lvgl.h"
#include <cstdint>
#include <string>

namespace TftUi {

constexpr int Size = 240;

enum class Stage { Listening, Thinking, Replying, Done, Error };

struct Fonts {
  const lv_font_t *body;
  const lv_font_t *subtitle;
  const lv_font_t *title;
  const lv_font_t *time;
};

struct Status {
  bool aiReady;
  bool muted;
  int wifiBars;  // 0 when disconnected, 1–4 when connected.
  bool wakeListening = false;
};

struct Reading {
  float temperature;
  float humidity;
  const char *temperatureLabel;
  const char *humidityLabel;
};

struct Conversation {
  Stage stage;
  unsigned level;             // 0–100, from the active audio source.
  unsigned remainingPercent;  // 0–100, during recording.
  unsigned playbackPercent;   // 0–100, during reply playback.
  uint32_t elapsedMs;         // Time since this stage began.
  const char *text;           // UTF-8 transcript, reply, or error.
};

struct Firmware {
  const char *version;       // running version, empty when unknown
  const char *partition;     // running partition label
  const char *check;         // last check time, empty when never checked
  const char *result;        // last check or install outcome
  const char *candidate;     // version offered by the server, empty when none
  const char *skipVersion;   // version skipped after a rollback, empty when none
  const char *stage;         // human readable state while busy
  bool pendingVerify;        // the running image waits for its confirmation
  bool busy;                 // a check, download or verification is running
  uint8_t progress;          // 0–100 while downloading
  const char *hint;          // action hint for the AI button
};

class View {
 public:
  explicit View(const Fonts &fonts);
  void setLightTheme(bool enabled);

  void clock(const char *time, const char *date, const Reading &reading, Status status);
  void environment(const Reading &reading, Status status);
  void connection(const char *ssid, const char *address, const char *qrPayload,
                  const char *wifi, Status status);
  void device(const Firmware &firmware, Status status);
  void conversation(const Conversation &state);
  bool nextReplyPage();
  void boot(const char *sensor, const char *network);
  void toast(const char *text);
  void blank();

 private:
  struct Gauge {
    lv_obj_t *arc;
    lv_obj_t *value;
    lv_obj_t *category;
  };

  enum class Page { None, Clock, Environment, Connection, Device, Conversation, Boot, Blank };
  void start(Page page);
  void statusBar(Status status);
  Gauge gauge(int x, const char *unit);
  void showReplyPage(std::size_t start);
  void setupVoiceArt(Stage stage);
  void updateVoiceArt(const Conversation &state);

  Fonts fonts_;
  const UiTheme::Palette *palette_ = &UiTheme::Dark;
  bool themeChanged_ = false;
  Page page_ = Page::None;
  lv_obj_t *screen_ = nullptr;
  lv_obj_t *time_ = nullptr;
  lv_obj_t *date_ = nullptr;
  lv_obj_t *temperature_ = nullptr;
  lv_obj_t *humidity_ = nullptr;
  lv_obj_t *status_ = nullptr;
  Status lastStatus_{};
  Gauge temperatureGauge_{};
  Gauge humidityGauge_{};
  lv_obj_t *ssid_ = nullptr;
  lv_obj_t *address_ = nullptr;
  lv_obj_t *wifi_ = nullptr;
  lv_obj_t *qrTile_ = nullptr;
  lv_obj_t *qr_ = nullptr;
  lv_obj_t *qrError_ = nullptr;
  lv_obj_t *firmwareVersion_ = nullptr;
  lv_obj_t *firmwarePartition_ = nullptr;
  lv_obj_t *firmwareState_ = nullptr;
  lv_obj_t *firmwareCheck_ = nullptr;
  lv_obj_t *firmwareResult_ = nullptr;
  lv_obj_t *firmwareBar_ = nullptr;
  lv_obj_t *firmwareHint_ = nullptr;
  std::string ssidSource_;
  std::string qrPayload_;
  lv_obj_t *caption_ = nullptr;
  lv_obj_t *captionWindow_ = nullptr;
  lv_obj_t *voiceHint_ = nullptr;
  std::string captionSource_;
  std::string wrappedReply_;
  std::size_t replyPageStart_ = 0;
  std::size_t replyNextPage_ = std::string::npos;
  lv_obj_t *voiceTitle_ = nullptr;
  lv_obj_t *voiceArt_ = nullptr;
  lv_obj_t *voiceParts_[7]{};
  Stage stage_ = Stage::Listening;
  lv_obj_t *toast_ = nullptr;
  lv_obj_t *toastText_ = nullptr;
  lv_timer_t *toastTimer_ = nullptr;
};

}  // namespace TftUi
