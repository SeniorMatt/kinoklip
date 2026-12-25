// SPDX-License-Identifier: GPL-3.0-or-later
// Shared by the speed measurements of spec 379 (they run only with KK_PERF=1).
#pragma once

#include <QDir>
#include <QFile>
#include <QHash>
#include <QProcess>
#include <QString>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

namespace kk::perf {

inline QByteArray cpuName()
{
    QFile f(QStringLiteral("/proc/cpuinfo"));
    if (f.open(QIODevice::ReadOnly)) {
        for (const QByteArray& line : f.readAll().split('\n')) {
            if (line.startsWith("model name"))
                return line.mid(line.indexOf(':') + 2);
        }
    }
    return "unknown processor";
}

/// CPU milliseconds used so far by each thread of this process, keyed "name/id" (Linux only).
inline QHash<QString, double> threadCpuMs()
{
    QHash<QString, double> out;
#ifdef Q_OS_LINUX
    const double tickMs = 1000.0 / double(sysconf(_SC_CLK_TCK));
    for (const QString& id :
        QDir(QStringLiteral("/proc/self/task")).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        QFile f(QStringLiteral("/proc/self/task/%1/stat").arg(id));
        if (!f.open(QIODevice::ReadOnly))
            continue;
        const QByteArray stat = f.readAll();
        const int open = stat.indexOf('('), close = stat.lastIndexOf(')');
        const QList<QByteArray> fields = stat.mid(close + 2).split(' ');
        if (fields.size() > 12)
            out.insert(QString::fromUtf8(stat.mid(open + 1, close - open - 1)) + u'/' + id,
                (fields[11].toDouble() + fields[12].toDouble()) * tickMs);
    }
#endif
    return out;
}

/// A test picture video made by the ffmpeg command line tool.
inline bool makeClip(const QString& path, const QString& size, int seconds, const QString& codec)
{
    QProcess ffmpeg;
    ffmpeg.setProcessChannelMode(QProcess::ForwardedChannels);
    ffmpeg.start(QStringLiteral("ffmpeg"),
        {"-hide_banner", "-loglevel", "error", "-nostdin", "-y", "-f", "lavfi", "-i",
            QStringLiteral("testsrc2=s=%1:r=30:d=%2").arg(size).arg(seconds), "-f", "lavfi", "-i",
            QStringLiteral("sine=d=%1").arg(seconds), "-c:v", codec, "-preset",
            codec.startsWith(QLatin1String("lib")) ? "ultrafast" : "p4", "-g", "60", "-pix_fmt",
            "yuv420p", "-c:a", "aac", path});
    return ffmpeg.waitForFinished(1800000) && ffmpeg.exitCode() == 0;
}

} // namespace kk::perf
