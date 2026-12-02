#include "androidauto_h264.h"
#include <string.h>

static size_t start_code(const uint8_t *data, size_t size)
{
    size_t zeros = 0;
    while (zeros < size && !data[zeros])
        ++zeros;
    return zeros >= 2 && zeros < size && data[zeros] == 1 ? zeros + 1 : 0;
}

bool androidauto_h264_submit(androidauto_h264_t *stream, const uint8_t *data, size_t size,
                             uint64_t timestamp_us, androidauto_video_write_t write, void *context)
{
    if (!size || !data || !stream || !write)
        return false;
    while (size)
    {
        size_t prefix = start_code(data, size);
        if (!prefix || size - prefix < 2 || (data[prefix] & 0x80))
            return false;
        unsigned type = data[prefix] & 31;
        if (type != 7 && type != 8 && type != 9)
        {
            if (stream->size)
            {
                if (!stream->sps || !stream->pps || !write(true, stream->parameters, stream->size, timestamp_us, context))
                    return false;
                stream->size = 0;
                stream->sps = stream->pps = false;
                stream->configured = true;
            }
            return stream->configured && write(false, data, size, timestamp_us, context);
        }
        size_t next = prefix + 1;
        for (; next + 2 < size; ++next)
        {
            if (!data[next] && !data[next + 1] &&
                (data[next + 2] == 1 || (next + 3 < size && !data[next + 2] && data[next + 3] == 1)))
                break;
        }
        if (next + 2 >= size)
            next = size;
        if (type != 9)
        {
            if (next > sizeof(stream->parameters) - stream->size)
                return false;
            memcpy(stream->parameters + stream->size, data, next);
            stream->size += next;
            stream->sps |= type == 7;
            stream->pps |= type == 8;
        }
        data += next;
        size -= next;
    }
    return true;
}
