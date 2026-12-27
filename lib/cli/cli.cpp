/**
 * @file cli.cpp
 * @author @Hpsaturn
 * @brief  Network CLI and custom internal commands
 * @version 0.4.0
 * @date 2026-12
 */

#ifndef DISABLE_CLI
#include "cli.hpp"
#include "connectivity.hpp"
#include "esp_heap_caps.h"
#include <array>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "esp_system.h"
#include "esp_flash.h"
#include "esp_ota_ops.h"
#include "esp_image_format.h"
#include "esp_littlefs.h"
#include "display.hpp"
#include "globalGuiDef.h"
#include "../lvgl/src/lvglSubjects.hpp"
#include <lgfx/utility/lgfx_miniz.h>

extern Storage storage;

static WiFiClient client;

/**
 * @brief Source descriptor for the screenshot PNG encoder.
 */
struct ScreenCaptureSource
{
    const uint16_t *buffer;   /**< RGB565 frame buffer. */
    uint16_t width;           /**< Frame width in pixels. */
};

/**
 * @brief PNG row callback that converts one RGB565 row to RGB888.
 */
static uint8_t *screenshotRowCallback(uint8_t *pImage, int flip, int w, int h, int y, int, void *target)
{
    auto src = static_cast<const ScreenCaptureSource *>(target);
    uint32_t ypos = (flip ? (uint32_t)(h - 1 - y) : (uint32_t)y);
    const uint16_t *row = src->buffer + (size_t)ypos * src->width;
    uint8_t *dst = pImage;
    for (int x = 0; x < w; ++x)
    {
        uint16_t c = row[x];
        *dst++ = (uint8_t)((c >> 8) & 0xF8);
        *dst++ = (uint8_t)((c >> 3) & 0xFC);
        *dst++ = (uint8_t)((c << 3) & 0xF8);
    }
    return pImage;
}

/**
 * @brief Encodes an RGB565 frame buffer to a PNG image in memory.
 *
 * @param datalen Pointer to store the resulting PNG length.
 * @param frame   RGB565 frame buffer.
 * @param width   Frame width in pixels.
 * @param height  Frame height in pixels.
 * @return Heap-allocated PNG data (caller frees) or nullptr on failure.
 */
static uint8_t *encodeScreenPng(size_t *datalen, const uint16_t *frame, uint16_t width, uint16_t height)
{
    uint8_t *rgbRow = (uint8_t *)malloc((size_t)width * 3);
    if (!rgbRow)
        return nullptr;

    ScreenCaptureSource src = { frame, width };
    uint8_t *png = (uint8_t *)tdefl_write_image_to_png_file_in_memory_ex_with_cb(
        rgbRow, width, height, 3, datalen, 6, 0, (tdefl_get_png_row_func)screenshotRowCallback, &src);
    free(rgbRow);
    return png;
}

/**
 * @brief Captures a screenshot of the current screen and saves it to the SD card.
 *
 * @details The frame is captured from the LVGL draw buffer during a synchronous
 *          refresh instead of reading back the panel GRAM, so it does not depend
 *          on panel readback support.
 *
 * @param filename Path where the screenshot will be saved.
 * @param response Stream to send operation messages.
 * @return true if the screenshot was successfully created and saved, false otherwise.
 */
