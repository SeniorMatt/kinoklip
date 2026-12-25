// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/CloneTool.h"

#include "media/AscMhl.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSaveFile>

#include <algorithm>
#include <memory>
#include <vector>

namespace kk::clone {

namespace {

constexpr qint64 kBlock = 4 * 1024 * 1024;

/// Job messages stay English: they are a technical report (checksums, paths), like log lines.
QString msg(const char* text)
{
    return QString::fromUtf8(text);
}

struct Item
{
    QString sourcePath;
    QString relative; ///< including the name of the source folder
    qint64 size = 0;
    QDateTime modified;
};

/// All regular files of the sources; @p roots receives, per source, the name of its top entry.
QList<Item> collect(const QStringList& sources, QStringList* roots, QString* error)
{
    QList<Item> items;
    for (const QString& source : sources) {
        const QFileInfo info(source);
        if (!info.exists()) {
            if (error)
                *error = msg("%1 does not exist").arg(source);
            return {};
        }
        if (roots)
            roots->append(info.fileName());
        if (info.isFile()) {
            items.append(
                {info.absoluteFilePath(), info.fileName(), info.size(), info.lastModified()});
            continue;
        }
        const QDir base(info.absoluteFilePath());
        QDirIterator it(base.absolutePath(), QDir::Files | QDir::Hidden | QDir::NoSymLinks,
            QDirIterator::Subdirectories);
        QList<Item> found;
        while (it.hasNext()) {
            it.next();
            const QFileInfo f = it.fileInfo();
            found.append({f.absoluteFilePath(),
                info.fileName() + QLatin1Char('/') + base.relativeFilePath(f.absoluteFilePath()),
                f.size(), f.lastModified()});
        }
        std::sort(found.begin(), found.end(),
            [](const Item& a, const Item& b) { return a.relative < b.relative; });
        items += found;
    }
    return items;
}

} // namespace

QList<FileResult> plan(const Job& job, QString* error)
{
    QList<FileResult> out;
    for (const Item& item : collect(job.sources, nullptr, error))
        out.append({item.relative, item.size, {}, {}});
    return out;
}

Result run(const Job& job, const Progress& progress)
{
    Result result;
    if (job.sources.isEmpty()) {
        result.error = msg("Add a source folder or file.");
        return result;
    }
    if (job.destinations.isEmpty()) {
        result.error = msg("Add a destination folder.");
        return result;
    }
    QString error;
    QStringList roots;
    const QList<Item> items = collect(job.sources, &roots, &error);
    if (!error.isEmpty()) {
        result.error = error;
        return result;
    }
    if (job.mhl && !usableInMhl(job.checksum)) {
        result.error = msg("ASC MHL needs xxHash64, MD5, SHA-1 or C4.");
        return result;
    }
    const bool verify = job.verify || job.mhl;
    qint64 sourceBytes = 0;
    for (const Item& i : items)
        sourceBytes += i.size;
    const qint64 copies = job.destinations.size();
    // Planned work: one read of the source + a write per destination + a read-back per copy.
    const qint64 total = sourceBytes * (1 + copies + (verify ? copies : 0));
    qint64 done = 0;
    auto report = [&](qint64 n) {
        done += n;
        if (progress && !progress(done, total))
            result.cancelled = true;
        return !result.cancelled;
    };
    for (const QString& d : job.destinations) {
        if (!QDir().mkpath(d)) {
            result.error = msg("Cannot create %1").arg(d);
            return result;
        }
    }

    // ASC MHL histories the source folders already carry: every file must still match them.
    QHash<QString, mhl::Entry> known; // by "<root>/<path>"
    if (job.mhl) {
        for (int s = 0; s < roots.size(); ++s) {
            if (!QFileInfo(job.sources.at(s)).isDir() || !mhl::hasHistory(job.sources.at(s)))
                continue;
            const mhl::History history = mhl::load(job.sources.at(s));
            for (const QString& e : history.errors)
                result.failures << QStringLiteral("%1/ascmhl: %2").arg(roots.at(s), e);
            for (const mhl::Entry& e : history.expected()) {
                const QString path = roots.at(s) + QLatin1Char('/') + e.path;
                known.insert(path, e);
                if (!QFileInfo(job.sources.at(s) + QLatin1Char('/') + e.path).isFile())
                    result.failures
                        << msg("%1: in the ASC MHL history but not on the source").arg(path);
            }
        }
    }
    // What each destination's manifest will say, by destination and source.
    QHash<QString, QList<mhl::Entry>> manifests;
    auto manifestKey = [](const QString& destination, const QString& root) {
        return QString(destination + QLatin1Char('\n') + root);
    };

    struct Target
    {
        QString destination;
        QString path;
        std::unique_ptr<QSaveFile> file;
    };
    QByteArray buf(int(kBlock), Qt::Uninitialized);
    for (const Item& item : items) {
        FileResult fr;
        fr.relative = item.relative;
        fr.size = item.size;
        QFile in(item.sourcePath);
        if (!in.open(QIODevice::ReadOnly)) {
            fr.failures << msg("source: cannot read %1").arg(item.sourcePath);
            for (const QString& f : std::as_const(fr.failures))
                result.failures << QStringLiteral("%1: %2").arg(item.relative, f);
            result.results.append(fr);
            continue;
        }
        // Targets that can take the file: a file that is already there is never overwritten.
        std::vector<Target> targets;
        for (const QString& d : job.destinations) {
            const QString path = QDir(d).filePath(item.relative);
            if (QFileInfo::exists(path)) {
                fr.failures << msg("%1: already exists").arg(d);
                continue;
            }
            QDir().mkpath(QFileInfo(path).absolutePath());
            auto file = std::make_unique<QSaveFile>(path);
            file->setDirectWriteFallback(false);
            if (!file->open(QIODevice::WriteOnly)) {
                fr.failures << msg("%1: cannot write (%2)").arg(d, file->errorString());
                continue;
            }
            targets.push_back({d, path, std::move(file)});
        }
        // The chosen checksum, then those of the history that are of another type.
        QList<Checksum> types {job.checksum};
        QList<mhl::HashValue> wanted = known.value(item.relative).hashes;
        wanted.removeIf([&types](const mhl::HashValue& h) {
            Checksum type {};
            if (!parseChecksum(h.format, type))
                return true;
            if (!types.contains(type))
                types << type;
            return false;
        });
        std::vector<Hasher> hashers;
        for (Checksum type : std::as_const(types))
            hashers.emplace_back(type);
        bool readOk = true;
        for (;;) {
            const qint64 n = in.read(buf.data(), buf.size());
            if (n < 0) {
                readOk = false;
                break;
            }
            if (n == 0)
                break;
            for (Hasher& h : hashers)
                h.add(buf.constData(), n);
            for (auto it = targets.begin(); it != targets.end();) {
                if (it->file->write(buf.constData(), n) != n) {
                    fr.failures << msg("%1: write failed (%2)")
                                       .arg(it->destination, it->file->errorString());
                    it->file->cancelWriting();
                    it = targets.erase(it);
                } else {
                    ++it;
                }
            }
            if (!report(n * (1 + qint64(targets.size())))) {
                for (Target& t : targets)
                    t.file->cancelWriting();
                return result;
            }
        }
        if (!readOk) {
            for (Target& t : targets)
                t.file->cancelWriting();
            fr.failures << msg("source: read error in %1").arg(item.sourcePath);
            for (const QString& f : std::as_const(fr.failures))
                result.failures << QStringLiteral("%1: %2").arg(item.relative, f);
            result.results.append(fr);
            continue;
        }
        QStringList sums;
        for (const Hasher& h : hashers)
            sums << h.text();
        fr.checksum = sums.first();
        bool matchesHistory = true;
        for (const mhl::HashValue& h : std::as_const(wanted)) {
            Checksum type {};
            (void)parseChecksum(h.format, type);
            matchesHistory
                &= sums.at(types.indexOf(type)).compare(h.value, Qt::CaseInsensitive) == 0;
        }
        if (!matchesHistory)
            fr.failures << msg("source: differs from its ASC MHL history");
        // Commit (the rename of the finished file), keep the time of the source, read back.
        for (Target& t : targets) {
            if (!t.file->commit()) {
                fr.failures
                    << msg("%1: cannot finish (%2)").arg(t.destination, t.file->errorString());
                continue;
            }
            QFile copy(t.path);
            if (copy.open(QIODevice::ReadWrite)) {
                copy.setFileTime(item.modified, QFileDevice::FileModificationTime);
                copy.close();
            }
            if (!verify)
                continue;
            const QStringList again
                = fileChecksums(t.path, types, [&report](qint64 n) { return report(n); });
            if (result.cancelled)
                return result;
            const bool same = again == sums;
            if (same)
                ++result.verified;
            else
                fr.failures << msg("%1: checksum differs after copying").arg(t.destination);
            // ASC MHL covers source folders (a history belongs to a folder).
            const QString root = item.relative.section(QLatin1Char('/'), 0, 0);
            const QString inside = item.relative.section(QLatin1Char('/'), 1);
            if (!job.mhl || inside.isEmpty() || again.isEmpty() || mhl::isIgnored(inside, {}))
                continue;
            mhl::Entry entry;
            entry.path = inside;
            entry.size = item.size;
            entry.modified = item.modified;
            const QString action = !same || !matchesHistory ? QStringLiteral("failed")
                : wanted.isEmpty()                          ? QStringLiteral("original")
                                                            : QStringLiteral("verified");
            for (int i = 0; i < types.size(); ++i)
                entry.hashes.append({checksumSuffix(types.at(i)), again.at(i), action});
            manifests[manifestKey(t.destination, root)].append(entry);
        }
        for (const QString& f : std::as_const(fr.failures))
            result.failures << QStringLiteral("%1: %2").arg(item.relative, f);
        ++result.files;
        result.bytes += item.size;
        result.results.append(fr);
    }

    if (job.mhl) {
        for (int s = 0; s < roots.size(); ++s) {
            const QString root = roots.at(s);
            if (!QFileInfo(job.sources.at(s)).isDir())
                continue;
            for (const QString& d : job.destinations) {
                const auto entries = manifests.constFind(manifestKey(d, root));
                if (entries == manifests.constEnd())
                    continue;
                QString problem;
                // Folder hashes only when the manifest has every file of the folder.
                if (!mhl::writeGeneration(QDir(d).filePath(root), entries.value(),
                        QStringLiteral("transfer"), &problem, result.failures.isEmpty()))
                    result.failures << QStringLiteral("%1/ascmhl: %2").arg(root, problem);
            }
        }
    }

    // The checksum list of each source next to its copy: "<hash>  <path inside the source>".
    // With ASC MHL, only files (which have no history of their own) get one.
    if (job.writeList && !result.cancelled) {
        for (int s = 0; s < roots.size(); ++s) {
            const QString root = roots.at(s);
            QByteArray list;
            for (const FileResult& fr : std::as_const(result.results)) {
                if (fr.checksum.isEmpty()
                    || !(fr.relative == root || fr.relative.startsWith(root + QLatin1Char('/'))))
                    continue;
                const QString inside
                    = fr.relative == root ? root : fr.relative.mid(root.size() + 1);
                list += fr.checksum.toUtf8() + "  " + inside.toUtf8() + '\n';
            }
            if (list.isEmpty())
                continue;
            const bool isFolder = QFileInfo(job.sources.at(s)).isDir();
            if (isFolder && job.mhl)
                continue;
            for (const QString& d : job.destinations) {
                const QString dir = isFolder ? QDir(d).filePath(root) : d;
                QFile f(QDir(dir).filePath(root + QLatin1Char('.') + checksumSuffix(job.checksum)));
                if (!f.exists() && f.open(QIODevice::WriteOnly))
                    f.write(list);
            }
        }
    }
    result.ok = result.failures.isEmpty() && result.error.isEmpty();
    return result;
}

} // namespace kk::clone
