#include "lvgl.h"
#include "esp_heap_caps.h"

#define LV_HEAP_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

void lv_mem_init(void) {}
void lv_mem_deinit(void) {}

lv_mem_pool_t lv_mem_add_pool(void *mem, size_t bytes) {
  (void)mem;
  (void)bytes;
  return NULL;
}

void lv_mem_remove_pool(lv_mem_pool_t pool) { (void)pool; }

void *lv_malloc_core(size_t size) { return heap_caps_malloc(size, LV_HEAP_CAPS); }
void *lv_realloc_core(void *ptr, size_t size) { return heap_caps_realloc(ptr, size, LV_HEAP_CAPS); }
void lv_free_core(void *ptr) { heap_caps_free(ptr); }

void lv_mem_monitor_core(lv_mem_monitor_t *monitor) {
  *monitor = (lv_mem_monitor_t){0};
  multi_heap_info_t info;
  heap_caps_get_info(&info, LV_HEAP_CAPS);
  monitor->total_size = info.total_allocated_bytes + info.total_free_bytes;
  monitor->free_size = info.total_free_bytes;
  monitor->free_biggest_size = info.largest_free_block;
  monitor->free_cnt = info.free_blocks;
  monitor->used_cnt = info.allocated_blocks;
}

lv_result_t lv_mem_test_core(void) {
  return heap_caps_check_integrity(LV_HEAP_CAPS, false) ? LV_RESULT_OK : LV_RESULT_INVALID;
}
