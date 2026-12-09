// SPDX-License-Identifier: GPL-3.0-or-later
// LayoutPresetFile — a layout preset (Workspace > Layout Presets) as a file, to share it or move
// it to another computer. No widgets: MainWindow reads and writes the settings group and uses
// this for the file. The file is JSON with the suffix .kklayout: a format number, the preset's
// name and its values by key (the window state and geometry as base64, numbers, flags, texts,
// lists). It is untrusted input on import: keys and values are checked and anything else is
// refused.
#pragma once

#include <QByteArray>
#include <QString>
#include <QVariantMap>

#include <optional>

namespace kk::layoutpreset {

inline constexpr char kFileSuffix[] = "kklayout";
inline constexpr int kFormatNumber = 1; ///< a file with a higher number is refused
inline constexpr qint64 kMaxFileBytes = 4 * 1024 * 1024;
inline constexpr int kMaxKeys = 2000;

/// A layout preset: its name and the values saved with it, by key relative to the preset's
/// settings group ("state", "geometry", "page_edit/splitter", ...). The name is not a value.
struct Preset
{
    QString name;
    QVariantMap values;
};

/// The file contents of @p preset (indented JSON).
[[nodiscard]] QByteArray toFile(const Preset& preset);
/// Reads and checks file contents. Nothing with @p error set (when given) when the file is not a
/// layout preset, is from a newer version or holds a key or value this application does not
/// store.
[[nodiscard]] std::optional<Preset> fromFile(const QByteArray& data, QString* error = nullptr);

} // namespace kk::layoutpreset
