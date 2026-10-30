#include "input/encoder.h"
#include "core/config.h"
#include "board/board_config.h"
#include "core/helpers.h"
#include "core/task_config.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
namespace {
using namespace Encoder;
constexpr int LOW = 0, HIGH = 1, ENCODER_EDGES_PER_STEP = 4;
constexpr uint32_t BUTTON_DEBOUNCE_MS = 25, DOUBLE_CLICK_MS = 280, LONG_PRESS_MS = 700;
static const int8_t DRAM_ATTR encoderTransitions[16] = {
    0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0};
portMUX_TYPE encoderLock = portMUX_INITIALIZER_UNLOCKED;
volatile int32_t pendingEncoderEdges = 0;
volatile uint8_t previousEncoderAB = 0;
QueueHandle_t inputQueue = nullptr;

#if APP_DIAGNOSTICS_ENABLED
Encoder::Statistics stats;
#endif
TaskHandle_t inputWorker = nullptr;
void IRAM_ATTR onEncoderChange(void *) {
  portENTER_CRITICAL_ISR(&encoderLock);
  const uint8_t next = (gpio_get_level(static_cast<gpio_num_t>(BoardPins::ENCODER_A)) << 1) |
                       gpio_get_level(static_cast<gpio_num_t>(BoardPins::ENCODER_B));
  pendingEncoderEdges += encoderTransitions[(previousEncoderAB << 2) | next];
  previousEncoderAB = next;
  portEXIT_CRITICAL_ISR(&encoderLock);
}

void sendInput(Encoder::Type type, int32_t steps = 0) {
  if (!inputQueue) return;
  const Encoder::Event event{type, steps};
  const BaseType_t sent = xQueueSend(inputQueue, &event, 0);
#if APP_DIAGNOSTICS_ENABLED
  if (sent != pdTRUE) {
    portENTER_CRITICAL(&encoderLock);
    ++stats.dropped;
    portEXIT_CRITICAL(&encoderLock);
  }
  const UBaseType_t queued = uxQueueMessagesWaiting(inputQueue);
  portENTER_CRITICAL(&encoderLock);
  if (queued > stats.queueHighWater) stats.queueHighWater = queued;
  portEXIT_CRITICAL(&encoderLock);
#else
  (void)sent;
#endif
}

// Sample independently of display transfers.
void inputTask(void *) {
  // A 5 ms delay rounds to zero ticks with the project's 100 Hz FreeRTOS clock.
  // Always block for at least one tick so IDLE0 can run and feed the watchdog.
  const TickType_t pollTicks = pdMS_TO_TICKS(5) > 0 ? pdMS_TO_TICKS(5) : 1;
  bool raw = gpio_get_level(static_cast<gpio_num_t>(BoardPins::ENCODER_SWITCH));
  bool stable = raw;
  bool longSent = false;
  bool waitingClick = false;
  uint32_t changedAt = uptime_ms(), pressedAt = uptime_ms(), releasedAt = 0;
  int32_t remainder = 0;
  for (;;) {
    const uint32_t now = uptime_ms();
    portENTER_CRITICAL(&encoderLock);
    const int32_t edges = pendingEncoderEdges;
    pendingEncoderEdges = 0;
    portEXIT_CRITICAL(&encoderLock);
    remainder += edges;
    const int32_t steps = remainder / ENCODER_EDGES_PER_STEP;
    remainder %= ENCODER_EDGES_PER_STEP;
    if (steps) sendInput(TURN, steps);

    const bool next = gpio_get_level(static_cast<gpio_num_t>(BoardPins::ENCODER_SWITCH));
    if (next != raw) { raw = next; changedAt = now; }
    if (raw != stable && now - changedAt >= BUTTON_DEBOUNCE_MS) {
      stable = raw;
      if (stable == LOW) {
        pressedAt = now;
        longSent = false;
      } else if (longSent) {
        sendInput(LONG_RELEASE);
      } else {
        if (waitingClick && now - releasedAt <= DOUBLE_CLICK_MS) {
          waitingClick = false;
          sendInput(DOUBLE_CLICK);
        } else {
          waitingClick = true;
          releasedAt = now;
        }
      }
    }
    if (stable == LOW && !longSent && now - pressedAt >= LONG_PRESS_MS) {
      longSent = true;
      waitingClick = false;
      sendInput(LONG_PRESS);
    }
    if (stable == HIGH && waitingClick && now - releasedAt > DOUBLE_CLICK_MS) {
      waitingClick = false;
      sendInput(SHORT_CLICK);
    }
    vTaskDelay(pollTicks);
  }
}

}
bool Encoder::begin() {
  if (inputWorker) return true;
  gpio_config_t encoder{};
  encoder.pin_bit_mask = (1ULL << BoardPins::ENCODER_A) |
                         (1ULL << BoardPins::ENCODER_B) |
                         (1ULL << BoardPins::ENCODER_SWITCH);
  encoder.mode = GPIO_MODE_INPUT;
  encoder.pull_up_en = GPIO_PULLUP_ENABLE;
  encoder.intr_type = GPIO_INTR_DISABLE;
  if (gpio_config(&encoder) != ESP_OK) return false;
  previousEncoderAB = (gpio_get_level(static_cast<gpio_num_t>(BoardPins::ENCODER_A)) << 1) |
                      gpio_get_level(static_cast<gpio_num_t>(BoardPins::ENCODER_B));
  inputQueue = xQueueCreate(32, sizeof(Encoder::Event));
  if (!inputQueue) return false;
  const esp_err_t isr = gpio_install_isr_service(0);
  if (isr != ESP_OK && isr != ESP_ERR_INVALID_STATE) goto failed;
  if (gpio_set_intr_type(static_cast<gpio_num_t>(BoardPins::ENCODER_A), GPIO_INTR_ANYEDGE) != ESP_OK ||
      gpio_set_intr_type(static_cast<gpio_num_t>(BoardPins::ENCODER_B), GPIO_INTR_ANYEDGE) != ESP_OK ||
      gpio_isr_handler_add(static_cast<gpio_num_t>(BoardPins::ENCODER_A), onEncoderChange, nullptr) != ESP_OK ||
      gpio_isr_handler_add(static_cast<gpio_num_t>(BoardPins::ENCODER_B), onEncoderChange, nullptr) != ESP_OK ||
      xTaskCreate(inputTask, "ui-input", TaskConfig::INPUT_STACK, nullptr,
                  TaskConfig::INPUT_PRIORITY, &inputWorker) != pdPASS) goto failed;
  return true;
failed:
  gpio_isr_handler_remove(static_cast<gpio_num_t>(BoardPins::ENCODER_A));
  gpio_isr_handler_remove(static_cast<gpio_num_t>(BoardPins::ENCODER_B));
  vQueueDelete(inputQueue); inputQueue = nullptr;
  return false;
}
bool Encoder::receive(Event &event) {
  return inputQueue && xQueueReceive(inputQueue, &event, 0) == pdTRUE;
}
Encoder::Statistics Encoder::statistics() {
#if APP_DIAGNOSTICS_ENABLED
  portENTER_CRITICAL(&encoderLock);
  const Statistics copy = stats;
  portEXIT_CRITICAL(&encoderLock);
  return copy;
#else
  return {};
#endif
}
