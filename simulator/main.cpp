#include "app/button.h"
#include "app/power.h"
#include "display/tft_ui.h"
#include "voice/audio_format.h"

#include <SDL.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>

namespace {
using TftUi::Size;
using TftUi::Stage;

constexpr auto Transcript = "室内湿度是多少？";
constexpr auto Reply = "室内湿度为 41%，目前处于舒适范围。如果开窗通风后湿度明显下降，可以过一会儿再测一次。";
constexpr auto Error = "网关无法连接";
constexpr TftUi::Reading Reading{23.4f, 41.0f, "舒适", "舒适"};
constexpr TftUi::Status Status{true, false, 4};
constexpr uint32_t RecordMs = VoiceFormat::MAX_RECORD_MS;
constexpr uint32_t ThinkMs = 2400;
constexpr uint32_t ReplyMs = 9000;
constexpr uint32_t RetainMs = 6500;
constexpr uint32_t DimMs = 5000;
constexpr auto Timeout = Settings::SCREEN_TIMEOUT_DEFAULT;

struct Display {
  SDL_Surface *frame;
  SDL_Renderer *renderer;
  SDL_Texture *texture;
  alignas(4) std::array<uint16_t, Size * 40> buffer{};
};

void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels) {
  auto &host = *static_cast<Display *>(lv_display_get_user_data(display));
  const auto stride = lv_draw_buf_width_to_stride(lv_area_get_width(area), LV_COLOR_FORMAT_RGB565);
  for (int y = area->y1; y <= area->y2; ++y) {
    auto *destination = static_cast<uint8_t *>(host.frame->pixels) + y * host.frame->pitch
                        + area->x1 * sizeof(uint16_t);
    SDL_memcpy(destination, pixels + (y - area->y1) * stride,
               lv_area_get_width(area) * sizeof(uint16_t));
  }
  if (host.renderer && lv_display_flush_is_last(display)) {
    SDL_UpdateTexture(host.texture, nullptr, host.frame->pixels, host.frame->pitch);
    SDL_RenderCopy(host.renderer, host.texture, nullptr, nullptr);
    SDL_RenderPresent(host.renderer);
  }
  lv_display_flush_ready(display);
}

void clock(TftUi::View &view, uint32_t now, TftUi::Status status = Status) {
  const unsigned minutes = (14 * 60 + 32 + now / 60000) % (24 * 60);
  char time[9];
  std::snprintf(time, sizeof(time), "%02u:%02u:%02u", minutes / 60, minutes % 60, now / 1000 % 60);
  view.clock(time, "11月20日 周五", Reading, status);
}

void connection(TftUi::View &view, TftUi::Status status = Status) {
  view.connection("ESP32-Portable", "http://10.10.10.10",
                  "WIFI:T:WPA;S:ESP32-Portable;P:preview-only;;",
                  status.wifiBars ? "路由器 Wi-Fi 已连接" : "尚未配置路由器 Wi-Fi", status);
}

void device(TftUi::View &view, TftUi::Status status, bool updating = false) {
  TftUi::Firmware sample{};
  sample.version = "1.2.1";
  sample.partition = "ota_0";
  sample.check = "11:08";
  sample.result = updating ? "" : "已是最新版本";
  sample.stage = "正在下载固件 58%";
  sample.busy = updating;
  sample.progress = 58;
  sample.hint = "短按 AI 键检查更新";
  view.device(sample, status);
}

