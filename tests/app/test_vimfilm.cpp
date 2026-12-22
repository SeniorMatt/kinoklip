// SPDX-License-Identifier: GPL-3.0-or-later
// A whole short film with Vim keys only: every step is a key press sent to the focused widget of
// the real window. ffmpeg only makes the source files and ffprobe only checks the result.
#include "../timeline/TimelineTestUtils.h"
#include "app/MainWindow.h"
#include "app/VimController.h"
#include "core/Grade.h"
#include "core/MediaPool.h"
#include "core/ParamKeys.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/Resources.h"
#include "ui/common/StandardActions.h"
#include "ui/common/AppContext.h"
#include "app/Theme.h"
#include "ui/common/VimCommandLine.h"
#include "ui/common/VimOptions.h"

#include <QAction>
#include <QApplication>
#include <QFileInfo>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

using namespace kk;

class TestVimFilm : public QObject
{
    Q_OBJECT

private:
    Project m_project;
    SelectionModel m_selection;
    ActionRegistry m_actions;
    AppContext m_ctx;
    std::unique_ptr<MainWindow> m_window;
    QStringList m_failed;

    QWidget* target() const
    {
        QWidget* w = QApplication::focusWidget();
        return w ? w : m_window.get();
    }
    void type(const QString& keys)
    {
        for (const QChar c : keys) {
            if (c == QLatin1Char(' '))
                QTest::keyClick(target(), Qt::Key_Space);
            else
                QTest::keyClick(target(), c.toLatin1());
            QCoreApplication::processEvents();
        }
    }
    void key(int k, Qt::KeyboardModifiers mods = {})
    {
        QTest::keyClick(target(), Qt::Key(k), mods);
        QTest::qWait(20);
    }
    void enter() { key(Qt::Key_Return); }
    void esc() { key(Qt::Key_Escape); }
    /// A `:` line, typed.
    void ex(const QString& line)
    {
        type(QStringLiteral(":"));
        QTest::keyClicks(target(), line);
        enter();
    }
    const TimelineData& data() const { return m_project.timeline()->data(); }
    QString layout(int video) const
    {
        QStringList parts;
        if (video < int(data().videoTracks.size())) {
            for (const ClipData& c : data().videoTracks[video].clips)
                parts << QStringLiteral("%1:%2@%3").arg(c.start).arg(c.duration).arg(
                    c.sourceInUs / 1000);
        }
        return parts.join(QLatin1Char(' '));
    }
    /// Records a failed step and goes on: one run shows everything that does not work.
    void check(bool ok, const char* step)
    {
        qInfo().noquote() << (ok ? "ok  " : "FAIL") << step << "| V1" << layout(0) << "| V2"
                          << layout(1) << "| playhead" << m_project.timeline()->playhead()
                          << "| focus"
                          << (QApplication::focusWidget()
                                     ? QApplication::focusWidget()->metaObject()->className()
                                     : "none");
        if (!ok)
            m_failed << QString::fromLatin1(step);
    }
    static bool run(const QString& program, const QStringList& args, QByteArray* out = nullptr)
    {
        QProcess p;
        p.start(program, args);
        if (!p.waitForFinished(120000) || p.exitCode() != 0)
            return false;
        if (out)
            *out = p.readAllStandardOutput();
        return true;
    }

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_vimfilm"));
        QSettings().clear();
        initResources();
        theme::apply(*qApp);
    }

    void aFilmWithKeysOnly()
    {
        if (QStandardPaths::findExecutable(QStringLiteral("ffmpeg")).isEmpty())
            QSKIP("ffmpeg is not installed");
        QTemporaryDir dir;
        QStringList files;
        for (int i = 1; i <= 4; ++i) {
            const QString path = dir.filePath(QStringLiteral("shot%1.mp4").arg(i));
            QVERIFY(run(QStringLiteral("ffmpeg"),
                {"-v", "error", "-f", "lavfi", "-i", "testsrc2=size=320x180:rate=24", "-f",
                    "lavfi", "-i", "sine=frequency=440:sample_rate=48000", "-t", "4", "-c:v",
                    "mpeg4", "-c:a", "aac", "-y", path}));
            files << path;
        }
        m_actions.loadDefaultKeymap();
        registerStandardActions(m_actions);
        m_actions.action(QLatin1String(vimopts::kActionId))->setChecked(true);
        m_ctx.project = &m_project;
        m_ctx.selection = &m_selection;
        m_ctx.actions = &m_actions;
        MainWindowOptions options;
        options.autosave = false;
        m_window = std::make_unique<MainWindow>(m_ctx, options);
        m_window->resize(1600, 900);
        m_window->show();
        m_window->activateWindow();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        QTest::qWait(200);

        type(QStringLiteral(" wt")); // the timeline
        QString line = QStringLiteral("media import");
        for (const QString& f : files)
            line += QStringLiteral(" --file ") + f;
        ex(line);
        QTest::qWait(1000);
        check(m_project.mediaPool()->items().size() >= 4, "import");

        for (int i = 1; i <= 4; ++i) {
            type(QStringLiteral(" am"));
            QTest::qWait(100);
            QTest::keyClicks(target(), QStringLiteral("shot%1").arg(i));
            enter();
            QTest::qWait(200);
            type(QStringLiteral(" wt"));
        }
        check(data().videoTracks[0].clips.size() == 4, "place four clips");

        type(QStringLiteral("^"));
        type(QStringLiteral("48ls")); // two seconds into the first shot
        check(data().videoTracks[0].clips.size() == 5, "split");

        // Trim: ripple (head and tail), roll, slip, slide.
        type(QStringLiteral("^ww")); // the third piece: shot2
        const QString beforeRipple = layout(0);
        type(QStringLiteral("i12l"));
        esc();
        type(QStringLiteral("a12h"));
        esc();
        check(layout(0) != beforeRipple, "ripple trim");
        type(QStringLiteral("^www")); // shot3
        type(QStringLiteral("i12l"));
        esc();
        type(QStringLiteral("^ww"));
        const QString beforeRoll = layout(0);
        type(QStringLiteral("a"));
        key(Qt::Key_Tab);
        type(QStringLiteral("4l"));
        esc();
        check(layout(0) != beforeRoll, "roll trim");
        const QString beforeSlip = layout(0);
        type(QStringLiteral("^wwi"));
        key(Qt::Key_Tab);
        key(Qt::Key_Tab);
        type(QStringLiteral("3h"));
        esc();
        check(layout(0) != beforeSlip, "slip");
        const QString beforeSlide = layout(0);
        type(QStringLiteral("^wwa"));
        key(Qt::Key_Tab);
        key(Qt::Key_Tab);
        key(Qt::Key_Tab);
        type(QStringLiteral("3h"));
        esc();
        check(layout(0) != beforeSlide, "slide");

        type(QStringLiteral(" av"));
        type(QStringLiteral(" wt"));
        check(data().videoTracks.size() >= 2, "add a video track");
        type(QStringLiteral("^wwww")); // the last clip
        type(QStringLiteral(" ck")); // up a track
        check(data().videoTracks.size() >= 2 && !data().videoTracks[1].clips.empty(),
            "move a clip to another track");

        type(QStringLiteral("j^w"));
        type(QStringLiteral(" ax"));
        QTest::qWait(100);
        bool transition = false;
        for (const ClipData& c : data().videoTracks[0].clips)
            transition = transition || c.transitionIn || c.transitionOut;
        check(transition, "transition");

        type(QStringLiteral("^"));
        type(QStringLiteral(" at"));
        QTest::qWait(100);
        enter();
        QTest::qWait(200);
        type(QStringLiteral(" wt"));
        bool title = false;
        for (const TrackData& t : data().videoTracks) {
            for (const ClipData& c : t.clips)
                title = title || c.kind == ClipKind::Title;
        }
        check(title, "title");

        type(QStringLiteral("j^ww")); // a clip of V1
        const auto any = [this](auto&& pred) {
            for (const auto* tracks : {&data().videoTracks, &data().audioTracks}) {
                for (const TrackData& t : *tracks) {
                    for (const ClipData& c : t.clips) {
                        if (pred(c))
                            return true;
                    }
                }
            }
            return false;
        };
        const auto prompt = [this](const QString& keys, const QString& value) {
            type(keys);
            QTest::qWait(100);
            QTest::keyClicks(target(), value);
            enter();
        };
        prompt(QStringLiteral(" ci"), QStringLiteral("10"));
        check(any([](const ClipData& c) { return c.fadeInFrames == 10; }), "fade in");
        prompt(QStringLiteral(" cO"), QStringLiteral("8"));
        check(any([](const ClipData& c) { return c.fadeOutFrames == 8; }), "fade out");
        prompt(QStringLiteral(" cv"), QStringLiteral("-6"));
        check(any([](const ClipData& c) { return c.audio.value(keys::VolumeDb, 0, 0.0) == -6.0; }),
            "volume");
        prompt(QStringLiteral(" cS"), QStringLiteral("1.5"));
        check(any([](const ClipData& c) {
            return !c.grade.nodes.isEmpty()
                && c.grade.nodes.first().params.value(gradekeys::Saturation, 0, 1.0) == 1.5;
        }),
            "grade value");
        prompt(QStringLiteral(" cs"), QStringLiteral("2"));
        check(any([](const ClipData& c) { return c.speed == 2.0; }), "speed");

        type(QStringLiteral(" wi"));
        QTest::qWait(100);
        // Down the rows until one takes a keyframe.
        for (int i = 0; i < 12; ++i) {
            type(QStringLiteral(" kk"));
            QTest::qWait(50);
            bool keyed = false;
            for (const TrackData& t : data().videoTracks) {
                for (const ClipData& c : t.clips)
                    keyed = keyed || c.transform.isAnimated();
            }
            if (keyed)
                break;
            type(QStringLiteral("j"));
        }
        check(any([](const ClipData& c) { return c.transform.isAnimated(); }), "keyframe");
        type(QStringLiteral(" wt"));

        const QString film = dir.filePath(QStringLiteral("film.mp4"));
        ex(QStringLiteral("render --output ") + film);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(film), 60000);
        QTest::qWait(3000);
        QByteArray probe;
        check(run(QStringLiteral("ffprobe"),
                  {"-v", "error", "-show_entries", "format=duration:stream=codec_type", "-of",
                      "default=nw=1", film},
                  &probe),
            "export");
        qInfo().noquote() << probe;
        const double seconds = double(data().duration()) / data().fps.toDouble();
        const qsizetype at = probe.indexOf("duration=");
        check(probe.contains("codec_type=video") && probe.contains("codec_type=audio") && at >= 0
                && qAbs(probe.mid(at + 9).trimmed().toDouble() - seconds) < 0.5,
            "the file has picture, sound and the timeline's length");
        QVERIFY2(m_failed.isEmpty(), qPrintable(m_failed.join(QStringLiteral(", "))));
    }
};

QTEST_MAIN(TestVimFilm)
#include "test_vimfilm.moc"
