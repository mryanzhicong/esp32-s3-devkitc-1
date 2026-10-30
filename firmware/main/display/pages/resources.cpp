#include "display/pages/pages.h"
// ---------- 全部任务的资源占用 ----------
namespace ResourceTaskScreen {
using namespace UiTheme;
using StatusScreen::resourceText;
using StatusScreen::resourceRight;

void draw(GFXcanvas16 &canvas, const ResourceSnapshot &resources, uint8_t offset) {
  const uint16_t text = rgb(230, 246, 248);
  const uint16_t muted = rgb(146, 180, 190);
  const uint16_t border = rgb(44, 82, 94);
  canvas.fillScreen(STATUS_BG);
  canvas.setTextWrap(false);
  UiDrawing::pageHeader(canvas, "RESOURCE TASKS");

  const uint8_t count = resources.allTaskCount;
  const uint8_t maximum = count > DisplayUI::RESOURCE_TASK_PAGE_ROWS
                              ? count - DisplayUI::RESOURCE_TASK_PAGE_ROWS : 0;
  const uint8_t first = min(offset, maximum);
  char counter[12];
  if (resources.tasksValid && count)
    snprintf(counter, sizeof(counter), "%02u/%02u",
             static_cast<unsigned>(first + 1), static_cast<unsigned>(count));
  else snprintf(counter, sizeof(counter), "--/--");
  resourceRight(canvas, counter, 228, 55, muted);
  resourceText(canvas, "TASK", 20, 95, muted);
  resourceRight(canvas, "CPU%", 145, 95, muted);
  resourceRight(canvas, "MEM(KB)", 220, 95, muted);
  canvas.drawFastHLine(20, 108, 200, border);
  if (!resources.tasksValid || !resources.allTasks) {
    resourceText(canvas, "TASK STATS UNAVAILABLE", 20, 125, text);
  } else if (!count) {
    resourceText(canvas, "NO TASKS", 20, 125, muted);
  } else {
    const uint8_t visible = min<uint8_t>(DisplayUI::RESOURCE_TASK_PAGE_ROWS, count - first);
    for (uint8_t row = 0; row < visible; ++row) {
      StatusScreen::resourceTaskRow(canvas, resources.allTasks[first + row],
                                   117 + row * 14, resources.taskMemoryValid);
    }
  }
  canvas.drawFastHLine(14, 307, 212, border);
  resourceText(canvas, "TURN: SCROLL  CLICK: BACK", 14, 311, muted);
}
}
