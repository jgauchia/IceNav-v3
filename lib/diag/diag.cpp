/**
 * @file diag.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Boot diagnostics: reset reason logging and crash coredump recovery
 * @version 0.4.0
 * @date 2026-12
 */

#include <stdio.h>
#include "esp_system.h"
#include "esp_log.h"
#include "esp_core_dump.h"
#include "esp_partition.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <lvgl.h>
#include "storage.hpp"
#include "diag.hpp"

static const char *TAG = "diag";

static const char *DIAG_LOG_PATH  = "/sdcard/DIAG.log";
static const char *COREDUMP_PATH  = "/sdcard/COREDUMP.elf";
static constexpr size_t DIAG_LOG_MAX_SIZE = 64 * 1024;

extern TaskHandle_t guiTaskHandle;
extern TaskHandle_t gpsTaskHandle;
extern TaskHandle_t navTaskHandle;
extern SemaphoreHandle_t lvgl_mutex;
extern TaskHandle_t sensorTaskHandle;
extern TaskHandle_t cliTaskHandle;

/**
 * @brief Return a human-readable string for a reset reason
 *
 * @param reason Reset reason from esp_reset_reason()
 * @return Description string
 */
static const char *resetReasonStr(esp_reset_reason_t reason)
{
    switch (reason)
    {
        case ESP_RST_POWERON:   return "Power-on";
        case ESP_RST_EXT:       return "External pin";
        case ESP_RST_SW:        return "Software restart";
        case ESP_RST_PANIC:     return "Panic/exception";
        case ESP_RST_INT_WDT:   return "Interrupt watchdog";
        case ESP_RST_TASK_WDT:  return "Task watchdog";
        case ESP_RST_WDT:       return "Other watchdog";
        case ESP_RST_DEEPSLEEP: return "Deep sleep wakeup";
        case ESP_RST_BROWNOUT:  return "Brownout";
        case ESP_RST_SDIO:      return "SDIO";
        default:                return "Unknown";
    }
}

/**
 * @brief Copy the coredump flash partition contents to the SD card as an ELF file
 *
 * @return true if the full image was copied
 */
static bool copyCoredumpToSD()
{
    size_t addr = 0;
    size_t size = 0;
    if (esp_core_dump_image_get(&addr, &size) != ESP_OK || size == 0)
        return false;

    const esp_partition_t *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                           ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
    if (!part)
        return false;

    if (size > part->size || (addr - part->address) > part->size)
    {
        ESP_LOGE(TAG, "Coredump size looks corrupt (size=%u part_size=%u), skipping copy", (unsigned)size, (unsigned)part->size);
        return false;
    }

    FILE *out = storage.open(COREDUMP_PATH, "wb");
    if (!out)
        return false;

    static uint8_t chunk[1024];
    size_t offset = addr - part->address;
    size_t remaining = size;
    bool ok = true;
    while (remaining > 0)
    {
        size_t len = remaining > sizeof(chunk) ? sizeof(chunk) : remaining;
        if (esp_partition_read(part, offset, chunk, len) != ESP_OK)
        {
            ok = false;
            break;
        }
        if (storage.write(out, chunk, len) != len)
        {
            ok = false;
            break;
        }
        offset    += len;
        remaining -= len;
    }
    storage.close(out);
    if (!ok)
        storage.remove(COREDUMP_PATH);
    return ok;
}

/**
 * @brief Append crash summary details from the stored coredump to the diagnostics log
 *
 * @param log Open log file
 */
