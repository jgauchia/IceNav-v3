/**
 * @file diag.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  Boot diagnostics: reset reason logging and crash coredump recovery
 * @version 0.4.0
 * @date 2026-12
 */

#pragma once

void diagBootReport();
void diagLogSnapshot(const char *tag);
const char *diagSnapshotMemory();
