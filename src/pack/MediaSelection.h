// SPDX-License-Identifier: GPL-3.0-or-later
// MediaSelection — which media of a project document are needed, and which part of them: "only
// media used in timelines" and "trim used media, keep N frame handles" of the project archive,
// single-file projects and Media Management. Works on the saved project document, so the open
// project is never touched; trimmed files are written into a staging folder, never over an
// original.
#pragma once

#include "pack/Container.h"

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

namespace kk::pack {

struct SelectionOptions
{
    bool usedOnly = false; ///< leave out media no timeline uses
    bool trim = false; ///< cut the used media down to the used part (never recodes)
    int handleFrames = 24; ///< frames kept before and after every use when trimming
    /// Bins linked to a folder that lose items become ordinary bins (else the folder would
    /// bring them back). False when the caller moves the link to a folder without them.
    bool unlinkBins = true;
    /// Only what these timelines (uids, with everything nested in them) use; empty = all.
    QVector<quint64> timelines;
    /// Only these media pool items (timeline items: what is inside them); empty = all.
    QSet<QString> items;
    /// The used parts still come from every timeline (the originals are being replaced, so
    /// clips outside the chosen timelines must keep their pictures).
    bool rangesFromAll = false;

    [[nodiscard]] bool changesNothing() const
    {
        return !usedOnly && !trim && timelines.isEmpty() && items.isEmpty();
    }
};

/// How one media pool file item is used.
struct ItemUse
{
    bool used = false; ///< a clip (or a composition) of the walked timelines shows it
    int64_t fromUs = 0; ///< first source time needed, handles included
    int64_t toUs = 0; ///< last source time needed, handles included
    QString wholeReason; ///< set: the file cannot be trimmed, and why
};

struct Selection
{
    QHash<QString, ItemUse> uses; ///< by media pool item id (file items)
    QSet<QString> inScope; ///< file items the chosen timelines / items are about
};

/// Where a trimmed file lies in its original.
struct MediaCut
{
    int64_t offsetUs = 0; ///< original time that is time 0 of the new file
    int64_t durationUs = 0; ///< length of the new file
};

/// Moves the in points of the media clips of the items in @p cuts (by media pool item id) in
/// the project document @p root, so the same pictures stay at the same timeline places.
void applyCuts(QJsonObject& root, const QHash<QString, MediaCut>& cuts);

/// What the project document @p root uses (read-only).
[[nodiscard]] Selection analyzeSelection(const QJsonObject& root, const SelectionOptions& options);

struct PreparedMedia
{
    Status status = Status::Failed;
    QString error;
    /// The document to store: removed items are gone, trimmed items point at the files in the
    /// staging folder, and their clips' in points are moved to match.
    QByteArray json;
    int removed = 0; ///< media pool items left out
    int trimmed = 0; ///< files cut
    QStringList notes; ///< files copied whole although trimming was asked for, with the reason
};

/// Applies @p options to the project document @p projectJson (relative paths against
/// @p baseDir). Trimmed files go below @p stagingDir, which the caller creates on the target's
/// volume and removes afterwards. @p progress counts the bytes of the files read.
PreparedMedia prepareMedia(const QByteArray& projectJson, const QString& baseDir,
    const SelectionOptions& options, const QString& stagingDir, const Progress& progress = {});

} // namespace kk::pack
