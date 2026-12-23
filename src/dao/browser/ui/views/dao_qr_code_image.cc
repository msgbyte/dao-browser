// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "dao/browser/ui/views/dao_qr_code_image.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#include "base/numerics/safe_conversions.h"
#include "components/qr_code_generator/qr_code_generator.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkCanvas.h"
#include "third_party/skia/include/core/SkImage.h"
#include "third_party/skia/include/core/SkPaint.h"
#include "third_party/skia/include/core/SkSamplingOptions.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/image/image.h"
#include "ui/gfx/image/image_skia_rep.h"
#include "ui/gfx/image/image_skia_source.h"

namespace dao {

namespace {

constexpr int kQuietZoneModules = 4;
constexpr int kLocatorSizeModules = 7;
constexpr int kVersion2Modules = 25;
constexpr int kVersion7Modules = 45;
constexpr SkColor kModuleColor = SkColorSetRGB(52, 98, 166);
constexpr SkColor kLocatorColor = SkColorSetRGB(31, 65, 115);
constexpr SkColor kBackgroundColor = SK_ColorWHITE;

bool IsLocatorModule(int x, int y, int qr_size) {
  const bool in_left = x < kLocatorSizeModules;
  const bool in_right = x >= qr_size - kLocatorSizeModules;
  const bool in_top = y < kLocatorSizeModules;
  const bool in_bottom = y >= qr_size - kLocatorSizeModules;
  return (in_left && in_top) || (in_right && in_top) || (in_left && in_bottom);
}

SkRect ModuleRect(int x, int y, int module_span, float module_size) {
  // Round shared edges so adjacent modules meet at every scale.
  auto edge = [module_size](int index) {
    return std::round((kQuietZoneModules + index) * module_size);
  };
  return SkRect::MakeLTRB(edge(x), edge(y), edge(x + module_span),
                          edge(y + module_span));
}

void DrawLocator(SkCanvas* canvas,
                 int x,
                 int y,
                 float module_size,
                 const SkPaint& locator_paint,
                 const SkPaint& background_paint) {
  const SkScalar outer_radius = module_size * 0.35f;
  const SkScalar middle_radius = module_size * 0.25f;
  const SkScalar inner_radius = module_size * 0.15f;

  SkRect outer = ModuleRect(x, y, kLocatorSizeModules, module_size);
  canvas->drawRoundRect(outer, outer_radius, outer_radius, locator_paint);

  SkRect middle =
      ModuleRect(x + 1, y + 1, kLocatorSizeModules - 2, module_size);
  canvas->drawRoundRect(middle, middle_radius, middle_radius, background_paint);

  SkRect inner = ModuleRect(x + 2, y + 2, kLocatorSizeModules - 4, module_size);
  canvas->drawRoundRect(inner, inner_radius, inner_radius, locator_paint);
}

void DrawCenterIcon(SkCanvas* canvas,
                    int qr_size,
                    float module_size,
                    const gfx::ImageSkia& center_icon,
                    const SkPaint& background_paint) {
  // Starting at version 7, alignment patterns can occupy the center. Keep
  // dense codes unobstructed instead of covering these scanner landmarks.
  if (center_icon.isNull() || qr_size >= kVersion7Modules) {
    return;
  }

  // Keep the cutout clear of format information on version 1 and leave
  // extra error correction capacity on version 2.
  const int badge_modules = qr_size <= kVersion2Modules ? 3 : 5;
  const int start = (qr_size - badge_modules) / 2;
  const SkRect badge = ModuleRect(start, start, badge_modules, module_size);
  // Use two thirds of the opening, rounded to an even pixel width.
  const float icon_size = 2 * std::round(badge.width() / 3);
  const int source_size = std::max(center_icon.width(), center_icon.height());
  if (source_size <= 0 || icon_size <= 0) {
    return;
  }

  // Select artwork for the actual destination pixels, even on a 1x screen.
  const SkBitmap& bitmap =
      center_icon.GetRepresentation(icon_size / source_size).GetBitmap();
  if (bitmap.drawsNothing()) {
    return;
  }
  const float scale = icon_size / std::max(bitmap.width(), bitmap.height());
  const float width = std::round(bitmap.width() * scale);
  const float height = std::round(bitmap.height() * scale);
  const SkRect bounds =
      SkRect::MakeXYWH(std::round(badge.centerX() - width / 2),
                       std::round(badge.centerY() - height / 2), width, height);
  canvas->drawRect(badge, background_paint);
  canvas->drawImageRect(bitmap.asImage(), bounds,
                        SkSamplingOptions(SkCubicResampler::CatmullRom()));
}

class DaoQrCodeSource : public gfx::ImageSkiaSource {
 public:
  DaoQrCodeSource(const qr_code_generator::GeneratedCode& code,
                  int size,
                  const gfx::Image& center_icon)
      : qr_size_(code.qr_size),
        modules_(code.data),
        size_(size),
        center_icon_(center_icon.AsImageSkia()) {}

