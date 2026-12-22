#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QString>

#include <cstdio>
#include <ctime>
#include <unistd.h>

#include <QFile>

namespace kk::startuptrace {

// Opt-in start-up timing: with KK_STARTUP_TRACE=1 every mark() prints the time since the
// process started (first call) and since the previous mark to stderr. Costs one getenv otherwise.
inline bool enabled()
{
    static const bool on = qEnvironmentVariableIntValue("KK_STARTUP_TRACE") != 0;
    return on;
}

// Milliseconds the process ran before this call (from /proc/self/stat, 10 ms resolution): the
// time spent loading libraries and in static constructors before main() shows up here.
inline double sinceProcessStartMs()
{
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    return -1; // no /proc on Windows and macOS
#else
    QFile f(QStringLiteral("/proc/self/stat"));
    if (!f.open(QIODevice::ReadOnly))
        return -1;
    const QByteArray data = f.readAll();
    const QList<QByteArray> fields = data.mid(data.lastIndexOf(')') + 2).split(' ');
    if (fields.size() < 20)
        return -1;
    const double startTicks = fields.at(19).toDouble(); // field 22 of the file
    timespec now {};
    clock_gettime(CLOCK_BOOTTIME, &now);
    const double nowSeconds = double(now.tv_sec) + double(now.tv_nsec) / 1e9;
    return (nowSeconds - startTicks / double(sysconf(_SC_CLK_TCK))) * 1000.0;
#endif
}

inline void mark(const char* label)
{
    if (!enabled())
        return;
    static QElapsedTimer total;
    static qint64 previous = 0;
    if (!total.isValid()) {
        total.start();
        std::fprintf(stderr, "[startup] process had been running %.0f ms before the first mark\n",
            sinceProcessStartMs());
    }
    const qint64 now = total.nsecsElapsed();
    std::fprintf(stderr, "[startup] %8.1f ms  (+%7.1f)  %s\n", now / 1e6, (now - previous) / 1e6, label);
    previous = now;
}

} // namespace kk::startuptrace
