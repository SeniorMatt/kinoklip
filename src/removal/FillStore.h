// SPDX-License-Identifier: GPL-3.0-or-later
// FillStore — the fill pictures of Object Removal's AI fill (spec 354): per fill id one picture
// per source frame (ARGB, alpha = where to put it), as PNG files in a cache folder, with a small
// memory cache. The effect asks by the clip's source time. Thread-safe.
#pragma once

#include <QImage>
#include <QString>

#include <cstdint>
#include <memory>

namespace kk::removal {

using FillPtr = std::shared_ptr<const QImage>;

class FillStore
{
public:
    static FillStore& instance();

    /// Folder of the pictures (`<root>/<id>/<ms>.png`); the app's cache folder unless set.
    void setRoot(const QString& root);
    void put(quint64 id, int64_t ms, const QImage& fill);
    /// The picture made for the source time @p ms (the nearest within 25 ms), or null.
    [[nodiscard]] FillPtr get(quint64 id, int64_t ms);
    /// How many frames of @p id have a picture.
    [[nodiscard]] int count(quint64 id);
    void remove(quint64 id);
    /// Bumped on every put / remove: cached renders are redrawn.
    [[nodiscard]] quint64 generation() const;

private:
    FillStore();
    struct Impl;
    std::shared_ptr<Impl> d;
};

} // namespace kk::removal
