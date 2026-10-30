#include "display/pages/pages.h"
// ---------- 天气页面 ----------
namespace {
const char *weatherName(int code) {
  if (code == 0) return "CLEAR";
  if (code == 1) return "MOSTLY CLEAR";
  if (code == 2) return "PARTLY CLOUDY";
  if (code == 3) return "OVERCAST";
  if (code == 45 || code == 48) return "FOG";
  if (code >= 51 && code <= 57) return "DRIZZLE";
  if (code >= 61 && code <= 67) return "RAIN";
  if ((code >= 71 && code <= 77) || code == 85 || code == 86) return "SNOW";
  if (code >= 80 && code <= 82) return "RAIN SHOWERS";
  if (code >= 95) return "THUNDERSTORM";
  return "WEATHER";
}
}
namespace WeatherScreen {
using namespace UiDrawing;
using namespace UiTheme;
void draw(GFXcanvas16 &canvas, const WeatherSnapshot &weather, const WifiStatus &wifi) {
  const uint16_t text = rgb(229, 247, 246);
  const uint16_t accent = rgb(170, 251, 233);
  const uint16_t muted = rgb(146, 184, 180);
  const uint16_t rule = rgb(40, 83, 79);
  canvas.fillScreen(WEATHER_BG);
  canvas.setTextWrap(false);
  pageHeader(canvas, "WEATHER");
  canvas.setTextColor(text);
  canvas.setTextSize(2);
  canvas.setCursor(12, 95);
  canvas.print(weather.location.valid ? weather.location.city : "LOCATION");
  canvas.setTextColor(muted);
  canvas.setTextSize(1);
  canvas.setCursor(12, 117);
  if (!weather.reading.valid) canvas.print("OUTDOOR WEATHER");
  else if (weather.reading.code == 0)
    canvas.print(weather.reading.day ? "CLEAR DAY" : "CLEAR NIGHT");
  else canvas.print(weatherName(weather.reading.code));
  if (weather.reading.valid) {
    // 天气图标放在城市右侧，不占用主要读数区。
    const int iconX = 205, iconY = 116;
    if (weather.reading.code <= 2) {
      if (weather.reading.day) {
        canvas.fillCircle(iconX, iconY, 13, rgb(255, 204, 104));
        for (int a = 0; a < 360; a += 45)
          radialLine(canvas, iconX, iconY, a, 17, 21, rgb(255, 204, 104));
      } else {
        canvas.fillCircle(iconX - 4, iconY + 4, 15, accent);
        canvas.fillCircle(iconX + 4, iconY - 3, 15, WEATHER_BG);
      }
    }
    if (weather.reading.code != 0) {
      const uint16_t cloud = rgb(176, 202, 214);
      canvas.fillCircle(iconX - 8, iconY + 7, 10, cloud);
      canvas.fillCircle(iconX + 6, iconY + 3, 12, cloud);
      canvas.fillRoundRect(iconX - 17, iconY + 7, 37, 10, 4, cloud);
      if (weather.reading.code >= 51) {
        canvas.drawLine(iconX - 7, iconY + 20, iconX - 11, iconY + 27,
                        rgb(75, 179, 239));
        canvas.drawLine(iconX + 8, iconY + 20, iconX + 4, iconY + 27,
                        rgb(75, 179, 239));
      }
    }
  }

  canvas.setTextColor(muted);
  canvas.setTextSize(1);
  canvas.setCursor(12, 136);
  canvas.print("OUTDOOR TEMPERATURE");
  if (!weather.reading.valid) {
    canvas.setTextColor(accent);
    canvas.setTextSize(4);
    canvas.setCursor(12, 157);
    canvas.print("--.- C");
    canvas.setTextColor(muted);
    canvas.setTextSize(1);
    canvas.setCursor(12, 206);
    canvas.print(weather.status);
  } else {
    char value[32];
    snprintf(value, sizeof(value), "%.1f", weather.reading.temperature);
    canvas.setTextColor(accent);
    canvas.setTextSize(5);
    canvas.setCursor(12, 157);
    canvas.print(value);
    const int unitX = canvas.getCursorX() + 5;
    canvas.drawCircle(unitX + 3, 164, 3, accent);
    canvas.setTextSize(2);
    canvas.setCursor(unitX + 12, 171);
    canvas.print('C');
    uint32_t ageMinutes = (uptime_ms() - weather.reading.updatedMillis) / 60000;
    const time_t nowUtc = time(nullptr);
    const bool timeKnown = weather.reading.updatedUtc > 0 &&
                           nowUtc >= static_cast<time_t>(weather.reading.updatedUtc);
    if (timeKnown)
      ageMinutes = static_cast<uint32_t>((nowUtc - weather.reading.updatedUtc) / 60);
    canvas.setTextColor(muted);
    canvas.setTextSize(1);
    canvas.setCursor(12, 206);
    if (!wifi.connected) canvas.print("OFFLINE / CACHED WEATHER");
    else if (weather.reading.restored && !timeKnown)
      canvas.print("CACHED / TIME UNKNOWN");
    else if (weather.reading.restored && ageMinutes >= 1440) {
      snprintf(value, sizeof(value), "CACHED / %lu DAYS AGO",
               (unsigned long)(ageMinutes / 1440));
      canvas.print(value);
    } else if (weather.reading.restored) {
      snprintf(value, sizeof(value), "CACHED / %lu MIN AGO",
               (unsigned long)ageMinutes);
      canvas.print(value);
    } else if (ageMinutes == 0) canvas.print("UPDATED JUST NOW");
    else {
      snprintf(value, sizeof(value), "%s %lu MIN AGO",
               ageMinutes >= 30 ? "STALE /" : "UPDATED",
               (unsigned long)ageMinutes);
      canvas.print(value);
    }
  }
  canvas.drawFastHLine(12, 228, 216, rule);
  canvas.drawFastVLine(120, 243, 55, rule);
  canvas.setTextColor(muted);
  canvas.setTextSize(1);
  canvas.setCursor(12, 248);
  canvas.print("HUMIDITY");
  canvas.setCursor(132, 248);
  canvas.print("WIND");
  canvas.setTextColor(text);
  canvas.setTextSize(3);
  canvas.setCursor(12, 269);
  if (weather.reading.valid) {
    char value[16];
    snprintf(value, sizeof(value), "%.0f%%", weather.reading.humidity);
    canvas.print(value);
    snprintf(value, sizeof(value), "%.1f", weather.reading.wind);
    canvas.setCursor(132, 269);
    canvas.print(value);
    canvas.setTextSize(1);
    canvas.print(" km/h");
  } else {
    canvas.print("--%");
    canvas.setCursor(132, 269);
    canvas.print("--");
  }
  canvas.setTextColor(muted);
  canvas.setTextSize(1);
  canvas.setCursor(9, 307);
  canvas.print("IP-API / ");
  canvas.print("OPEN-METEO");
}
}
