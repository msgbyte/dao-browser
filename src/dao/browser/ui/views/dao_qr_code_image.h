// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef DAO_BROWSER_UI_VIEWS_DAO_QR_CODE_IMAGE_H_
#define DAO_BROWSER_UI_VIEWS_DAO_QR_CODE_IMAGE_H_

#include "ui/gfx/image/image_skia.h"

namespace gfx {
class Image;
}

namespace qr_code_generator {
struct GeneratedCode;
}

namespace dao {

// Renders each requested scale from the QR matrix with a four-module margin.
// Dense codes omit the optional favicon to protect alignment patterns.
gfx::ImageSkia RenderDaoQrCode(const qr_code_generator::GeneratedCode& code,
                               int size);
gfx::ImageSkia RenderDaoQrCode(const qr_code_generator::GeneratedCode& code,
                               int size,
                               const gfx::Image& center_icon);

}  // namespace dao

#endif  // DAO_BROWSER_UI_VIEWS_DAO_QR_CODE_IMAGE_H_
