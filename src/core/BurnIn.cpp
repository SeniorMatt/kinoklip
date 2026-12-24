// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/BurnIn.h"

#include <QJsonArray>

#include <algorithm>

namespace kk {

QJsonObject burnInToJson(const BurnInSettings& s)
{
    const BurnInSettings def;
    QJsonObject o;
    if (s.items != def.items) {
        QJsonArray items;
        for (const BurnInField& f : s.items)
            items.append(QJsonArray {f.on, f.place});
        o[QLatin1String("items")] = items;
    }
    if (!s.text.isEmpty())
        o[QLatin1String("text")] = s.text;
    if (!s.logoPath.isEmpty())
        o[QLatin1String("logo")] = s.logoPath;
    if (s.size != def.size)
        o[QLatin1String("size")] = s.size;
    if (s.logoSize != def.logoSize)
        o[QLatin1String("logoSize")] = s.logoSize;
    if (s.opacity != def.opacity)
        o[QLatin1String("opacity")] = s.opacity;
    if (s.background != def.background)
        o[QLatin1String("background")] = s.background;
    if (s.inStills)
        o[QLatin1String("inStills")] = true;
    return o;
}

BurnInSettings burnInFromJson(const QJsonObject& o)
{
    BurnInSettings s;
    const QJsonArray items = o.value(QLatin1String("items")).toArray();
    for (int i = 0; i < std::min(int(items.size()), kBurnInItems); ++i) {
        const QJsonArray f = items.at(i).toArray();
        s.items[size_t(i)].on = f.at(0).toBool();
        s.items[size_t(i)].place
            = std::clamp(f.at(1).toInt(s.items[size_t(i)].place), 0, kBurnInPlaces - 1);
    }
    s.text = o.value(QLatin1String("text")).toString();
    s.logoPath = o.value(QLatin1String("logo")).toString();
    s.size = std::clamp(o.value(QLatin1String("size")).toDouble(s.size), 1.0, 20.0);
    s.logoSize = std::clamp(o.value(QLatin1String("logoSize")).toDouble(s.logoSize), 1.0, 100.0);
    s.opacity = std::clamp(o.value(QLatin1String("opacity")).toDouble(s.opacity), 0.0, 1.0);
    s.background
        = std::clamp(o.value(QLatin1String("background")).toDouble(s.background), 0.0, 1.0);
    s.inStills = o.value(QLatin1String("inStills")).toBool();
    return s;
}

} // namespace kk
