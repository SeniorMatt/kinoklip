// SPDX-License-Identifier: GPL-3.0-or-later
// kinoklip-plugin-ui: one LV2 / CLAP plugin's own window, in a process of its own, so that a
// plugin window that crashes or hangs never takes the editor with it (PluginUi.h). Linux, X11
// (XWayland).
//
//   kinoklip-plugin-ui <lv2|clap> <bundle> <plugin id> [title]
//
// Lines of JSON on stdin: {"params":{key:value},"state":base64} (first), then {"params":{..}} when
// the project's values change and {"quit":true}. On stdout: {"params":{..}} for what the user
// turned (plugin units), "end":true with it once a knob is let go, {"state":base64},
// {"opened":true} and {"error":text}. Closing the window or stdin ends the program.
#include "audioplug/AudioPluginHost.h"
#include "audioplug/PluginUi.h"

#include <QApplication>
#include <QCloseEvent>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSocketNotifier>
#include <QTimer>
#include <QWidget>

#include <cstdio>
#include <unistd.h>

using namespace kk::audioplug;

namespace {

void say(const QJsonObject& o)
{
    const QByteArray line = QJsonDocument(o).toJson(QJsonDocument::Compact);
    std::fwrite(line.constData(), 1, size_t(line.size()), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

int fail(const QString& why)
{
    say({{QStringLiteral("error"), why}});
    return 2;
}

} // namespace

int main(int argc, char** argv)
{
    // Plugin windows are X11 windows and count in real pixels.
    qputenv("QT_QPA_PLATFORM", qEnvironmentVariable("KK_PLUGIN_UI_PLATFORM", QStringLiteral("xcb")).toLatin1());
    qputenv("QT_ENABLE_HIGHDPI_SCALING", "0");
    QApplication app(argc, argv);
    const QStringList args = app.arguments();
    if (args.size() < 4)
        return fail(QStringLiteral("usage: kinoklip-plugin-ui <lv2|clap> <bundle> <id> [title]"));

    const BundleInfo bundle = describeBundle(args[1], args[2]);
    const PluginInfo* info = nullptr;
    for (const PluginInfo& p : bundle.plugins) {
        if (p.id == args[3])
            info = &p;
    }
    if (!info)
        return fail(bundle.error.isEmpty() ? QStringLiteral("the plugin is not in the file")
                                           : bundle.error);

    // The first line carries the values and the state.
    QByteArray input;
    char chunk[4096];
    while (!input.contains('\n')) {
        const ssize_t n = ::read(0, chunk, sizeof(chunk));
        if (n <= 0)
            return fail(QStringLiteral("no input"));
        input.append(chunk, n);
    }
    const qsizetype firstEnd = input.indexOf('\n');
    const QJsonObject first = QJsonDocument::fromJson(input.left(firstEnd)).object();
    input.remove(0, firstEnd + 1);
    QByteArray state = QByteArray::fromBase64(first[QLatin1String("state")].toString().toLatin1());

    QWidget window;
    window.setWindowTitle(args.value(4, info->name));
    window.setAttribute(Qt::WA_NativeWindow);
    window.resize(640, 400);

    QJsonObject changed;
    bool dirty = false;
    int quiet = 0;
    PluginUi::Events events;
    events.param = [&](int index, double value) {
        changed.insert(info->params[index].key, value);
        dirty = true;
        quiet = 0;
    };
    bool ended = false;
    events.gestureEnd = [&] { ended = true; };
    events.resize = [&](QSize size) {
        if (size.isValid())
            window.setFixedSize(size);
    };
    events.stateDirty = [&] {
        dirty = true;
        quiet = 0;
    };
    events.closed = [&] { app.quit(); };

    QString error;
    std::unique_ptr<PluginUi> ui = PluginUi::create(*info, args[2], state, std::move(events), &error);
    if (!ui)
        return fail(error);
    QSize size;
    window.show();
    if (!ui->attach(quintptr(window.winId()), &size, &error))
        return fail(error);
    if (size.isValid())
        window.setFixedSize(size);

    const auto apply = [&](const QJsonObject& params) {
        for (int i = 0; i < info->params.size(); ++i) {
            const auto it = params.constFind(info->params[i].key);
            if (it != params.constEnd())
                ui->setParam(i, it->toDouble());
        }
    };
    apply(first[QLatin1String("params")].toObject());
    say({{QStringLiteral("opened"), true}});

    QSocketNotifier stdinReady(0, QSocketNotifier::Read);
    QObject::connect(&stdinReady, &QSocketNotifier::activated, &app, [&] {
        const ssize_t n = ::read(0, chunk, sizeof(chunk));
        if (n <= 0) {
            stdinReady.setEnabled(false);
            app.quit();
            return;
        }
        input.append(chunk, n);
        for (qsizetype end; (end = input.indexOf('\n')) >= 0; input.remove(0, end + 1)) {
            const QJsonObject o = QJsonDocument::fromJson(input.left(end)).object();
            if (o[QLatin1String("quit")].toBool())
                app.quit();
            apply(o[QLatin1String("params")].toObject());
        }
    });

    // What the user turned goes out at most about 20 times a second; "end" (and the state) once
    // the knobs have rested.
    bool open = false;
    const auto report = [&](bool finalReport) {
        QJsonObject o;
        if (!changed.isEmpty())
            o.insert(QStringLiteral("params"), changed);
        changed = {};
        if (finalReport) {
            const QByteArray now = ui->state();
            if (now != state) {
                state = now;
                o.insert(QStringLiteral("state"), QString::fromLatin1(now.toBase64()));
            }
            o.insert(QStringLiteral("end"), true);
        }
        if (!o.isEmpty())
            say(o);
    };
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, &app, [&] {
        ui->idle();
        if (!dirty && !open)
            return;
        if (dirty) {
            dirty = false;
            open = true;
            if (!changed.isEmpty())
                report(false);
        }
        if (open && (ended || ++quiet > 12)) {
            report(true);
            open = ended = false;
            quiet = 0;
        }
    });
    timer.start(40);
    const int code = app.exec();
    if (open || dirty || !changed.isEmpty())
        report(true);
    ui.reset();
    return code;
}
