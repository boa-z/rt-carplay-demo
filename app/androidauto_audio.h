#pragma once
#include "rtaa/receiver.h"
#include "rtcp/media.h"

static inline bool androidauto_audio_format(rtaa_role role, uint32_t rate, uint8_t channels, uint8_t bits, rtcp_audio_format_t *format)
{
    if (role < RTAA_MEDIA || role > RTAA_SPEECH || bits != 16 || rate != (role == RTAA_MEDIA ? 48000U : 16000U) || channels != (role == RTAA_MEDIA ? 2 : 1))
        return false;
    *format = (rtcp_audio_format_t){ .stream_slot = role == RTAA_MEDIA ? 2 : role == RTAA_SPEECH ? 1
                                                                                                 : 0,
                                     .stream_slot_valid = true,
                                     .codec = RTCP_AUDIO_LPCM,
                                     .sample_rate = rate,
                                     .clock_rate = rate,
                                     .channels = channels };
    return true;
}

static inline int androidauto_audio_focus(unsigned request)
{
    if (request == 4)
        return RTAA_AUDIO_FOCUS_LOSS;
    return request == 1 ? RTAA_AUDIO_FOCUS_GAIN : RTAA_AUDIO_FOCUS_GAIN_TRANSIENT;
}