  bool HasRepresentationAtAllScales() const override { return true; }
  gfx::ImageSkiaRep GetImageForScale(float scale) override;

 private:
  const int qr_size_;
  const std::vector<uint8_t> modules_;
  const int size_;
  const gfx::ImageSkia center_icon_;
};

gfx::ImageSkiaRep DaoQrCodeSource::GetImageForScale(float scale) {
  const int size = base::ClampCeil(size_ * scale);
  SkBitmap bitmap;
  bitmap.allocN32Pixels(size, size);
  bitmap.eraseColor(kBackgroundColor);

  SkCanvas canvas(bitmap, SkSurfaceProps{});

  SkPaint module_paint;
  module_paint.setAntiAlias(true);
  module_paint.setColor(kModuleColor);
  module_paint.setStyle(SkPaint::kFill_Style);

  SkPaint locator_paint;
  locator_paint.setAntiAlias(true);
  locator_paint.setColor(kLocatorColor);
  locator_paint.setStyle(SkPaint::kFill_Style);

  SkPaint background_paint;
  background_paint.setAntiAlias(true);
  background_paint.setColor(kBackgroundColor);
  background_paint.setStyle(SkPaint::kFill_Style);

  const int total_modules = qr_size_ + 2 * kQuietZoneModules;
  const float module_size = static_cast<float>(size) / total_modules;
  // Small modules need every pixel. Insetting them can erase entire rows.
  const float radius = module_size >= 4 ? module_size * 0.38f : 0;

  for (int y = 0; y < qr_size_; ++y) {
    for (int x = 0; x < qr_size_; ++x) {
      const size_t idx = static_cast<size_t>(y * qr_size_ + x);
      if ((modules_[idx] & 1) == 0 || IsLocatorModule(x, y, qr_size_)) {
        continue;
      }

      canvas.drawRoundRect(ModuleRect(x, y, 1, module_size), radius, radius,
                           module_paint);
    }
  }

  DrawLocator(&canvas, 0, 0, module_size, locator_paint, background_paint);
  DrawLocator(&canvas, qr_size_ - kLocatorSizeModules, 0, module_size,
              locator_paint, background_paint);
  DrawLocator(&canvas, 0, qr_size_ - kLocatorSizeModules, module_size,
              locator_paint, background_paint);
  DrawCenterIcon(&canvas, qr_size_, module_size, center_icon_,
                 background_paint);

  return gfx::ImageSkiaRep(bitmap, scale);
}

}  // namespace

gfx::ImageSkia RenderDaoQrCode(const qr_code_generator::GeneratedCode& code,
                               int size) {
  return RenderDaoQrCode(code, size, gfx::Image());
}

gfx::ImageSkia RenderDaoQrCode(const qr_code_generator::GeneratedCode& code,
                               int size,
                               const gfx::Image& center_icon) {
  if (size <= 0 || code.qr_size < kLocatorSizeModules ||
      code.data.size() < static_cast<size_t>(code.qr_size) * code.qr_size) {
    return gfx::ImageSkia();
  }

  return gfx::ImageSkia(
      std::make_unique<DaoQrCodeSource>(code, size, center_icon),
      gfx::Size(size, size));
}

}  // namespace dao
