// SPDX-License-Identifier: GPL-3.0-or-later
#include "removal/FillStore.h"

#include <QDir>
#include <QStandardPaths>

#include <cstdlib>
#include <map>
#include <mutex>
#include <set>

namespace kk::removal {

namespace {
constexpr size_t kKept = 8; ///< pictures held in memory
constexpr int64_t kNear = 25; ///< ms
} // namespace

struct FillStore::Impl
{
    std::mutex mutex;
    QString root;
    std::map<quint64, std::set<int64_t>> index; ///< frames on disk, listed once per id
    std::map<std::pair<quint64, int64_t>, FillPtr> memory;
    quint64 generation = 1;

    QString folder(quint64 id) const
    {
        return root + u'/' + QString::number(id);
    }

    std::set<int64_t>& frames(quint64 id)
    {
        auto it = index.find(id);
        if (it == index.end()) {
            std::set<int64_t> found;
            for (const QString& name :
                QDir(folder(id)).entryList({QStringLiteral("*.png")}, QDir::Files))
                found.insert(name.chopped(4).toLongLong());
            it = index.emplace(id, std::move(found)).first;
        }
        return it->second;
    }
};

FillStore::FillStore()
    : d(std::make_shared<Impl>())
{
    d->root = QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
        + QStringLiteral("/ObjectRemoval");
}

FillStore& FillStore::instance()
{
    static FillStore store;
    return store;
}

void FillStore::setRoot(const QString& root)
{
    std::lock_guard<std::mutex> lock(d->mutex);
    d->root = root;
    d->index.clear();
    d->memory.clear();
    ++d->generation;
}

void FillStore::put(quint64 id, int64_t ms, const QImage& fill)
{
    std::lock_guard<std::mutex> lock(d->mutex);
    QDir().mkpath(d->folder(id));
    if (!fill.save(d->folder(id) + u'/' + QString::number(ms) + QStringLiteral(".png")))
        return;
    d->frames(id).insert(ms);
    d->memory.erase({id, ms});
    ++d->generation;
}

FillPtr FillStore::get(quint64 id, int64_t ms)
{
    std::lock_guard<std::mutex> lock(d->mutex);
    const std::set<int64_t>& frames = d->frames(id);
    auto it = frames.lower_bound(ms - kNear);
    int64_t best = -1;
    for (; it != frames.end() && *it <= ms + kNear; ++it)
        if (best < 0 || std::llabs(*it - ms) < std::llabs(best - ms))
            best = *it;
    if (best < 0)
        return {};
    if (auto held = d->memory.find({id, best}); held != d->memory.end())
        return held->second;
    QImage image(d->folder(id) + u'/' + QString::number(best) + QStringLiteral(".png"));
    if (image.isNull())
        return {};
    if (d->memory.size() >= kKept)
        d->memory.erase(d->memory.begin());
    auto picture = std::make_shared<const QImage>(image.convertToFormat(QImage::Format_ARGB32));
    d->memory[{id, best}] = picture;
    return picture;
}

int FillStore::count(quint64 id)
{
    std::lock_guard<std::mutex> lock(d->mutex);
    return int(d->frames(id).size());
}

void FillStore::remove(quint64 id)
{
    std::lock_guard<std::mutex> lock(d->mutex);
    if (id == 0)
        return;
    QDir(d->folder(id)).removeRecursively();
    d->index.erase(id);
    d->memory.clear();
    ++d->generation;
}

quint64 FillStore::generation() const
{
    std::lock_guard<std::mutex> lock(d->mutex);
    return d->generation;
}

} // namespace kk::removal
