#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct
{
    uint8_t parameters[8192];
    size_t size;
    bool sps, pps, configured;
} androidauto_h264_t;

typedef bool (*androidauto_video_write_t)(bool configuration, const uint8_t *data, size_t size,
                                          uint64_t timestamp_us, void *context);

bool androidauto_h264_submit(androidauto_h264_t *stream, const uint8_t *data, size_t size,
                             uint64_t timestamp_us, androidauto_video_write_t write, void *context);
