#include "androidauto_h264.h"
#include <assert.h>
#include <string.h>

static const uint8_t config[] = { 0, 0, 0, 1, 0x67, 0x64, 0, 0, 1, 0x68, 0xce };
static const uint8_t idr[] = { 0, 0, 1, 0x65, 0x80 };

typedef struct
{
    unsigned configs, frames;
    bool refuse;
} recorder_t;

static bool record(bool parameters, const uint8_t *data, size_t size, uint64_t timestamp, void *context)
{
    recorder_t *sink = context;
    assert(timestamp == 42);
    if (parameters)
    {
        assert(size == sizeof(config) && !memcmp(data, config, size));
        ++sink->configs;
    }
    else
    {
        assert(size == sizeof(idr) && !memcmp(data, idr, size));
        ++sink->frames;
    }
    return !sink->refuse;
}

int main(void)
{
    androidauto_h264_t stream = { 0 };
    recorder_t sink = { 0 };
    assert(!androidauto_h264_submit(&stream, idr, sizeof(idr), 42, record, &sink));
    assert(androidauto_h264_submit(&stream, config, 6, 0, record, &sink));
    assert(androidauto_h264_submit(&stream, config + 6, sizeof(config) - 6, 0, record, &sink));
    assert(androidauto_h264_submit(&stream, idr, sizeof(idr), 42, record, &sink));
    assert(sink.configs == 1 && sink.frames == 1);
    uint8_t joined[sizeof(config) + sizeof(idr)];
    memcpy(joined, config, sizeof(config));
    memcpy(joined + sizeof(config), idr, sizeof(idr));
    assert(androidauto_h264_submit(&stream, joined, sizeof(joined), 42, record, &sink));
    assert(sink.configs == 2 && sink.frames == 2);
    sink.refuse = true;
    assert(!androidauto_h264_submit(&stream, idr, sizeof(idr), 42, record, &sink));
    assert(!androidauto_h264_submit(&stream, joined, sizeof(joined), 42, record, &sink));
    assert(sink.configs == 3 && sink.frames == 3);
    return 0;
}
