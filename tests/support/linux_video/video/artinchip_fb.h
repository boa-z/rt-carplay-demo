#pragma once
#include "mpp_decoder.h"

enum
{
    AICFB_LAYER_TYPE_VIDEO,
    AICFB_UPDATE_LAYER_CONFIG,
    AICFB_RM_DMABUF,
    AICFB_ADD_DMABUF,
    AICFB_WAIT_FOR_VSYNC
};

struct dma_buf_info
{
    int fd;
};

struct aicfb_layer_data
{
    int layer_id, enable;
    struct mpp_buf buf;
    struct mpp_size scale_size;
    struct
    {
        int x, y;
    } pos;
};
