#include "linux_demo.h"

#include <alsa/asoundlib.h>
#include <assert.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static atomic_bool blocked;
static atomic_uint written;
static unsigned silent, calls;
static int16_t output[16384];

snd_pcm_sframes_t __wrap_snd_pcm_avail_update(snd_pcm_t *device)
{
    (void)device;
    return atomic_load(&blocked) ? 0 : 1920;
}

snd_pcm_sframes_t __wrap_snd_pcm_writei(snd_pcm_t *device, const void *data, snd_pcm_uframes_t frames)
{
    (void)device;
    if (++calls == 2)
        return -EAGAIN;
    if (frames > 173)
        frames = 173;
    const int16_t *pcm = data;
    unsigned base = atomic_load(&written);
    assert(base + frames <= sizeof(output) / sizeof(*output));
    for (size_t index = 0; index < frames; ++index)
    {
        output[base + index] = pcm[2 * index];
        if (!pcm[2 * index] && !pcm[2 * index + 1])
            ++silent;
    }
    atomic_fetch_add(&written, frames);
    return (snd_pcm_sframes_t)frames;
}

static void wait_frames(unsigned expected)
{
    for (unsigned attempt = 0; attempt < 1500 && atomic_load(&written) + 1 < expected; ++attempt)
        usleep(1000);
    assert(atomic_load(&written) + 1 >= expected);
}

static void wireless_pcm(rtcp_media_backend_t *media, rtcp_audio_format_t format)
{
    demo_audio_transport(true);
    format.stream_slot = 7;
    uint8_t pcm[352 * 4];
    const unsigned order[] = { 0, 2, 1, 4, 3 };
    for (unsigned index = 0; index < 5; ++index)
    {
        unsigned packet = order[index];
        memset(pcm, packet + 1, sizeof(pcm));
        assert(media->on_audio(RTCP_AUDIO_STREAM_MAIN, pcm, sizeof(pcm), &format,
                               UINT32_MAX - 400 + packet * 352, 0, NULL) == RTCP_OK);
    }
    wait_frames(5 * 352);
    for (unsigned packet = 0; packet < 5; ++packet)
        assert(output[packet * 352 + 100] == (int16_t)(257 * (packet + 1)));
    assert(media->on_audio(RTCP_AUDIO_STREAM_MAIN, pcm, sizeof(pcm), &format, UINT32_MAX - 400, 0, NULL) != RTCP_OK);
    media->on_audio_stop_ex(7, RTCP_AUDIO_STREAM_MAIN, NULL);
    assert(media->on_audio(RTCP_AUDIO_STREAM_MAIN, pcm, sizeof(pcm), &format, 0, 0, NULL) == RTCP_OK);
    demo_audio_transport(false);
    memset(pcm, 9, sizeof(pcm));
    assert(media->on_audio(RTCP_AUDIO_STREAM_MAIN, pcm, sizeof(pcm), &format, 0, 0, NULL) == RTCP_OK);
    wait_frames(6 * 352);
    usleep(80000);
    demo_audio_close();
    assert(output[5 * 352 + 100] == 9 * 257 && atomic_load(&written) == 6 * 352);
}

static void wireless_aac(rtcp_media_backend_t *media, rtcp_audio_format_t format, const char *path)
{
    FILE *file = fopen(path, "rb");
    assert(file);
    uint8_t input[8192];
    size_t total = fread(input, 1, sizeof(input), file);
    fclose(file);
    demo_audio_transport(true);
    format.codec = RTCP_AUDIO_AAC_LC;
    unsigned packets = 0;
    for (size_t offset = 0; offset < total;)
    {
        const uint8_t *header = input + offset;
        assert(total - offset >= 7 && header[0] == 0xff);
        size_t length = ((header[3] & 3U) << 11) | (header[4] << 3) | (header[5] >> 5);
        assert(length > 7 && length <= total - offset);
        assert(media->on_audio(RTCP_AUDIO_STREAM_HIGH, header + 7, length - 7, &format,
                               packets * 1024, 0, NULL) == RTCP_OK);
        offset += length;
        ++packets;
    }
    assert(packets >= 6);
    usleep(120000);
    atomic_store(&blocked, false);
    unsigned expected = (packets - 1) * 1024;
    wait_frames(expected);
    demo_audio_close();
    fprintf(stderr, "AAC packets=%u expected=%u played=%u silent=%u\n", packets, expected, atomic_load(&written), silent);
    assert(atomic_load(&written) <= expected + 1 && silent < expected / 2);
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    bool opus = !strcmp(argv[1], "opus");
    bool aac = !strcmp(argv[1], "aac");
    atomic_store(&blocked, opus || aac);
    demo_options_t options = { .playback = "test" };
    rtcp_media_backend_t media = { 0 };
    bool playback = false, capture = false;
    demo_audio_open(&options, &media, &playback, &capture);
    assert(playback && media.on_audio);
    rtcp_audio_format_t format = { .sample_rate = 48000, .clock_rate = 48000,
        .channels = opus ? 1 : 2, .codec = opus ? RTCP_AUDIO_OPUS : RTCP_AUDIO_LPCM,
        .stream_slot = 2, .stream_slot_valid = true };
    if (aac || !strcmp(argv[1], "wireless"))
    {
        if (aac)
            wireless_aac(&media, format, argv[2]);
        else
            wireless_pcm(&media, format);
        return 0;
    }
    uint8_t pcm[352 * 4];
    memset(pcm, 1, sizeof(pcm));
    const uint8_t silence[] = { 0xf8, 0xff, 0xfe };
    unsigned packet_frames = opus ? 960 : 352;
    for (unsigned packet = 0; packet < 10; ++packet)
    {
        assert(media.on_audio(RTCP_AUDIO_STREAM_HIGH, opus ? silence : pcm, opus ? sizeof(silence) : sizeof(pcm),
                              &format, packet * packet_frames, 0, NULL) == RTCP_OK);
        if (!opus)
            for (unsigned attempt = 0; attempt < 200 && atomic_load(&written) < (packet + 1) * packet_frames; ++attempt)
                usleep(1000);
    }
    usleep(50000);
    atomic_store(&blocked, false);
    for (unsigned attempt = 0; attempt < 1000 && atomic_load(&written) + 1 < 10 * packet_frames; ++attempt)
        usleep(1000);
    demo_audio_close();
    fprintf(stderr, "expected=%u played=%u silent=%u\n", 10 * packet_frames, atomic_load(&written), silent);
    assert(opus || silent == 0);
    assert(atomic_load(&written) + 1 >= 10 * packet_frames && atomic_load(&written) <= 10 * packet_frames + 1);
    return 0;
}
