// SPDX-License-Identifier: GPL-3.0-or-later
// Issue #95: the crash guard recognises OpenGL driver DLLs by base name, any case.
#include "app/GpuCrashGuard.h"

#include <QTest>

class TestGpuCrashGuard : public QObject
{
    Q_OBJECT
private slots:
    void recognisesDriverModules()
    {
        using kk::gpuguard::isGlDriverModule;
        QVERIFY(isGlDriverModule(L"C:\\Windows\\System32\\DriverStore\\FileRepository\\amdogl.inf_amd64_a9fdc21006848aee\\atio6axx.dll"));
        QVERIFY(isGlDriverModule(L"ATIO6AXX.DLL"));
        QVERIFY(isGlDriverModule(L"C:/x/ig9icd64.dll"));
        QVERIFY(isGlDriverModule(L"nvoglv64.dll"));
        QVERIFY(!isGlDriverModule(L"C:\\Users\\a\\kinoklip.exe"));
        QVERIFY(!isGlDriverModule(L"atio6axx.dll.bak"));
        QVERIFY(!isGlDriverModule(L""));
        QVERIFY(!isGlDriverModule(nullptr));
    }
};

QTEST_GUILESS_MAIN(TestGpuCrashGuard)
#include "test_gpucrashguard.moc"
