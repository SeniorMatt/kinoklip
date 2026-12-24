// SPDX-License-Identifier: GPL-3.0-or-later
// What the model readers of Model3D share (Model3D.cpp: OBJ and glTF; Model3DFbx.cpp: FBX).
#pragma once

#include "render/Model3D.h"

#include <QByteArray>
#include <QImage>

#include <optional>

namespace kk::render::model3d::detail {

constexpr int kMaxNodes = 20000;
constexpr qint64 kMaxPictureBytes = 512LL * 1024 * 1024; ///< decoded, all pictures together

/// A translated message of the model readers.
[[nodiscard]] QString tr(const char* text);
/// The whole file; nothing when it cannot be read or is larger than kMaxFileBytes.
[[nodiscard]] std::optional<QByteArray> readFile(const QString& path);
/// A picture from @p bytes, never larger than kMaxPictureSide, within the memory @p budget.
[[nodiscard]] QImage decodePicture(const QByteArray& bytes, qint64& budget);

/// An FBX file (its pictures from itself or from @p folder) into @p out.
void readFbx(const QByteArray& data, const QString& folder, Model& out);

} // namespace kk::render::model3d::detail