bool capture(TftUi::View &view, Display &host, const std::filesystem::path &directory) {
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  if (error) {
    std::fprintf(stderr, "Creating screenshot directory: %s\n", error.message().c_str());
    return false;
  }
  auto save = [&](const char *name) {
    lv_refr_now(nullptr);
    const auto path = directory / (std::string(name) + ".bmp");
    if (SDL_SaveBMP(host.frame, path.u8string().c_str()) == 0) return true;
    std::fprintf(stderr, "Saving %s: %s\n", name, SDL_GetError());
    return false;
  };

  clock(view, 0);
  if (!save("clock")) return false;
  clock(view, 0, {false, true, 0});
  if (!save("clock-offline")) return false;
  view.environment(Reading, Status);
  if (!save("environment")) return false;
  connection(view);
  if (!save("connection")) return false;
  device(view, Status);
  if (!save("device")) return false;
  device(view, Status, true);
  if (!save("device-update")) return false;
  constexpr char longSsid[] = "ESP32-Portable-Living-Room-Guest";
  const auto longSsidQr = std::string("WIFI:T:WPA;S:") + longSsid + ";P:preview-only;;";
  view.connection(longSsid, "http://10.10.10.10", longSsidQr.c_str(),
                  "路由器 Wi-Fi 已连接", Status);
  if (!save("connection-long-ssid")) return false;
  view.conversation({Stage::Listening, 46, 72, 0, 1200, ""});
  if (!save("listening")) return false;
  view.conversation({Stage::Thinking, 0, 0, 0, 700, Transcript});
  if (!save("thinking")) return false;
  view.conversation({Stage::Replying, 58, 0, 0, 1200, Reply});
  if (!save("replying")) return false;
  view.conversation({Stage::Done, 0, 0, 100, 0, Reply});
  if (!save("done")) return false;
  if (!view.nextReplyPage() || !save("done-next")) return false;
  view.conversation({Stage::Error, 0, 0, 0, 0, Error});
  if (!save("error")) return false;
  view.boot("传感器已就绪", "网络初始化失败");
  if (!save("boot")) return false;
  clock(view, 0);
  view.toast("亮度 70%");
  return save("toast");
}

class Simulator {
 public:
  Simulator(TftUi::View &view, bool configured, bool light)
      : view_(view), status_(configured ? Status : TftUi::Status{false, false, 0}),
        page_(configured ? 0 : 2), light_(light) {
    drawBoot();
  }

  void event(const SDL_KeyboardEvent &event, uint32_t now) {
    if (event.repeat) return;
    const auto key = event.keysym.sym;
    if (key != SDLK_1 && key != SDLK_2) {
      if (event.type == SDL_KEYDOWN && !power_.sleeping) {
        if (key == SDLK_e) enter(Stage::Error, now);
        if (key == SDLK_b && !inConversation_) view_.toast("亮度 70%");
        if (key == SDLK_t) {
          light_ = !light_;
          view_.setLightTheme(light_);
          if (booting_) drawBoot();
          else if (!inConversation_) drawPage(now);
        }
      }
      return;
    }
    buttons_[key == SDLK_1 ? 0 : 1].down = event.type == SDL_KEYDOWN;
  }

  void tick(uint32_t now) {
    if (booting_ && now >= 1600) drawPage(now);
    for (std::size_t i = 0; i < buttons_.size(); ++i) {
      handleButton(i, now);
    }
    if (power_.sleeping || booting_) return;
    if (!inConversation_) {
      if (power_.shouldSleep(now, Timeout)) {
        sleep();
        return;
      }
      dimming_ = power_.shouldSleep(now + DimMs, Timeout);
      if (page_ == 0) clock(view_, now, status_);
      return;
    }

    const auto elapsed = now - started_;
    const auto level = static_cast<unsigned>(45 + 34 * std::sin(elapsed * 0.023));
    switch (stage_) {
      case Stage::Listening:
        if (elapsed >= RecordMs) enter(Stage::Thinking, now);
        else view_.conversation({stage_, level, 100 - elapsed * 100 / RecordMs, 0, elapsed, ""});
        break;
      case Stage::Thinking:
        if (elapsed >= ThinkMs) enter(Stage::Replying, now);
        else view_.conversation({stage_, 0, 0, 0, elapsed, elapsed >= 700 ? Transcript : ""});
        break;
      case Stage::Replying:
        if (elapsed >= ReplyMs) enter(Stage::Done, now);
        else view_.conversation({stage_, level, 0, elapsed * 100 / ReplyMs, elapsed, Reply});
        break;
      case Stage::Done:
      case Stage::Error:
        if (elapsed >= RetainMs) {
          page_ = 0;
          drawPage(now);
        } else {
          view_.conversation({stage_, 0, 0, 100, elapsed, stage_ == Stage::Done ? Reply : Error});
        }
        break;
    }
  }

