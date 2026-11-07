#pragma once
namespace AppController {
struct InitializationStatus {
  bool display = false;
  bool input = false;
  bool light = false;
};
InitializationStatus begin();
bool voiceEnabled();
void update();
}