bool captureScreenshot(const char *filename, Stream *response)
{
    const uint16_t width = display().width();
    const uint16_t height = display().height();
    uint16_t *frame = (uint16_t *)heap_caps_malloc((size_t)width * height * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    if (!frame)
    {
        response->println("Failed to allocate screenshot buffer");
        return false;
    }

    if (!display().beginCapture(frame, width, height))
    {
        response->println("Screenshot not supported on this display");
        heap_caps_free(frame);
        return false;
    }

    size_t dlen = 0;
    uint8_t *png = nullptr;
    waitScreenRefresh = true;
    if (lvgl_mutex != NULL && xSemaphoreTake(lvgl_mutex, portMAX_DELAY) == pdTRUE)
    {
        lv_obj_invalidate(lv_screen_active());
        lv_refr_now(display_drv);
        display().waitFlushDone();
        xSemaphoreGive(lvgl_mutex);
        png = (uint8_t *)encodeScreenPng(&dlen, frame, width, height);
    }
    display().endCapture();
    waitScreenRefresh = false;
    heap_caps_free(frame);

    if (!png)
    {
        response->println("Failed to create PNG");
        return false;
    }

    FILE *file = storage.open(filename, "w");
    bool result = false;
    if (file)
    {
        size_t err = storage.write(file, (uint8_t *)png, dlen);
        if (err != 0)
            response->println("Screenshot saved");
        else
            response->println("Error writing screenshot");
        storage.close(file);
        result = true;
    }
    else
        response->println("Failed to open file for writing");
    free(png);

    return result;
}

/**
 * @brief Captures a screenshot and sends it over WiFi to a remote PC.
 *
 * @param filename Path where the screenshot will be saved and read from.
 * @param pc_ip IP address of the remote PC to send the screenshot to.
 * @param pc_port Port of the remote PC to send the screenshot to.
 * @param response Stream to send operation messages.
 */
void captureScreenshot(const char *filename, const char *pc_ip, uint16_t pc_port, Stream *response)
{
    if (!client.connect(pc_ip, pc_port))
    {
        response->println("Connection to server failed");
        return;
    }

    response->println("Connected to server");

    if (!captureScreenshot(filename, response))
    {
        client.stop();
        return;
    }

    FILE* file = storage.open(filename, "r");
    if (!file)
    {
        response->println("Failed to open file for reading");
        client.stop();
        return;
    }

    while (storage.fileAvailable(file))
    {
        size_t size = 0;
        uint8_t buffer[512];
        size = storage.read(file, buffer, sizeof(buffer));
        if (size > 0)
            client.write(buffer, size);
    }

    storage.close(file);
    client.stop();
    response->println("Screenshot sent over WiFi");
}

/**
 * @brief Startup logo, with the firmware version right-aligned under the letters.
 *
 * @details Built at compile time: the version overwrites the last blanks of the bottom row.
 */
static constexpr auto logo = []
{
    constexpr char art[] =
"\r\n"
"\033[1;38;5;32m                ▗▄▛\r\n"
"            ░▒▓███▘\r\n"
"        ░▒▓██████▘  \033[1;39m░▓██  ░▓██████  ░▓████████ ░▓███████   ░▓██████  ░▓██  ░▓██\r\n"
"\033[1;38;5;32m    ░▒▓█████████▘   \033[1;39m░▓██ ░▓██  ░▓██ ░▓██       ░▓██  ░▓██ ░▓██  ░▓██ ░▓██  ░▓██\r\n"
"\033[1;38;5;32m ░▒▓███████████▛    \033[1;39m░▓██ ░▓██       ░▓██████   ░▓██  ░▓██ ░▓██  ░▓██ ░▓██  ░▓██\r\n"
"\033[1;38;5;32m      ░▒▓█████▌     \033[1;39m░▓██ ░▓██       ░▓██       ░▓██  ░▓██ ░▓████████  ░▓██░▓██\r\n"
"\033[1;38;5;32m         ▓███▛      \033[1;39m░▓██ ░▓██  ░▓██ ░▓██       ░▓██  ░▓██ ░▓██  ░▓██   ░▓████\r\n"
"\033[1;38;5;32m         ▒██▛       \033[1;39m░▓██  ░▓██████  ░▓████████ ░▓██  ░▓██ ░▓██  ░▓██    ░▓██\r\n"
"\033[1;38;5;32m         ░█▛\r\n"
"          ▐▘\033[0m                                                                   \r\n"
"\r\n";
    constexpr char version[] = "v" VERSION;
    constexpr size_t versionLength = sizeof(version) - 1;
    constexpr size_t versionStart = sizeof(art) - sizeof("\r\n\r\n") - versionLength;
    std::array<char, sizeof(art)> text{};
    for (size_t i = 0; i < sizeof(art); i++)
        text[i] = art[i];
    for (size_t i = 0; i < versionLength; i++)
        text[versionStart + i] = version[i];
    return text;
}();

static const char* TAG = "CLI";

/**
 * @brief Reboots the ESP device.
 * 
 * @details CLI command: reboot
 */
void wcli_reboot(char *args, Stream *response)
{
    esp_restart();
}

/**
 * @brief Puts ESP device into deep sleep (shutdown).
 * 
 * @details CLI command: poweroff
 */
void wcli_poweroff(char *args, Stream *response)
{
    power().shutdown();
}

/**
 * @brief Displays device information such as memory, filesystem, PSRAM, flash, and GPS parameters.
 * 
 * @details CLI command: info
 */
void wcli_info(char *args, Stream *response)
{
    setlocale(LC_NUMERIC, "");
    size_t totalFS;
    size_t usedFS;
    size_t freeFS = 0;
    esp_littlefs_info("spiffs", &totalFS, &usedFS);
    freeFS = totalFS - usedFS;

    response->println();
    wcli.status(response);
    response->printf("Total Memory\t: %3.0iKb\r\n",heap_caps_get_total_size(MALLOC_CAP_8BIT)/1000);
    response->printf("FS total\t: %u bytes\r\n", totalFS);
    response->printf("FS used\t\t: %u bytes\r\n", usedFS);
    response->printf("FS free\t\t: %u bytes\r\n", freeFS);
    size_t psramTotal = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    if (psramTotal > 0)
    {
        size_t psramFree = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        size_t psramLargestBlock = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
        response->printf("PSRAM total\t: %zu bytes\r\n", psramTotal);
        response->printf("PSRAM used\t: %zu bytes\r\n", psramTotal - psramFree);
        response->printf("PSRAM free\t: %zu bytes\r\n", psramFree);
        response->printf("PSRAM largest\t: %zu bytes\r\n", psramLargestBlock);
    }
    uint32_t flash_size = 0;
    esp_flash_get_size(NULL, &flash_size);
    response->printf("Flash size\t: %u bytes\r\n", flash_size);
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_image_metadata_t metadata;
    bool imageValid = false;
    if (running)
    {
        esp_partition_pos_t part_pos = { .offset = running->address, .size = running->size };
        if (esp_image_verify(ESP_IMAGE_VERIFY, &part_pos, &metadata) == ESP_OK)
            imageValid = true;
    }
    if (imageValid)
        response->printf("Program size\t: %u bytes\r\n", metadata.image_len);
    else
        response->printf("Program size\t: unknown\r\n");
    if (enableWeb)
        response->println("Web file server\t: \033[1;32menabled\033[0;37m");
    else
        response->println("Web file server\t: \033[1;31mdisabled\033[0;37m");
    response->printf("\r\n");
    response->printf("GPS Baud rate\t: %i baud\r\n",gpsBaudDetected);
    response->printf("GPS Tx GPIO:\t: %i\r\n",GPS_TX);
    response->printf("GPS Rx GPIO:\t: %i\r\n",GPS_RX);
}

/**
 * @brief Clears all user settings and resets device to factory defaults.
 * 
 * @details CLI command: wipe
 */
void wcli_wipe(char *args, Stream *response)
{
    response->println("Clearing device to defaults..");
    wcli.clearSettings();
    cfg.clear();
    response->println("done");
}

/**
 * @brief Clears the CLI console.
 * 
 * @details CLI command: clear
 */
void wcli_clear(char *args, Stream *response)
{
    wcli.shell->clear();
}

/**
 * @brief Captures a screenshot to SD card or sends it to a PC over WiFi.
 * 
 * @details CLI command: scshot
 */
void wcli_scshot(char *args, Stream *response)
{
    Pair<String, String> operands = wcli.parseCommand(args);
    String ip = operands.first();
    uint16_t port = operands.second().toInt();
    
    if (ip.isEmpty())
    {
        response->println("Saving to SD..");

        captureScreenshot(SCREENSHOT_TEMP_FILE, response);
        
        response->println("Note: is possible to send it to a PC using: scshot ip port");
    }
    else
    {
        if (!connectivity().isConnected())
        {
            response->println("Please connect your WiFi first!");
            return;
        }
        response->printf("Sending screenshot to %s:%i..\r\n", ip.c_str(), port);

        captureScreenshot(SCREENSHOT_TEMP_FILE, ip.c_str(), port, response);
    }
}

/**
 * @brief Prints a memory snapshot: heap, LVGL pool and task stack watermarks.
 *
 * @details CLI command: mem. Same snapshot is appended to DIAG.log for
 *          long-session comparison. Declared locally to avoid a cli->diag
 *          include cycle (diag includes tasks.hpp -> cli.hpp).
 */
extern const char *diagSnapshotMemory();

/**
 * @brief CLI command: print a memory snapshot and append it to DIAG.log when an SD card is mounted.
 *
 * @param args Command arguments (unused).
 * @param response Output stream of the CLI.
 */
void wcli_mem(char *args, Stream *response)
{
    response->print(diagSnapshotMemory());
    if (storage.getSdLoaded())
    {
        FILE *log = storage.open("/sdcard/DIAG.log", "a");
        if (log)
        {
            storage.println(log, diagSnapshotMemory());
            storage.close(log);
            response->println("Snapshot appended to DIAG.log");
        }
    }
}

/**
 * @brief Lists user preference keys and their values.
 * @author @Hpsaturn. Method migrated from CanAirIO project  
 *
 * @details Shows only basic keys unless 'all' is specified.
 * 
 */
void wcli_klist(char *args, Stream *response)
{
    Pair<String, String> operands = wcli.parseCommand(args);
    String opt = operands.first();
    int key_count = PKEYS::KUSER+1;
    if (opt.equals("all"))
        key_count = 0; // Only show the basic keys to configure
    response->printf("\n%11s \t%s \t%s \r\n", "KEYNAME", "DEFINED", "VALUE");
    response->printf("\n%11s \t%s \t%s \r\n", "=======", "=======", "=====");

    for (int i = key_count; i < PKEYS::KCOUNT; i++)
    {
        if (i == PKEYS::KUSER) 
            continue;
        String key = cfg.getKey((CONFKEYS)i);
        bool isDefined = cfg.isKey(key);
        String defined = isDefined ? "custom " : "default";
        String value = "";
        if (isDefined) 
            value = cfg.getValue(key);
        response->printf("%11s \t%s \t%s \r\n", key.c_str(), defined.c_str(), value.c_str());
    }
}

/**
 * @brief Sets a user preference key to a given value.
 * @author @Hpsaturn. Method migrated from CanAirIO project
 * 
 * @details CLI command: kset
 */
void wcli_kset(char *args, Stream *response)
{
    Pair<String, String> operands = wcli.parseCommand(args);
    String key = operands.first();
    String v = operands.second();
    if (cfg.saveAuto(key,v))
        response->printf("saved key %s\t: %s\r\n", key.c_str(), v.c_str());
}

/**
 * @brief Toggles outputting NMEA sentences in the CLI.
 * 
 * @details CLI command: outnmea
 */
void wcli_outnmea(char *args, Stream *response)
{
    nmea_output_enable = !nmea_output_enable;
}

/**
 * @brief Cancels NMEA output (Ctrl+C handler).
 *
 */
void wcli_abort_handler() 
{
    if (nmea_output_enable)
    {
        nmea_output_enable = false;
        vTaskDelay(pdMS_TO_TICKS(100));
        Serial.println("\r\nCancel NMEA output!");
    } 
}

/**
 * @brief Enables or disables the Web file server.
 *
 * @details CLI command: webfile
 */
void wcli_webfile(char *args, Stream *response)
{
    Pair<String, String> operands = wcli.parseCommand(args);
    String commands = operands.first();

    if (commands.isEmpty())
        response->println(F("missing parameter use: webfile \033[1;32menable/disable\033[0;37m"));
    else
    {
        if (commands.equals("enable"))
        {
            cfg.saveBool(PKEYS::KWEB_FILE, true);
            response->println("");
            response->printf("Web file server \033[1;32menabled\033[0;37m\r\n");
            response->println("Please reboot device");
        }
        if (commands.equals("disable"))
        {
            cfg.saveBool(PKEYS::KWEB_FILE, false);
            response->println("");
            response->printf("Web file server \033[1;32mdisabled\033[0;37m\r\n");
            response->println("Please reboot device");
        }
    }
}

/**
 * @brief Puts the IceNav logo on the CLI remote shell (Telnet).
 *
 * @details The library sets its own logo every time it starts the server, so the CLI task repeats the call.
 */
void initRemoteShell()
{
    #ifndef DISABLE_CLI_TELNET 
        if (wcli.isTelnetRunning())
            wcli.shellTelnet->attachLogo(logo.data());
    #endif
}

/**
 * @brief Initializes the local CLI shell, adds core commands, and sets up the environment.
 *
 */
void initShell()
{
    wcli.shell->attachLogo(logo.data());
    wcli.setSilentMode(true);
    // Main Commands:
    wcli.add("reboot", &wcli_reboot, "\tperform a ESP32 reboot");
    wcli.add("poweroff", &wcli_poweroff, "\tperform a ESP32 deep sleep");
    wcli.add("wipe", &wcli_wipe, "\t\twipe preferences to factory default");
    wcli.add("info", &wcli_info, "\t\tget device information");
    wcli.add("mem", &wcli_mem, "\t\tmemory snapshot (heap, LVGL, stacks)");
    wcli.add("clear", &wcli_clear, "\t\tclear shell");
    wcli.add("scshot", &wcli_scshot, "\tscreenshot to SD or sending a PC");
    wcli.add("webfile", &wcli_webfile, "\tenable/disable Web file server");
    wcli.add("klist", &wcli_klist, "\t\tlist of user preferences. ('all' param show all)");
    wcli.add("kset", &wcli_kset, "\t\tset an user extra preference");
    wcli.add("outnmea", &wcli_outnmea, "\ttoggle GPS NMEA output (or Ctrl+C to stop)");
    wcli.shell->overrideAbortKey(&wcli_abort_handler);
    wcli.begin("IceNav");
}

/**
 * @brief Initializes the WiFi CLI, including local and remote shells.
 *
 */
void initCLI() 
{
    Serial.begin(115200);
    ESP_LOGV(TAG, "init CLI");
    initShell(); 
    initRemoteShell();
}

#endif