static void logCoredumpSummary(FILE *log)
{
    esp_core_dump_summary_t summary;
    if (esp_core_dump_get_summary(&summary) != ESP_OK)
    {
        storage.println(log, "Coredump found but summary unavailable");
        return;
    }

    char line[128];
    snprintf(line, sizeof(line), "Crash task: %s  PC: 0x%08lx", summary.exc_task,
             (unsigned long)summary.exc_pc);
    storage.println(log, line);

    #if __XTENSA__
        // Xtensa (ESP32-S3): cause/vaddr plus a resolved on-device backtrace.
        snprintf(line, sizeof(line), "Exception cause: %lu  vaddr: 0x%08lx",
                 (unsigned long)summary.ex_info.exc_cause, (unsigned long)summary.ex_info.exc_vaddr);
        storage.println(log, line);

        if (summary.exc_bt_info.depth > 0)
        {
            storage.print(log, "Backtrace:");
            for (uint32_t i = 0; i < summary.exc_bt_info.depth && i < 16; i++)
            {
                snprintf(line, sizeof(line), " 0x%08lx", (unsigned long)summary.exc_bt_info.bt[i]);
                storage.print(log, line);
            }
            if (summary.exc_bt_info.corrupted)
                storage.print(log, " (corrupted)");
            storage.println(log, "");
        }
    #else
        // RISC-V (ESP32-P4): mcause/mtval; the backtrace is a raw stack dump that
        // must be resolved off-device with GDB or the ELF, so it is not printed here.
        snprintf(line, sizeof(line), "Exception mcause: %lu  mtval: 0x%08lx",
                 (unsigned long)summary.ex_info.mcause, (unsigned long)summary.ex_info.mtval);
        storage.println(log, line);
    #endif
}

/**
 * @brief Log the boot reset reason and recover any stored crash coredump to the SD card
 *
 * @details Appends the reset reason to the diagnostics log on the SD card. If the coredump
 *          partition holds a crash image, its summary (task, PC, cause, backtrace) is logged,
 *          the full ELF image is copied to the SD card and the partition is erased.
 */
void diagBootReport()
{
    esp_reset_reason_t reason = esp_reset_reason();
    bool hasCoredump = (esp_core_dump_image_check() == ESP_OK);

    ESP_LOGI(TAG, "Reset reason: %s%s", resetReasonStr(reason),
             hasCoredump ? " (coredump stored)" : "");

    if (!storage.getSdLoaded())
        return;

    if (storage.exists(DIAG_LOG_PATH) && storage.size(DIAG_LOG_PATH) > DIAG_LOG_MAX_SIZE)
        storage.remove(DIAG_LOG_PATH);

    FILE *log = storage.open(DIAG_LOG_PATH, "a");
    if (!log)
    {
        ESP_LOGE(TAG, "Cannot open %s", DIAG_LOG_PATH);
        return;
    }

    char line[96];
    snprintf(line, sizeof(line), "--- Boot v%s ---", VERSION);
    storage.println(log, line);
    snprintf(line, sizeof(line), "Reset reason: %s (%d)", resetReasonStr(reason), (int)reason);
    storage.println(log, line);

    if (hasCoredump)
    {
        logCoredumpSummary(log);
        if (copyCoredumpToSD())
        {
            snprintf(line, sizeof(line), "Coredump saved to %s", COREDUMP_PATH);
            storage.println(log, line);
        }
        else
            storage.println(log, "Coredump copy to SD failed");
        esp_core_dump_image_erase();
    }

    storage.println(log, diagSnapshotMemory());
    storage.close(log);
}

/**
 * @brief Minimum free stack ever recorded for a task.
 *
 * @param handle Task handle, may be null.
 * @return Free bytes, or -1 when the task has not been created.
 */
static int taskStackWatermark(TaskHandle_t handle)
{
    if (handle == nullptr)
        return -1;
    UBaseType_t wm = uxTaskGetStackHighWaterMark(handle);
    return (int)(wm * sizeof(StackType_t));
}

// Buffer reused by every snapshot; only the CLI task reads it
static constexpr size_t MEM_SNAPSHOT_SIZE = 512;
static char memSnapshot[MEM_SNAPSHOT_SIZE];

/**
 * @brief Count the live LVGL timers
 *
 * @details Walks the LVGL timer list, which guiTask mutates inside lv_timer_handler, so the list is
 *          only read while lvgl_mutex is held. The holder check keeps the walk safe when the caller
 *          already runs in the GUI task. Returns -1 instead of a wrong count when the list cannot be
 *          read safely, so an unavailable reading is never mistaken for an empty list.
 *
 * @return Number of live timers, or -1 if the list could not be read safely.
 */
