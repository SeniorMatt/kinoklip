// SPDX-License-Identifier: GPL-3.0-or-later
// Free stock media (spec 295): what a search result is, its licence, and the credit text.
#pragma once

#include "core/OnlineCredit.h"

#include <QByteArray>
#include <QDateTime>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>

namespace kk::online {

enum class Kind { Video, Photo, Audio, Vector }; ///< the panel's tabs, in order; Vector = SVG

/// One file a service offers. Every text is plain (no markup) and every URL already passed the
/// provider's allow-list (or is empty).
struct Result
{
    QString provider; ///< "commons", "openverse", "pexels", "iconify"
    Kind kind = Kind::Photo;
    QString id;
    QString title;
    QString author;
    QUrl authorUrl;
    QUrl sourceUrl; ///< the page about the file (opened in the browser only)
    QString licenceId; ///< see OnlineCredit::licenceId
    QString licence;
    QUrl licenceUrl;
    QUrl thumbUrl;
    QUrl previewUrl; ///< a small rendition for the preview; empty = none
    QUrl downloadUrl;
    QString extension; ///< without the dot, from the allow-list of media extensions
    qint64 sizeBytes = 0; ///< exact size the service states; 0 = not stated
    qint64 durationMs = 0;
    int width = 0;
    int height = 0;

    [[nodiscard]] OnlineCredit credit(const QDateTime& when) const;
    /// Drag payload; fromJson() checks everything again (the data may come from anywhere).
    [[nodiscard]] QByteArray toJson() const;
    [[nodiscard]] static bool fromJson(const QByteArray& json, Result* out);
};

/// Lower-case licence id from what a service says ("CC-BY-SA-4.0", "by-nc", "PDM", ...).
[[nodiscard]] QString licenceIdFrom(const QString& text);

/// Markup, control characters and excess length removed (server text shown in the UI).
[[nodiscard]] QString plainText(const QString& text, int maxLength = 200);

/// The attribution line for one item, in the form its licence asks for.
[[nodiscard]] QString creditLine(const OnlineCredit& credit);
/// The lines for several items (duplicates once), with the note CC licences ask for when the
/// work was edited. Empty for an empty list.
[[nodiscard]] QString creditsText(const QVector<OnlineCredit>& credits);
/// Sentences about licences that forbid commercial use or changes; empty = nothing to warn of.
[[nodiscard]] QStringList licenceWarnings(const OnlineCredit& credit);

/// A file name built from @p title that is safe on every system. Nothing of a server's path is
/// used; @p uniqueKey (the download address) keeps different files apart.
[[nodiscard]] QString safeFileName(
    const QString& title, const QString& provider, const QString& uniqueKey, const QString& extension);
/// @p candidate if it is a media extension Kinoklip accepts for downloads, else empty.
[[nodiscard]] QString mediaExtension(const QString& candidate);

} // namespace kk::online
