// SPDX-License-Identifier: GPL-3.0-or-later
// OnlineCredit — where a media pool item downloaded from a free stock service comes from, and
// under which licence (spec 295). Saved with the item; "Copy Credits" is written from it.
#pragma once

#include <QString>
#include <QStringList>

namespace kk {

struct OnlineCredit
{
    QString service; ///< provider id ("commons", "openverse", "pexels", "iconify")
    QString title;
    QString author;
    QString authorUrl;
    QString sourceUrl; ///< the page of the file at the service
    QString licenceId; ///< "cc0", "pd", "cc-by", "cc-by-nc-sa", ..., "pexels", "open"
                       ///< (a free software licence: MIT, Apache, ...), "" = unknown
    QString licence; ///< as shown ("CC BY-SA 4.0")
    QString licenceUrl;
    qint64 downloadedMs = 0; ///< ms since the epoch, UTC

    [[nodiscard]] bool isEmpty() const { return service.isEmpty(); }
    [[nodiscard]] bool commercialAllowed() const
    {
        return !licenceId.split(QLatin1Char('-')).contains(QLatin1String("nc"));
    }
    [[nodiscard]] bool changesAllowed() const
    {
        return !licenceId.split(QLatin1Char('-')).contains(QLatin1String("nd"));
    }

    friend bool operator==(const OnlineCredit&, const OnlineCredit&) = default;
};

} // namespace kk
