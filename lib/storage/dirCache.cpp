/**
 * @file dirCache.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Cache of the SD directories for the files that are searched one after another
 * @version 0.3.3
 * @date 2026-12
 */

#include "dirCache.hpp"

#include <atomic>
#include <cstring>

#include "diskio_impl.h"
#include "diskio_sdmmc.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static constexpr uint32_t SECTOR_BYTES = 512;
static constexpr uint32_t BLOCK_SECTORS = 8;
static constexpr size_t BLOCK_BYTES = SECTOR_BYTES * BLOCK_SECTORS;
static constexpr uint8_t BLOCK_COUNT = 16;
static constexpr uint32_t NO_BLOCK = UINT32_MAX;

/// FatFs drive that keeps the driver of the card, under this cache.
static BYTE cardDrive = FF_DRV_NOT_USED;
static uint32_t cardSectors = 0;
static std::atomic<TaskHandle_t> searchTask{nullptr};
/// Guards the blocks: the one who frees them does not hold the lock of FatFs.
static SemaphoreHandle_t cacheMutex = nullptr;
static uint8_t* blocks = nullptr;
static uint32_t blockNumber[BLOCK_COUNT] = {};
static uint32_t blockUse[BLOCK_COUNT] = {};
static uint32_t useClock = 0;

/**
 * @brief Forgets the blocks that hold any sector of a range.
 *
 * @param sector First sector.
 * @param count  Number of sectors.
 */
static void dropBlocks(uint32_t sector, uint32_t count)
{
    const uint32_t first = sector / BLOCK_SECTORS;
    const uint32_t last = (sector + count - 1) / BLOCK_SECTORS;
    for (uint8_t i = 0; i < BLOCK_COUNT; i++)
    {
        if (blockNumber[i] < first || blockNumber[i] > last)
            continue;
        blockNumber[i] = NO_BLOCK;
        blockUse[i] = 0;
    }
}

/**
 * @brief Reads a block from the card over the one used longest ago.
 *
 * @details Through internal memory: the driver reads a PSRAM buffer one sector at a time.
 *
 * @param number Block of the card.
 * @return Its position in the cache, or BLOCK_COUNT when it could not be read.
 */