static int32_t lvglTimerCount()
{
    if (lvgl_mutex == NULL)
        return -1;

    const bool alreadyHeld = xSemaphoreGetMutexHolder(lvgl_mutex) == xTaskGetCurrentTaskHandle();
    if (!alreadyHeld && xSemaphoreTake(lvgl_mutex, pdMS_TO_TICKS(100)) != pdTRUE)
        return -1;

    int32_t count = 0;
    for (lv_timer_t *timer = lv_timer_get_next(NULL); timer != NULL; timer = lv_timer_get_next(timer))
        count++;

    if (!alreadyHeld)
        xSemaphoreGive(lvgl_mutex);
    return count;
}

/**
 * @brief Build a memory snapshot: heap internal/PSRAM, LVGL pool and task stacks
 *
 * @return Pointer to a static buffer with the formatted snapshot
 */
const char *diagSnapshotMemory()
{
    multi_heap_info_t internal;
    multi_heap_info_t psram;
    heap_caps_get_info(&internal, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    heap_caps_get_info(&psram, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    size_t off = 0;
    off += snprintf(memSnapshot + off, MEM_SNAPSHOT_SIZE - off,
                    "Heap internal: free %u  minEver %u  largestBlock %u\n",
                    (unsigned)internal.total_free_bytes, (unsigned)internal.minimum_free_bytes,
                    (unsigned)internal.largest_free_block);
    if (off >= MEM_SNAPSHOT_SIZE)
        return memSnapshot;
    off += snprintf(memSnapshot + off, MEM_SNAPSHOT_SIZE - off,
                    "Heap PSRAM:    free %u  minEver %u  largestBlock %u\n",
                    (unsigned)psram.total_free_bytes, (unsigned)psram.minimum_free_bytes,
                    (unsigned)psram.largest_free_block);
    if (off >= MEM_SNAPSHOT_SIZE)
        return memSnapshot;

    if (lv_is_initialized())
    {
        lv_mem_monitor_t mon;
        lv_mem_monitor(&mon);
        off += snprintf(memSnapshot + off, MEM_SNAPSHOT_SIZE - off,
                        "LVGL mem: used %u of %u, max %u, frag %u%%, timers %d\n",
                        (unsigned)(mon.total_size - mon.free_size), (unsigned)mon.total_size,
                        (unsigned)mon.max_used, mon.frag_pct, (int)lvglTimerCount());
    }
    else
    {
        off += snprintf(memSnapshot + off, MEM_SNAPSHOT_SIZE - off,
                        "LVGL mem: not initialized\n");
    }
    if (off >= MEM_SNAPSHOT_SIZE)
        return memSnapshot;

    off += snprintf(memSnapshot + off, MEM_SNAPSHOT_SIZE - off,
                    "Stack minFree bytes: GUI %d  GPS %d  Nav %d  Sensor %d  CLI %d  MapRender %d\n",
                    taskStackWatermark(guiTaskHandle), taskStackWatermark(gpsTaskHandle),
                    taskStackWatermark(navTaskHandle), taskStackWatermark(sensorTaskHandle),
                    taskStackWatermark(cliTaskHandle), taskStackWatermark(xTaskGetHandle("MapRenderTask")));
    if (off >= MEM_SNAPSHOT_SIZE)
        return memSnapshot;

    int64_t uptime = esp_timer_get_time() / 1000000LL;
    snprintf(memSnapshot + off, MEM_SNAPSHOT_SIZE - off,
             "--- mem snapshot uptime %lld s ---\n", (long long)uptime);
    return memSnapshot;
}

/**
 * @brief Append a memory snapshot to DIAG.log with a label.
 *
 * @details The snapshot written by diagBootReport() runs before any task exists, so its stack
 *          watermarks are all -1. This one is called once the tasks are running, which makes the
 *          watermarks and the LVGL timer count real readings.
 *
 * @param tag Label written before the snapshot.
 */
void diagLogSnapshot(const char *tag)
{
    if (!storage.getSdLoaded())
        return;

    FILE *log = storage.open(DIAG_LOG_PATH, "a");
    if (!log)
        return;

    char line[64];
    snprintf(line, sizeof(line), "--- %s ---", tag);
    storage.println(log, line);
    storage.println(log, diagSnapshotMemory());
    storage.close(log);
}
