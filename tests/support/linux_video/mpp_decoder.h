#pragma once

enum
{
    DEC_OK = 0,
    DEC_NO_RENDER_FRAME,
    DEC_NO_EMPTY_FRAME,
    DEC_NO_READY_PACKET,
    DEC_NO_EMPTY_PACKET,
    DEC_ERR_FM_NOT_CREATE = -3,
    MPP_FMT_YUV420P = 1,
    MPP_CODEC_VIDEO_DECODER_H264,
    FRAME_FLAG_ERROR = 1 << 1,
    PACKET_FLAG_KEY = 1 << 3
};

struct mpp_size
{
    unsigned width, height;
};

struct mpp_buf
{
    int format, fd[3], crop_en;
    struct mpp_size size, crop;
};

struct mpp_frame
{
    struct mpp_buf buf;
    unsigned flags;
};

struct mpp_packet
{
    void *data;
    int size;
    unsigned flag;
    long long pts;
};

struct decode_config
{
    int pix_fmt, bitstream_buffer_size, packet_count, extra_frame_num;
};

struct mpp_decoder;
struct mpp_decoder *mpp_decoder_create(int type);
int mpp_decoder_init(struct mpp_decoder *decoder, struct decode_config *config);
void mpp_decoder_destory(struct mpp_decoder *decoder);
int mpp_decoder_decode(struct mpp_decoder *decoder);
int mpp_decoder_get_packet(struct mpp_decoder *decoder, struct mpp_packet *packet, int size);
int mpp_decoder_put_packet(struct mpp_decoder *decoder, struct mpp_packet *packet);
int mpp_decoder_get_frame(struct mpp_decoder *decoder, struct mpp_frame *frame);
int mpp_decoder_put_frame(struct mpp_decoder *decoder, struct mpp_frame *frame);
