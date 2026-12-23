#ifndef DEMO_H264_UNIT_H
#define DEMO_H264_UNIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static inline bool h264_starts_idr(const uint8_t *bytes, size_t size)
{
    unsigned zeros = 0;
    for (size_t index = 0; index + 2 < size; ++index)
    {
        if (bytes[index] == 1 && zeros >= 2)
        {
            unsigned type = bytes[index + 1] & 31;
            if (type >= 1 && type <= 5)
            {
                bool first_macroblock_zero = (bytes[index + 2] & 0x80) != 0;
                return type == 5 && first_macroblock_zero;
            }
        }
        zeros = bytes[index] == 0 ? zeros + 1 : 0;
    }
    return false;
}

#endif
