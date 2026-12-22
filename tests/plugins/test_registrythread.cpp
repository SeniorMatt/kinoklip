// SPDX-License-Identifier: GPL-3.0-or-later
// The plugin registries answer their background scans through queued calls, so they must live in
// the main thread however they are first reached (docs/behavior-spec.md section 248, GitHub issue
// 36): the renderer thread asks for them before the window's first paint has started the scan.
// This test is its own program: the registries are singletons, and the first caller is a worker.
#include "plugins/AudioPluginRegistry.h"
#include "plugins/OfxRegistry.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

using namespace kk::plugins;

class TestRegistryThread : public QObject
{
    Q_OBJECT
private slots:
    void firstReachedFromAWorkerThread()
    {
        // what the render thread does: the first caller of the singletons is not the main thread
        QThread* worker = QThread::create([] {
            (void)OfxRegistry::instance().generation();
            (void)AudioPluginRegistry::instance();
        });
        worker->start();
        QVERIFY(worker->wait(10000));
        delete worker;

        QCOMPARE(OfxRegistry::instance().thread(), QCoreApplication::instance()->thread());
        QCOMPARE(AudioPluginRegistry::instance().thread(), QCoreApplication::instance()->thread());
    }

    void backgroundScanFinishesInTheMainThread()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
#ifdef Q_OS_WIN
        const QString bundle = dir.filePath(QStringLiteral("plugins/a.ofx.bundle/Contents/Win64"));
#elif defined(Q_OS_MACOS)
        const QString bundle = dir.filePath(QStringLiteral("plugins/a.ofx.bundle/Contents/MacOS"));
#elif defined(Q_PROCESSOR_ARM_64)
        const QString bundle = dir.filePath(QStringLiteral("plugins/a.ofx.bundle/Contents/Linux-arm-64"));
#else
        const QString bundle = dir.filePath(QStringLiteral("plugins/a.ofx.bundle/Contents/Linux-x86-64"));
#endif
        QVERIFY(QDir().mkpath(bundle));
        QFile binary(bundle + QStringLiteral("/a.ofx"));
        QVERIFY(binary.open(QIODevice::WriteOnly));
        binary.write("not a plugin");
        binary.close();

        OfxRegistry& reg = OfxRegistry::instance();
        reg.setSearchDirs({dir.filePath(QStringLiteral("plugins"))});
        reg.setCacheFile(dir.filePath(QStringLiteral("cache.json")));
#ifdef Q_OS_WIN
        reg.setProbeProgram(QStringLiteral("hostname.exe")); // starts, writes nothing useful: a failed probe
#elif defined(Q_OS_MACOS)
        reg.setProbeProgram(QStringLiteral("/usr/bin/true")); // starts, writes nothing: a failed probe
#else
        reg.setProbeProgram(QStringLiteral("/bin/true")); // starts, writes nothing: a failed probe
#endif
        QSignalSpy finished(&reg, &OfxRegistry::scanFinished);
        reg.reloadAsync(false);
        // The finishing call is queued to the registry's thread: it only arrives if that is this one.
        QVERIFY(finished.wait(10000));
        QVERIFY(!reg.isScanning());
    }
};

QTEST_MAIN(TestRegistryThread)
#include "test_registrythread.moc"
