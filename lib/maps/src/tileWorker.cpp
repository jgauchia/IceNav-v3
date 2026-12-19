/**
 * @file tileWorker.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Task that prepares the next map tile while the render task paints the current one
 * @version 0.3.3
 * @date 2026-12
 */

#include "tileWorker.hpp"

#include <cstdint>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

/// Jobs one tile needs at most: its read and its inflate.
static constexpr uint8_t WORKER_JOBS = 2;
static constexpr uint32_t WORKER_STACK = 4096;

/// A job waiting for its turn.
struct PostedJob
{
    TileWorker::Job job;
    void* argument;
};

static QueueHandle_t workerQueue = nullptr;
static SemaphoreHandle_t workerDone = nullptr;
static TaskHandle_t workerTask = nullptr;
static uint8_t workerPending = 0;

/**
 * @brief Takes the posted jobs one by one and signals each one when it ends.
 *
 * @param pvParameters Unused.
 */
void TileWorker::run(void* pvParameters)
{
    for (;;)
    {
        PostedJob posted = {};
        if (xQueueReceive(workerQueue, &posted, portMAX_DELAY) != pdTRUE)
            continue;
        posted.job(posted.argument);
        xSemaphoreGive(workerDone);
    }
}

/**
 * @brief Queues a job. The first one creates the task.
 *
 * @param job      Function to run.
 * @param argument Argument for the function, alive until wait() returns.
 * @return False when there is no memory for the task or no room for the job.
 */
bool TileWorker::post(Job job, void* argument)
{
    if (workerPending >= WORKER_JOBS)
        return false;
    if (workerQueue == nullptr)
        workerQueue = xQueueCreate(WORKER_JOBS, sizeof(PostedJob));
    if (workerDone == nullptr)
        workerDone = xSemaphoreCreateCounting(WORKER_JOBS, 0);
    if (workerQueue == nullptr || workerDone == nullptr)
        return false;
    // Core 1: the render task keeps core 0 busy, and the GUI still preempts this one.
    if (workerTask == nullptr &&
        xTaskCreatePinnedToCore(run, "Tile Worker", WORKER_STACK, nullptr, 2, &workerTask, 1) != pdPASS)
    {
        workerTask = nullptr;
        return false;
    }

    const PostedJob posted = {job, argument};
    if (xQueueSend(workerQueue, &posted, 0) != pdTRUE)
        return false;
    workerPending++;
    return true;
}

/**
 * @brief Waits until every posted job has ended.
 */
void TileWorker::wait()
{
    for (; workerPending > 0; workerPending--)
        xSemaphoreTake(workerDone, portMAX_DELAY);
}
