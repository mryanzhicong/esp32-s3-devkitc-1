#pragma once
#include <stddef.h>
#include <stdint.h>

// Remote firmware update state. Snapshots are copied by value so the screen task,
// the management page and the update task never share mutable state.
struct OtaStatus {
  char version[32] = "";       // version of the running image
  char project[32] = "";       // project name of the running image
  char partition[12] = "";     // label of the running partition
  bool pendingVerify = false;  // the running image waits for its confirmation
  bool configured = false;     // update URL and download credentials are available
  bool busy = false;           // a check, download or verification is running
  char stage[12] = "idle";     // idle, checking, downloading, waiting, writing, verifying, reboot, failed
  uint8_t progress = 0;        // 0-100 while downloading or writing
  char candidate[32] = "";     // version offered by the manifest, empty when none
  char badVersion[32] = "";    // version skipped after it was rolled back
  char lastCheck[16] = "";     // local time of the last finished check
  char result[64] = "";        // human readable outcome of the last check or install
  char url[192] = "";          // current manifest URL (echoed, not a secret)
  bool userSet = false;        // download username is stored
  bool passwordSet = false;    // download password is stored
};

struct OtaReleaseNotes {
  char date[11] = "";
  char text[1025] = "";
};

namespace OtaUpdater {
// Reads the running image, the OTA credentials and the rollback bookkeeping, then
// starts the worker task. Call once after NVS and the network are initialised.
bool begin();
// Called from the main task. Schedules periodic checks, confirms or rolls back a
// pending image and starts automatic installs. Never blocks on the network.
void update(uint32_t now);
OtaStatus status();
bool busy();
bool pendingVerify();

// Manual requests from the screen or the management page.
bool checkNow();
bool installNow();
bool candidateNotes(const char *version, OtaReleaseNotes &release);

// Published by the controller: automatic installs only start while the device is
// idle, and only when the "automatic update" setting is enabled.
void setActivity(bool idle, bool voiceBusy);
void setSchedule(bool autoInstall, uint32_t checkIntervalMs);

// OTA download credentials live in NVS and are configured once over USB.
bool saveCredentials(const char *username, const char *password);
bool clearCredentials();
bool credentialsConfigured();

// Persists the manifest URL and, when username/password are both non-empty, the
// download credentials. Empty credentials keep the stored ones.
bool saveConfig(const char *url, const char *username, const char *password);
}
