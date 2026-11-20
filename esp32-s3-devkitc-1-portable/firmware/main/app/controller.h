#pragma once
#include <stdint.h>
namespace AppController {
struct InitializationStatus {
  bool display = false;
  bool input = false;
  bool light = false;
};
InitializationStatus begin();
void finishBoot(bool sensorReady, bool networkReady);
bool voiceEnabled();
uint8_t gatewayProtocol();
void update();
}
