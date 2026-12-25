// SPDX-License-Identifier: GPL-3.0-or-later
// AscMhl — ASC Media Hash List version 2.0 (https://github.com/ascmitc/mhl, the public
// specification and its XML schemas): the "ascmhl" history folder of a media folder with one
// manifest per generation and a chain file that holds the C4 ID of every manifest. Library only
// (QtCore). Written from the specification and the schema; no code of the reference tool is used.
#pragma once

#include "media/Checksum.h"

#include <QDateTime>
#include <QList>
#include <QString>
#include <QStringList>

#include <functional>

namespace kk::mhl {

struct HashValue
{
    QString format; ///< "xxh64", "md5", "sha1", "c4"
    QString value;
    QString action; ///< "original", "verified", "failed"
};

struct Entry
{
    QString path; ///< relative to the folder, with '/'
    QString previousPath; ///< set when the file was renamed
    qint64 size = 0;
    QDateTime modified;
    QList<HashValue> hashes;
};

struct History
{
    int generations = 0;
    QList<Entry> entries; ///< of all generations, oldest first
    QStringList ignore; ///< patterns of the newest manifest
    QStringList errors; ///< a manifest missing, changed or not readable

    /// The hash each format of each file must have: the first one that did not fail.
    [[nodiscard]] QList<Entry> expected() const;
};

[[nodiscard]] bool hasHistory(const QString& folder);
[[nodiscard]] History load(const QString& folder);

/// Writes the next generation (and the chain file) under "<folder>/ascmhl".
/// @p process is "transfer", "in-place" or "flatten". With @p directoryHashes (@p entries are
/// every file of the folder) the manifest also gets the content and structure hash of the folder
/// and of each sub-folder.
bool writeGeneration(const QString& folder, const QList<Entry>& entries, const QString& process,
    QString* error, bool directoryHashes = true);

/// Whether @p relative is left out of a history (the ascmhl folder itself, .DS_Store, patterns).
[[nodiscard]] bool isIgnored(const QString& relative, const QStringList& patterns);

struct Report
{
    bool ok = false;
    bool cancelled = false;
    int generations = 0;
    int checked = 0; ///< files whose checksum was compared and is right
    QStringList failures; ///< changed or missing files, broken manifests
    QStringList newFiles; ///< on disk but in no manifest (they do not fail the check)
};

/// Bytes handled and bytes planned; return false to cancel.
using Progress = std::function<bool(qint64 done, qint64 total)>;

/// Reads every file again and compares it with the history of @p folder (and with the histories
/// of its sub-folders). Writes nothing.
[[nodiscard]] Report verify(const QString& folder, const Progress& progress = {});

} // namespace kk::mhl
