#include "app/console_config.h"
#include "network/ota.h"
#include "voice/wake.h"
#include "esp_console.h"
#include "esp_heap_caps.h"
#include <stdio.h>
#include <string.h>

namespace {
int wakeDiagnostics(int argc, char **argv) {
  if (argc != 2) {
    printf("Usage: wake_diag <pause|resume|heap>\n");
    return 1;
  }
  if (!strcmp(argv[1], "pause") || !strcmp(argv[1], "resume")) {
    const bool paused = !strcmp(argv[1], "pause");
    VoiceWake::setMaintenancePause(paused);
    printf("Wake maintenance pause: %s (not saved)\n", paused ? "on" : "off");
    return 0;
  }
  if (!strcmp(argv[1], "heap")) {
    constexpr uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    printf("Wake diagnostics: internal_free=%u, largest=%u, minimum_free=%u\n",
           static_cast<unsigned>(heap_caps_get_free_size(caps)),
           static_cast<unsigned>(heap_caps_get_largest_free_block(caps)),
           static_cast<unsigned>(heap_caps_get_minimum_free_size(caps)));
    return 0;
  }
  printf("Usage: wake_diag <pause|resume|heap>\n");
  return 1;
}

int loginCommand(int argc, char **argv) {
  if (argc != 3) {
    printf("用法: ota_login <用户名> <密码>\n账号和密码为 1-63 个可打印 ASCII 字符。\n");
    return 1;
  }
  if (!OtaUpdater::saveCredentials(argv[1], argv[2])) {
    printf("保存失败：账号或密码无效、尚未配置 OTA 地址，或固件更新正在进行。\n");
    return 1;
  }
  printf("OTA 下载账号已保存到 NVS，重启后仍然有效。\n");
  return 0;
}

int logoutCommand(int argc, char **argv) {
  (void)argc;
  (void)argv;
  if (!OtaUpdater::clearCredentials()) {
    printf("清除失败：固件更新正在进行或写入失败。\n");
    return 1;
  }
  printf("OTA 下载账号已清除。\n");
  return 0;
}

int statusCommand(int argc, char **argv) {
  (void)argc;
  (void)argv;
  const auto status = OtaUpdater::status();
  printf("版本: %s\n", status.version);
  printf("运行分区: %s\n", status.partition);
  printf("待确认: %s\n", status.pendingVerify ? "是" : "否");
  printf("下载账号: %s\n", status.configured ? "已配置" : "未配置");
  printf("状态: %s", status.stage);
  if (status.busy) printf(" %u%%", static_cast<unsigned>(status.progress));
  printf("\n");
  printf("服务器版本: %s\n", status.candidate[0] ? status.candidate : "无");
  printf("上次检查: %s\n", status.lastCheck[0] ? status.lastCheck : "从未");
  printf("结果: %s\n", status.result[0] ? status.result : "无");
  if (status.badVersion[0]) printf("已跳过版本: %s\n", status.badVersion);
  return 0;
}

int checkCommand(int argc, char **argv) {
  (void)argc;
  (void)argv;
  if (!OtaUpdater::checkNow()) {
    printf("无法开始检查：设备忙碌、未联网或没有配置下载账号。\n");
    return 1;
  }
  printf("已开始检查更新，稍后用 ota_status 查看结果。\n");
  return 0;
}

int installCommand(int argc, char **argv) {
  (void)argc;
  (void)argv;
  if (!OtaUpdater::installNow()) {
    printf("无法开始安装：设备忙碌、未联网或没有配置下载账号。\n");
    return 1;
  }
  printf("已开始安装，设备会在完成后自动重启。\n");
  return 0;
}

void registerCommand(const char *name, const char *help, esp_console_cmd_func_t function,
                     const char *hint) {
  esp_console_cmd_t command = {};
  command.command = name;
  command.help = help;
  command.hint = hint;
  command.func = function;
  esp_console_cmd_register(&command);
}
}  // namespace

bool ConsoleConfig::begin() {
  esp_console_repl_t *repl = nullptr;
  esp_console_repl_config_t replConfig = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
  replConfig.prompt = "device>";
  replConfig.max_cmdline_length = 128;
  replConfig.task_stack_size = 5120;
  esp_console_dev_uart_config_t uartConfig = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
  if (esp_console_new_repl_uart(&uartConfig, &replConfig, &repl) != ESP_OK) return false;
  esp_console_register_help_command();
  registerCommand("wake_diag", "Temporarily pause wake listening or print internal heap", wakeDiagnostics,
                  "<pause|resume|heap>");
  registerCommand("ota_login", "保存 OTA 下载账号到 NVS", loginCommand, "<用户名> <密码>");
  registerCommand("ota_logout", "清除 NVS 中的 OTA 下载账号", logoutCommand, nullptr);
  registerCommand("ota_status", "显示固件版本、运行分区和上次更新结果", statusCommand, nullptr);
  registerCommand("ota_check", "立即检查更新", checkCommand, nullptr);
  registerCommand("ota_install", "安装已发现的版本", installCommand, nullptr);
  return esp_console_start_repl(repl) == ESP_OK;
}
