#pragma once

#include <stddef.h>

#include "filesystem/fatfs/ff.h"

struct CalcStoragePaths {
    const char *primary;
    const char *alternate;
    const char *legacy_temp;
};

/* Opens the newest complete snapshot at the start of its text payload. */
bool calcStorageOpen(FIL *file, const CalcStoragePaths &paths, size_t max_payload);

/* Read and verify in the caller's existing payload buffer. On failure
 * size is zero and the contents of data must be ignored. Closes all files. */
bool calcStorageLoad(FIL *file, const CalcStoragePaths &paths, char *data,
                     size_t capacity, size_t &size);

/* Writes the inactive slot, keeping the newest complete snapshot available. */
bool calcStorageSave(FIL *file, const CalcStoragePaths &paths, const char *data,
                     size_t size, size_t max_payload);
