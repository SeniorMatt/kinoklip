// SPDX-License-Identifier: GPL-3.0-or-later
// FilmLooks — Kinoklip's film emulation looks. Each one is a small recipe of the things that
// give a film stock and its print their character (dye crosstalk, an S-shaped tone curve per
// channel, print black and white, saturation, tinted shadows and highlights) evaluated into a
// 3D table, so nothing is downloaded and nothing is measured from a maker's product.
//
// A look is named like a file, ":/filmlooks/<id>.cube" (path()), so a grade node's LUT and the
// Film Look effect use it like any other LUT; render::loadCubeLut() builds the table.
#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

namespace kk::filmlooks {

/// Points per axis of the tables.
inline constexpr int kSize = 33;

/// The looks in the order the lists show them.
[[nodiscard]] QStringList ids();
/// The translated name of look @p id (empty: unknown).
[[nodiscard]] QString name(const QString& id);
/// The LUT path of look @p id.
[[nodiscard]] QString path(const QString& id);
/// The look of @p path, or empty when it is not the path of a known look.
[[nodiscard]] QString idOfPath(const QString& path);
/// True for any path in the looks' folder (also a look this version does not know).
[[nodiscard]] bool isLookPath(const QString& path);
/// What the interface calls the LUT @p path: the look's name, else the file name.
[[nodiscard]] QString lutName(const QString& path);
/// The table of look @p id: kSize³ rows of r, g, b, red changing fastest (empty: unknown).
[[nodiscard]] QVector<float> table(const QString& id);

} // namespace kk::filmlooks