  bool dimming() const { return dimming_; }

 private:
  struct Input { Button button; bool down = false; bool consumed = false; };

  void handleButton(std::size_t index, uint32_t now) {
    auto &input = buttons_[index];
    const auto event = input.button.update(input.down, now);
    using Event = Button::Event;
    if (event == Event::None) return;
    power_.touch(now);
    if (event == Event::Pressed) {
      input.consumed = power_.sleeping || dimming_;
      if (power_.sleeping) drawPage(now);
      dimming_ = false;
      return;
    }
    if (input.consumed || power_.sleeping) return;

    if (index == 0) {
      if (event == Event::Held) sleep();
      if (event == Event::ClickReleased && !inConversation_) {
        page_ = (page_ + 1) % 4;
        drawPage(now);
      }
    } else if (event == Event::Held) {
      enter(Stage::Listening, now);
    } else if (event == Event::HoldReleased && inConversation_ && stage_ == Stage::Listening) {
      enter(Stage::Thinking, now);
    } else if (event == Event::ClickReleased) {
      if (!inConversation_ && page_ == 3) {
        view_.toast("已是最新版本");
      } else if ((inConversation_ && stage_ == Stage::Replying) || (!inConversation_ && hasReply_)) {
        enter(Stage::Done, now);
      } else if (inConversation_ && stage_ == Stage::Thinking) {
        drawPage(now);
      } else if (inConversation_ && stage_ == Stage::Done && view_.nextReplyPage()) {
        started_ = now;
      }
    }
  }

  void sleep() {
    inConversation_ = false;
    power_.sleeping = true;
    dimming_ = false;
    view_.blank();
  }

  void enter(Stage stage, uint32_t now) {
    booting_ = false;
    dimming_ = false;
    inConversation_ = true;
    stage_ = stage;
    started_ = now;
    if (stage == Stage::Done) hasReply_ = true;
  }

  void drawPage(uint32_t now) {
    booting_ = false;
    inConversation_ = false;
    power_.sleeping = false;
    power_.touch(now);
    switch (page_) {
      case 0: clock(view_, now, status_); break;
      case 1: view_.environment(Reading, status_); break;
      case 2: connection(view_, status_); break;
      case 3: device(view_, status_); break;
    }
  }

  void drawBoot() {
    view_.boot("传感器已就绪", status_.wifiBars ? "网络已就绪" : "等待配置 Wi-Fi");
  }

  TftUi::View &view_;
  TftUi::Status status_;
  std::array<Input, 2> buttons_{};
  ScreenPower power_;
  int page_;
  bool light_;
  Stage stage_ = Stage::Listening;
  uint32_t started_ = 0;
  bool booting_ = true;
  bool inConversation_ = false;
  bool dimming_ = false;
  bool hasReply_ = false;
};

