#include "panel_memory.h"

#include <string.h>
#include <stdatomic.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_private/freertos_idf_additions_priv.h"

static const char *TAG = "panel_memory";

static void log_heap(const char *name, uint32_t caps)
{
    multi_heap_info_t info;
    heap_caps_get_info(&info, caps | MALLOC_CAP_8BIT);
    ESP_LOGI(TAG, "%s bytes free=%zu minimum_free=%zu largest_free=%zu allocated=%zu",
             name, info.total_free_bytes, info.minimum_free_bytes,
             info.largest_free_block, info.total_allocated_bytes);
}

void panel_memory_start(void)
{
    log_heap("startup internal", MALLOC_CAP_INTERNAL);
    log_heap("startup PSRAM", MALLOC_CAP_SPIRAM);
    if (heap_caps_monitor_local_minimum_free_size_start() == ESP_OK) {
        ESP_LOGI(TAG, "Post-startup heap monitoring started");
    } else {
        ESP_LOGW(TAG, "Could not reset heap minima, retaining boot measurements");
    }
}

static void log_stacks(void)
{
    // Allow tasks to start between counting and taking the snapshot.
    const UBaseType_t capacity = uxTaskGetNumberOfTasks() + 4;
    typedef char task_name_t[configMAX_TASK_NAME_LEN];
    TaskStatus_t *tasks = heap_caps_malloc(capacity * (sizeof(*tasks) + sizeof(task_name_t)),
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tasks) {
        ESP_LOGW(TAG, "Skipping stack report, insufficient PSRAM");
        return;
    }
    task_name_t *names = (task_name_t *)(tasks + capacity);

    // TaskStatus_t borrows each name from its task. Hold the same recursive
    // kernel lock as uxTaskGetSystemState until the names are copied, so a
    // task exiting on the other core cannot invalidate them during logging.
    configRUN_TIME_COUNTER_TYPE clock_ticks = 0;
    prvTakeKernelLock();
    const UBaseType_t count = uxTaskGetSystemState(tasks, capacity, &clock_ticks);
    for (UBaseType_t i = 0; i < count; ++i) {
        memcpy(names[i], tasks[i].pcTaskName, sizeof(names[i]));
        names[i][sizeof(names[i]) - 1] = '\0';
    }
    prvReleaseKernelLock();

    // Compare successive snapshots on the host. Each core has its own idle task.
    if (!count) ESP_LOGW(TAG, "Skipping stack report, task list grew during sampling");
    else ESP_LOGI(TAG, "clock_ticks=%llu counter_bits=%u", (unsigned long long)clock_ticks,
                  (unsigned)(sizeof(clock_ticks) * 8));
    for (UBaseType_t i = 0; i < count; ++i) {
        ESP_LOGI(TAG, "task=%s id=%u stack=%s stack_min_free=%zu bytes runtime_ticks=%llu", names[i],
                 (unsigned)tasks[i].xTaskNumber,
                 esp_ptr_external_ram(tasks[i].pxStackBase) ? "PSRAM" : "internal",
                 tasks[i].usStackHighWaterMark * sizeof(StackType_t),
                 (unsigned long long)tasks[i].ulRunTimeCounter);
    }
    heap_caps_free(tasks);
}

void panel_memory_log(void)
{
    log_heap("internal", MALLOC_CAP_INTERNAL);
    log_heap("PSRAM", MALLOC_CAP_SPIRAM);
#if !CONFIG_IDF_TARGET_ESP32S3
    log_stacks();
#endif
}

#if CONFIG_IDF_TARGET_ESP32S3
// uxTaskGetSystemState scans PSRAM stacks under the kernel lock. On the S3
// this can delay the RGB bounce-buffer refill long enough to restart DMA.
static atomic_bool stacks_requested;
void panel_memory_request_stacks(void)
{
    atomic_store(&stacks_requested, true);
}

void panel_memory_poll_stacks(void)
{
    if (atomic_exchange(&stacks_requested, false)) log_stacks();
}
#endif