static uint8_t loadBlock(uint32_t number)
{
    if ((uint64_t)(number + 1) * BLOCK_SECTORS > cardSectors)
        return BLOCK_COUNT;
    uint8_t* transfer = static_cast<uint8_t*>(heap_caps_aligned_alloc(64, BLOCK_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    if (transfer == nullptr)
        return BLOCK_COUNT;

    uint8_t slot = 0;
    for (uint8_t i = 1; i < BLOCK_COUNT; i++)
    {
        if (blockUse[i] < blockUse[slot])
            slot = i;
    }
    const bool loaded = ff_disk_read(cardDrive, transfer, number * BLOCK_SECTORS, BLOCK_SECTORS) == RES_OK;
    if (loaded)
    {
        memcpy(blocks + BLOCK_BYTES * slot, transfer, BLOCK_BYTES);
        blockNumber[slot] = number;
    }
    heap_caps_free(transfer);
    return loaded ? slot : BLOCK_COUNT;
}

/**
 * @brief Copies a sector from the cache, bringing its block from the card when it is not there.
 *
 * @param buffer Destination.
 * @param sector Sector of the card.
 * @return False when the caller has to read it from the card.
 */
static bool readCached(BYTE* buffer, uint32_t sector)
{
    xSemaphoreTake(cacheMutex, portMAX_DELAY);
    uint8_t slot = BLOCK_COUNT;
    if (blocks != nullptr)
    {
        const uint32_t number = sector / BLOCK_SECTORS;
        for (slot = 0; slot < BLOCK_COUNT && blockNumber[slot] != number; slot++)
            ;
        if (slot == BLOCK_COUNT)
            slot = loadBlock(number);
    }
    if (slot < BLOCK_COUNT)
    {
        memcpy(buffer, blocks + BLOCK_BYTES * slot + SECTOR_BYTES * (sector % BLOCK_SECTORS), SECTOR_BYTES);
        blockUse[slot] = ++useClock;
    }
    xSemaphoreGive(cacheMutex);
    return slot < BLOCK_COUNT;
}

/**
 * @brief Initializes the card for FatFs.
 *
 * @param drive Unused, there is only one card.
 * @return Status of the card.
 */
static DSTATUS initDisk(BYTE drive)
{
    return ff_disk_initialize(cardDrive);
}

/**
 * @brief Tells FatFs the status of the card.
 *
 * @param drive Unused, there is only one card.
 * @return Status of the card.
 */
static DSTATUS diskStatus(BYTE drive)
{
    return ff_disk_status(cardDrive);
}

/**
 * @brief Reads sectors for FatFs, from the cache only in the task that is searching a file.
 *
 * @param drive  Unused, there is only one card.
 * @param buffer Destination.
 * @param sector First sector.
 * @param count  Number of sectors.
 * @return Result of the read.
 */
static DRESULT readDisk(BYTE drive, BYTE* buffer, uint32_t sector, unsigned count)
{
    if (count == 1 && searchTask == xTaskGetCurrentTaskHandle() && readCached(buffer, sector))
        return RES_OK;
    return ff_disk_read(cardDrive, buffer, sector, count);
}

/**
 * @brief Writes sectors for FatFs, straight to the card.
 *
 * @param drive  Unused, there is only one card.
 * @param buffer Data to write.
 * @param sector First sector.
 * @param count  Number of sectors.
 * @return Result of the write.
 */
static DRESULT writeDisk(BYTE drive, const BYTE* buffer, uint32_t sector, unsigned count)
{
    xSemaphoreTake(cacheMutex, portMAX_DELAY);
    dropBlocks(sector, count);
    const DRESULT result = ff_disk_write(cardDrive, buffer, sector, count);
    xSemaphoreGive(cacheMutex);
    return result;
}

/**
 * @brief Passes a control command of FatFs to the card.
 *
 * @param drive   Unused, there is only one card.
 * @param command Command code.
 * @param data    Data of the command.
 * @return Result of the command.
 */
static DRESULT controlDisk(BYTE drive, BYTE command, void* data)
{
    if (command != CTRL_TRIM)
        return ff_disk_ioctl(cardDrive, command, data);

    const uint32_t* range = static_cast<const uint32_t*>(data);
    xSemaphoreTake(cacheMutex, portMAX_DELAY);
    dropBlocks(range[0], range[1] - range[0] + 1);
    const DRESULT result = ff_disk_ioctl(cardDrive, command, data);
    xSemaphoreGive(cacheMutex);
    return result;
}

/**
 * @brief Places the cache between FatFs and a card just mounted.
 *
 * @details Before any other task uses the card. The driver moves to the free drive of FatFs; without one, or without
 *          memory, the card stays as it was.
 *
 * @param card Mounted card.
 */
void DirCache::attach(sdmmc_card_t* card)
{
    static const ff_diskio_impl_t CACHED_DISK = {initDisk, diskStatus, readDisk, writeDisk, controlDisk};
    const BYTE drive = ff_diskio_get_pdrv_card(card);
    BYTE spareDrive = FF_DRV_NOT_USED;
    if (cacheMutex == nullptr)
        cacheMutex = xSemaphoreCreateMutex();
    if (cacheMutex == nullptr || cardDrive != FF_DRV_NOT_USED || card->csd.sector_size != SECTOR_BYTES ||
        drive == FF_DRV_NOT_USED || ff_diskio_get_drive(&spareDrive) != ESP_OK)
        return;

    ff_diskio_register_sdmmc(spareDrive, card);
    cardDrive = spareDrive;
    cardSectors = card->csd.capacity;
    ff_diskio_register(drive, &CACHED_DISK);
}

/**
 * @brief Gives the drive of the card back, once unmounted.
 */
void DirCache::detach()
{
    release();
    if (cardDrive == FF_DRV_NOT_USED)
        return;
    ff_diskio_unregister(cardDrive);
    cardDrive = FF_DRV_NOT_USED;
}

/**
 * @brief Lets the calling task read from the cache, and takes its memory the first time.
 *
 * @details One task at a time: the caller holds the mutex of the SD until endSearch().
 */
void DirCache::beginSearch()
{
    if (cardDrive == FF_DRV_NOT_USED)
        return;

    xSemaphoreTake(cacheMutex, portMAX_DELAY);
    if (blocks == nullptr)
    {
        blocks = static_cast<uint8_t*>(heap_caps_malloc(BLOCK_BYTES * BLOCK_COUNT, MALLOC_CAP_SPIRAM));
        for (uint8_t i = 0; i < BLOCK_COUNT; i++)
        {
            blockNumber[i] = NO_BLOCK;
            blockUse[i] = 0;
        }
    }
    xSemaphoreGive(cacheMutex);
    searchTask = xTaskGetCurrentTaskHandle();
}

/**
 * @brief Ends the search: the task reads straight from the card again.
 */
void DirCache::endSearch()
{
    searchTask = nullptr;
}

/**
 * @brief Gives the memory of the cache back.
 */
void DirCache::release()
{
    if (cacheMutex == nullptr)
        return;

    xSemaphoreTake(cacheMutex, portMAX_DELAY);
    heap_caps_free(blocks);
    blocks = nullptr;
    xSemaphoreGive(cacheMutex);
}
