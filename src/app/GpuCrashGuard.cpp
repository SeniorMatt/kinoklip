// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/GpuCrashGuard.h"

#include <QCoreApplication>
#include <QFile>
#include <QMessageBox>
#include <QPushButton>
#include <QString>

#include <cwchar>
#include <cwctype>
#include <string>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace kk::gpuguard {

namespace {

// OpenGL ICD driver DLLs (AMD, Intel, NVIDIA), compared by base name without case.
constexpr const wchar_t* kDriverModules[] = {
    L"atio6axx.dll", L"atioglxx.dll",                                   // AMD
    L"ig9icd64.dll", L"ig9icd32.dll", L"ig11icd64.dll", L"ig11icd32.dll",
    L"ig12icd64.dll", L"igxelpicd64.dll", L"ig75icd64.dll", L"ig7icd64.dll", // Intel
    L"nvoglv64.dll", L"nvoglv32.dll",                                   // NVIDIA
};

bool g_softwareBecauseOfCrash = false;
QString g_crashedDriver;

#ifdef _WIN32
wchar_t g_markerPath[MAX_PATH] = {};
LPTOP_LEVEL_EXCEPTION_FILTER g_previousFilter = nullptr;

QString markerPath()
{
    return QString::fromWCharArray(g_markerPath);
}

LONG WINAPI crashFilter(EXCEPTION_POINTERS* info)
{
    // Only plain Win32 calls here: the process is crashing.
    if (info && info->ExceptionRecord && g_markerPath[0]) {
        HMODULE module = nullptr;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                                   | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                static_cast<LPCWSTR>(info->ExceptionRecord->ExceptionAddress), &module)
            && module) {
            wchar_t name[MAX_PATH] = {};
            const DWORD len = GetModuleFileNameW(module, name, MAX_PATH);
            if (len > 0 && len < MAX_PATH && isGlDriverModule(name)) {
                HANDLE file = CreateFileW(g_markerPath, GENERIC_WRITE, 0, nullptr,
                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (file != INVALID_HANDLE_VALUE) {
                    const wchar_t* base = name;
                    for (const wchar_t* p = name; *p; ++p)
                        if (*p == L'\\' || *p == L'/')
                            base = p + 1;
                    DWORD written = 0;
                    WriteFile(file, base, DWORD(wcslen(base) * sizeof(wchar_t)), &written, nullptr);
                    CloseHandle(file);
                }
            }
        }
    }
    return g_previousFilter ? g_previousFilter(info) : EXCEPTION_CONTINUE_SEARCH;
}
#endif

} // namespace

bool isGlDriverModule(const wchar_t* moduleFileName)
{
    if (!moduleFileName)
        return false;
    const wchar_t* base = moduleFileName;
    for (const wchar_t* p = moduleFileName; *p; ++p)
        if (*p == L'\\' || *p == L'/')
            base = p + 1;
    for (const wchar_t* candidate : kDriverModules) {
        const wchar_t* a = base;
        const wchar_t* b = candidate;
        while (*a && *b && std::towlower(*a) == *b) {
            ++a;
            ++b;
        }
        if (!*a && !*b)
            return true;
    }
    return false;
}

void installBeforeApplication()
{
#ifdef _WIN32
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", g_markerPath, MAX_PATH);
    if (n == 0 || n >= MAX_PATH - 40) {
        g_markerPath[0] = 0;
        return;
    }
    CreateDirectoryW((std::wstring(g_markerPath) + L"\\Kinoklip").c_str(), nullptr);
    wcscat_s(g_markerPath, L"\\Kinoklip\\gpu-driver-crash");
    g_previousFilter = SetUnhandledExceptionFilter(crashFilter);

    QFile marker(markerPath());
    if (marker.exists() && !qEnvironmentVariableIsSet("QT_OPENGL")) {
        if (marker.open(QIODevice::ReadOnly)) {
            const QByteArray raw = marker.readAll();
            g_crashedDriver = QString::fromWCharArray(
                reinterpret_cast<const wchar_t*>(raw.constData()), raw.size() / int(sizeof(wchar_t)));
        }
        qputenv("QT_OPENGL", "software");
        g_softwareBecauseOfCrash = true;
    }
#endif
}

void noticeAfterApplication(QWidget* parent)
{
#ifdef _WIN32
    if (!g_softwareBecauseOfCrash)
        return;
    QMessageBox box(parent);
    box.setIcon(QMessageBox::Warning);
    box.setWindowTitle(QCoreApplication::translate("GpuCrashGuard", "Graphics driver crash"));
    box.setText(QCoreApplication::translate("GpuCrashGuard",
        "Kinoklip closed last time because the graphics driver crashed%1. It now uses the "
        "software renderer, which works everywhere but is much slower.")
                    .arg(g_crashedDriver.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(g_crashedDriver)));
    box.setInformativeText(QCoreApplication::translate("GpuCrashGuard",
        "On a laptop with two GPUs, open Windows Settings > System > Display > Graphics, set "
        "Kinoklip to \"High performance\", or update the graphics driver. Then try the GPU again."));
    QPushButton* retry = box.addButton(
        QCoreApplication::translate("GpuCrashGuard", "Use the GPU next time"), QMessageBox::AcceptRole);
    box.addButton(QCoreApplication::translate("GpuCrashGuard", "Keep the software renderer"),
        QMessageBox::RejectRole);
    box.exec();
    if (box.clickedButton() == retry)
        QFile::remove(markerPath());
#else
    Q_UNUSED(parent);
#endif
}

} // namespace kk::gpuguard
