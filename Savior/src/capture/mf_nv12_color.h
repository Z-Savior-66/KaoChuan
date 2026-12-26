#pragma once

#include <mfapi.h>
#include "nv12_color.h"

namespace capture {
inline Nv12ColorSpec readMfNv12Color(IMFAttributes* type) {
    UINT32 range = 0, matrix = 0;
    if (!type || FAILED(type->GetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, &range)) ||
        FAILED(type->GetUINT32(MF_MT_YUV_MATRIX, &matrix))) return {};
    return nv12ColorFromMfMetadata(range, matrix);
}
}