int run(const char *output, bool configured, bool light) {
  using SurfacePtr = std::unique_ptr<SDL_Surface, decltype(&SDL_FreeSurface)>;
  using WindowPtr = std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)>;
  using RendererPtr = std::unique_ptr<SDL_Renderer, decltype(&SDL_DestroyRenderer)>;
  using TexturePtr = std::unique_ptr<SDL_Texture, decltype(&SDL_DestroyTexture)>;
  SurfacePtr frame(SDL_CreateRGBSurfaceWithFormat(0, Size, Size, 16, SDL_PIXELFORMAT_RGB565),
                   SDL_FreeSurface);
  WindowPtr window(nullptr, SDL_DestroyWindow);
  RendererPtr renderer(nullptr, SDL_DestroyRenderer);
  TexturePtr texture(nullptr, SDL_DestroyTexture);
  if (!frame) return 1;
  if (!output) {
    window.reset(SDL_CreateWindow("Portable TFT — 1: SW1 | 2: SW2 | T: theme | E: error | B: toast",
                                  SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                  Size * 3, Size * 3, SDL_WINDOW_RESIZABLE));
    if (!window) return 1;
    renderer.reset(SDL_CreateRenderer(window.get(), -1, 0));
    if (!renderer) return 1;
    SDL_RenderSetLogicalSize(renderer.get(), Size, Size);
    texture.reset(SDL_CreateTexture(renderer.get(), SDL_PIXELFORMAT_RGB565,
                                    SDL_TEXTUREACCESS_STREAMING, Size, Size));
    if (!texture) return 1;
  }

  Display host{frame.get(), renderer.get(), texture.get()};
  lv_init();
  lv_tick_set_cb(SDL_GetTicks);
  auto *display = lv_display_create(Size, Size);
  lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
  lv_display_set_user_data(display, &host);
  lv_display_set_buffers(display, host.buffer.data(), nullptr,
                         sizeof(host.buffer), LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(display, flush);

  std::unique_ptr<char, decltype(&SDL_free)> base(SDL_GetBasePath(), SDL_free);
  const std::string path = std::string(base ? base.get() : "") + "HarmonyOS_Sans_SC_Medium.ttf";
  auto loadFont = [&](uint32_t size) {
    return lv_freetype_font_create(path.c_str(), LV_FREETYPE_FONT_RENDER_MODE_BITMAP,
                                   size, LV_FREETYPE_FONT_STYLE_NORMAL);
  };
  const std::array loaded{loadFont(16), loadFont(20), loadFont(24), loadFont(52)};
  const TftUi::Fonts fonts{loaded[0], loaded[1], loaded[2], loaded[3]};
  int result = 0;
  if (!fonts.body || !fonts.subtitle || !fonts.title || !fonts.time) {
    std::fprintf(stderr, "Could not load HarmonyOS Sans from %s\n", path.c_str());
    result = 1;
  } else {
    TftUi::View view(fonts);
    view.setLightTheme(light);
    if (output) {
      result = capture(view, host, output) ? 0 : 1;
    } else {
      Simulator simulator(view, configured, light);
      bool running = true;
      bool dimmed = false;
      while (running) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
          if (event.type == SDL_QUIT) running = false;
          if (event.type == SDL_KEYDOWN || event.type == SDL_KEYUP) {
            simulator.event(event.key, SDL_GetTicks());
          }
        }
        simulator.tick(SDL_GetTicks());
        if (dimmed != simulator.dimming()) {
          dimmed = simulator.dimming();
          const uint8_t brightness = dimmed ? 51 : 255;
          SDL_SetTextureColorMod(texture.get(), brightness, brightness, brightness);
          lv_obj_invalidate(lv_screen_active());
        }
        lv_timer_handler();
        SDL_Delay(30);
      }
    }
  }
  lv_display_delete(display);
  for (auto *font : loaded) {
    if (font) lv_freetype_font_delete(font);
  }
  lv_deinit();
  return result;
}
}  // namespace

int main(int argc, char **argv) {
  const char *output = nullptr;
  bool configured = true;
  bool light = false;
  for (int i = 1; i < argc; ++i) {
    const std::string option = argv[i];
    if (option == "--light") light = true;
    else if (option == "--unconfigured") configured = false;
    else if (option == "--screenshots" && i + 1 < argc) output = argv[++i];
    else {
      std::fprintf(stderr, "Usage: tft_sim [--light] [--unconfigured] [--screenshots DIRECTORY]\n");
      return 2;
    }
  }
  SDL_SetMainReady();
  if (SDL_Init(output ? SDL_INIT_TIMER : SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
    std::fprintf(stderr, "SDL initialization: %s\n", SDL_GetError());
    return 1;
  }
  const int result = run(output, configured, light);
  if (result && *SDL_GetError()) std::fprintf(stderr, "SDL: %s\n", SDL_GetError());
  SDL_Quit();
  return result;
}
