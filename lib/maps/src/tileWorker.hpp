/**
 * @file tileWorker.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Task that prepares the next map tile while the render task paints the current one
 * @version 0.3.3
 * @date 2026-12
 */

#pragma once

/**
 * @brief Runs short jobs in order, off the render task.
 *
 * @details Jobs are posted and waited for by whoever holds the map mutex, so only one task uses it at a time.
 */
class TileWorker
{
public:
    /// Work of a job, with the argument it was posted with.
    using Job = void (*)(void* argument);

    static bool post(Job job, void* argument);
    static void wait();

private:
    static void run(void* pvParameters);
};
