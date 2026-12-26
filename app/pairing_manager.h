/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define CARPLAY_PAIR_FILES_MAX    24
#define CARPLAY_PAIR_FILENAME_MAX 96
typedef enum
{
    CARPLAY_PAIR_USB,
    CARPLAY_PAIR_AIRPLAY,
    CARPLAY_PAIR_BLUETOOTH,
} carplay_pair_kind_t;

typedef struct
{
    carplay_pair_kind_t kind;
    uint8_t identifier[64];
    size_t identifier_len;
    char name[CARPLAY_PAIR_FILENAME_MAX];
    size_t bytes;
} carplay_pair_file_t;
bool carplay_pair_filename_allowed(const char *name);
/* Includes backup-only and temporary-only records; never reads private key contents. */
int carplay_pair_files_scan(const char *directory, carplay_pair_file_t *files,
                            unsigned capacity, unsigned *count, bool *more);
/* Deletes the primary, backup and temporary copy. Caller must stop owners. */
int carplay_pair_file_forget(const char *directory, const char *name);

/* Called by the connection worker with the receiver stopped. */
int carplay_paired_devices(const carplay_pair_file_t *remove_device, carplay_pair_file_t *devices,
                           unsigned *count, bool *more);
