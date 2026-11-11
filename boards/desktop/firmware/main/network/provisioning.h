#pragma once
#include "esp_netif.h"
#include <stdint.h>
namespace Provisioning {
struct Credential { char ssid[33]; char password[65]; };
struct AccessPoint { char ssid[33]; int8_t rssi; bool locked; };
bool begin(esp_netif_t *hotspot, const char *token);
void stop();
bool active();
void setMessage(const char *message);
void setTarget(const char *ssid);
void setNetworks(const AccessPoint *items, uint8_t count);
void takeRequests(Credential &credential, bool &connect, bool &scan);
}
