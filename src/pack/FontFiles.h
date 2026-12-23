// SPDX-License-Identifier: GPL-3.0-or-later
// FontFiles — the font files behind the font families a project uses, so a single-file project can
// carry them (spec 360). Qt does not tell which file a family comes from, so the font folders are
// searched and the names, weights and embedding permission are read from the files (OpenType "name"
// and "OS/2" tables). Thread-safe: Pack runs on a worker thread.
#pragma once

#include <QByteArray>
#include <QDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

namespace kk::pack::fontfiles {

/// One face in a font file (a .ttc holds several).
struct Face
{
    QStringList families; ///< every family name the file gives it (all languages)
    int weight = 400; ///< 100 .. 900
    int width = 5; ///< 1 .. 9, 5 = normal
    bool italic = false;
    bool variable = false; ///< one file for every weight
    bool storable = true; ///< its licence bits allow keeping it in a document that is edited
};

/// True for the names of font files (.ttf, .otf, .ttc, .otc).
[[nodiscard]] bool isFontFile(const QString& name);
/// The faces in @p path; empty when it is not a readable OpenType / TrueType file.
[[nodiscard]] QVector<Face> readFaces(const QString& path);

/// The font files of @p family: regular, bold, italic and bold italic, as far as they exist.
struct Found
{
    QStringList files;
    bool restricted = false; ///< there are files, but their licence forbids storing them
};
[[nodiscard]] Found find(const QString& family);

/// Keeps the bytes of a font that came with a project until Kinoklip closes, and lets find() see
/// it: clips pasted into another project then take their font along.
void keepForSession(const QString& fileName, const QByteArray& bytes);

/// The font families named anywhere in a project document, sorted.
[[nodiscard]] QStringList usedFamilies(const QJsonObject& document);

/// @p document with its "fonts" list brought up to date: one {"family", "path"} per font file,
/// with "as" = the real family behind "Sans Serif", "Serif" or "Monospace", which every computer
/// maps to another font. Records of @p known and of the document itself whose file is still there
/// are kept, families no longer used go. Relative paths count from @p baseDir. @p restricted
/// receives the families that may not be stored.
[[nodiscard]] QJsonObject withFonts(const QJsonObject& document, const QJsonArray& known,
    const QDir& baseDir, QStringList* restricted = nullptr);

} // namespace kk::pack::fontfiles
