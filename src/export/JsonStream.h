// SPDX-License-Identifier: GPL-3.0-or-later
// JsonStream — reads a JSON file too large for QJsonDocument (which holds at most about 128 MB
// of its binary form) in pieces. Only what an importer uses is kept: of every "metadata"
// object only its "kinoklip" member, plus "_": true when there was something else, so the
// memory needed stays near the size of the timeline and not of the file.
#pragma once

#include <QJsonValue>
#include <QString>

class QIODevice;

namespace kk {

/// The pruned document of @p device in @p out, read @p chunk bytes at a time. False with
/// @p error set on malformed JSON: it says whether the file stops too early or has a character
/// that does not belong there, and at which byte (counted from 0).
[[nodiscard]] bool readPrunedJson(
    QIODevice& device, QJsonValue* out, QString* error, qsizetype chunk = 1 << 20);

} // namespace kk
