// SPDX-License-Identifier: GPL-3.0-or-later
// The Transcript panel (spec 292) through real mouse and key events, with a fake speech engine.
#include "PanelTestUtils.h"

#include "core/MediaPool.h"
#include "core/Timeline.h"
#include "media/WavWriter.h"
#include "playback/SourcePlayer.h"
#include "transcribe/TranscriptionQueue.h"
#include "ui/dialogs/ScriptTimelineDialog.h"
#include "ui/transcript/FillerDialog.h"
#include "ui/transcript/TranscriptPanel.h"
#include "ui/transcript/TranscriptView.h"
#include "ui/viewer/ViewerPanel.h"

#include <QElapsedTimer>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QUndoStack>

#include <atomic>
#include <cmath>

using namespace kk;
using textedit::Token;

namespace {

/// Says "one two um three | four five" with a long pause at the bar.
class FakeBackend : public transcribe::Backend
{
public:
    explicit FakeBackend(std::atomic<bool>* block)
        : m_block(block)
    {
    }
    bool transcribe(const std::vector<float>&, const transcribe::BackendOptions&,
        const std::atomic<bool>* cancel, const std::function<void(double)>&,
        transcribe::Transcript* out, QString*) override
    {
        while (*m_block && !(cancel && cancel->load()))
            QThread::msleep(5);
        if (cancel && cancel->load())
            return false;
        const char* words[] = {"one", "two", "um", "three", "four", "five"};
        const int64_t starts[] = {200, 800, 1400, 2000, 5000, 5600};
        transcribe::Segment s;
        for (int i = 0; i < 6; ++i) {
            const int64_t a = starts[i] * 1000;
            s.words.append({QString::fromLatin1(words[i]), a, a + 400'000});
            s.text += QString::fromLatin1(words[i]) + QLatin1Char(' ');
        }
        s.startUs = 200'000;
        s.endUs = 6'000'000;
        out->language = QStringLiteral("en");
        out->segments = {s};
        return true;
    }

private:
    std::atomic<bool>* m_block;
};

struct Fixture : test::PanelFixture
{
    QTemporaryDir dir;
    std::atomic<bool> block {false};
    QString mediaId;
    std::unique_ptr<TranscriptPanel> panel;

    bool setUp()
    {
        const QString path = dir.filePath(QStringLiteral("talk.wav"));
        media::WavWriter w;
        if (!w.open(path, 48000, 1, 16))
            return false;
        std::vector<float> second(48000);
        for (int i = 0; i < 48000; ++i)
            second[size_t(i)] = float(0.3 * std::sin(2.0 * M_PI * 440.0 * i / 48000.0));
        for (int s = 0; s < 8; ++s)
            w.write(second.data(), 48000);
        w.close();
        const ImportResult r = project.importMedia({path});
        if (r.importedIds.size() != 1)
            return false;
        mediaId = r.importedIds.first();
        addClip({TrackType::Audio, 0}, 0, 200, mediaId);
        panel = std::make_unique<TranscriptPanel>(ctx);
        panel->queue()->setBackendFactory(
            [this] { return std::make_unique<FakeBackend>(&block); });
        panel->resize(360, 600);
        panel->show();
        return QTest::qWaitForWindowExposed(panel.get());
    }

    quint64 addClip(TrackRef track, int64_t start, int64_t duration, const QString& id)
    {
        ClipData clip;
        clip.kind = ClipKind::Media;
        clip.mediaId = id;
        clip.start = start;
        clip.duration = duration;
        clip.sourceDurationUs = project.mediaPool()->item(id)->info.durationUs;
        project.beginEdit(QStringLiteral("clip"));
        const quint64 placed
            = editops::overwriteClip(project.timeline()->mutableData(), track, clip);
        project.endEdit();
        return placed;
    }

    bool transcribe()
    {
        panel->transcribe({mediaId});
        const bool done = QTest::qWaitFor([this] { return !panel->queue()->busy(); }, 20000);
        panel->rebuildNow();
        return done;
    }

    int index(const QString& word) const
    {
        const auto& tokens = panel->view()->tokens();
        for (int i = 0; i < tokens.size(); ++i)
            if (tokens[i].text == word)
                return i;
        return -1;
    }

    QStringList words() const
    {
        QStringList out;
        for (const Token& t : panel->view()->tokens())
            if (t.kind == Token::Kind::Word)
                out.append(t.text);
        return out;
    }

    void click(const QString& word, Qt::KeyboardModifiers mods = Qt::NoModifier)
    {
        const QRect r = panel->view()->tokenRect(index(word));
        QTest::mouseClick(panel->view()->viewport(), Qt::LeftButton, mods, r.center());
    }

    int64_t duration() const { return project.timeline()->data().duration(); }
};

const QStringList kAll {"one", "two", "um", "three", "four", "five"};

} // namespace

class TestTranscriptPanel : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }

    void transcribeClickSelectDeleteUndo()
    {
        Fixture f;
        QVERIFY(f.setUp());
        TranscriptView* view = f.panel->view();
        f.panel->rebuildNow();
        QCOMPARE(view->tokens().size(), 1);
        QCOMPARE(view->tokens()[0].kind, Token::Kind::Missing);
        // The button on the line transcribes; the timeline stays as it was.
        const TimelineData before = f.project.timeline()->data();
        QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, view->buttonRect(0).center());
        QTRY_VERIFY_WITH_TIMEOUT(!f.panel->queue()->busy(), 20000);
        f.panel->rebuildNow();
        QCOMPARE(f.words(), kAll);
        QVERIFY(f.project.timeline()->data() == before);
        QVERIFY(f.index(QString()) >= 0); // the pause

        f.click(QStringLiteral("two"));
        QCOMPARE(f.project.timeline()->playhead(), int64_t(20));
        view->setFocus();
        QTest::keyClick(view, Qt::Key_Right, Qt::ShiftModifier);
        QCOMPARE(view->selectedText(), QStringLiteral("two um"));
        const int steps = f.project.undoStack()->index();
        QTest::keyClick(view, Qt::Key_Delete);
        QCOMPARE(f.project.undoStack()->index(), steps + 1);
        f.panel->rebuildNow();
        QCOMPARE(f.words(), QStringList({"one", "three", "four", "five"}));
        QVERIFY(f.duration() < 200);
        f.project.undo();
        f.panel->rebuildNow();
        QCOMPARE(f.words(), kAll);
        QCOMPARE(f.duration(), int64_t(200));

        // Drag from "three" to "five".
        const QPoint from = view->tokenRect(f.index("three")).center();
        const QPoint to = view->tokenRect(f.index("five")).center();
        QTest::mousePress(view->viewport(), Qt::LeftButton, {}, from);
        QTest::mouseMove(view->viewport(), to);
        QTest::mouseRelease(view->viewport(), Qt::LeftButton, {}, to);
        QVERIFY(view->selectedText().startsWith(QLatin1String("three")));
        QVERIFY(view->selectedText().endsWith(QLatin1String("five")));

        // The word under the playhead is marked.
        f.project.timeline()->setPlayhead(52);
        QCOMPARE(view->currentToken(), f.index("three"));
    }

    void copyPasteAndCut()
    {
        Fixture f;
        QVERIFY(f.setUp());
        QVERIFY(f.transcribe());
        TranscriptView* view = f.panel->view();
        view->setFocus();
        f.click(QStringLiteral("one"));
        QTest::keyClick(view, Qt::Key_X, Qt::ControlModifier);
        f.panel->rebuildNow();
        QCOMPARE(f.words(), kAll.mid(1));
        const int64_t shorter = f.duration();
        // Paste before "three".
        f.click(QStringLiteral("three"));
        QTest::keyClick(view, Qt::Key_V, Qt::ControlModifier);
        f.panel->rebuildNow();
        QCOMPARE(f.words(), QStringList({"two", "um", "one", "three", "four", "five"}));
        QCOMPARE(f.duration(), int64_t(200));
        QVERIFY(shorter < 200);
        QString why;
        QVERIFY2(editops::checkInvariants(f.project.timeline()->data(), &why), qPrintable(why));
        // Copy keeps the video as it is; paste at the end adds it.
        f.click(QStringLiteral("two"));
        QTest::keyClick(view, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(f.duration(), int64_t(200));
        view->clearSelection();
        QTest::keyClick(view, Qt::Key_V, Qt::ControlModifier);
        f.panel->rebuildNow();
        QCOMPARE(f.words().count(QStringLiteral("two")), 2);
    }

    void findCorrectFillersPausesSubtitles()
    {
        Fixture f;
        QVERIFY(f.setUp());
        QVERIFY(f.transcribe());
        TranscriptView* view = f.panel->view();
        view->setFocus();
        QTest::keyClick(view, Qt::Key_F, Qt::ControlModifier);
        auto* find = f.panel->findChild<QLineEdit*>(QStringLiteral("TranscriptFind"));
        QVERIFY(find && find->isVisible());
        QTest::keyClicks(find, QStringLiteral("um three"));
        QCOMPARE(view->selectedText(), QStringLiteral("um three"));

        // Double click, type, Enter: only the text changes.
        const TimelineData before = f.project.timeline()->data();
        const QRect r = view->tokenRect(f.index("two"));
        QTest::mouseDClick(view->viewport(), Qt::LeftButton, {}, r.center());
        auto* edit = view->findChild<QLineEdit*>(QStringLiteral("TranscriptWordEdit"));
        QVERIFY(edit && edit->isVisible());
        QTest::keyClicks(edit, QStringLiteral("too"));
        QTest::keyClick(edit, Qt::Key_Return);
        QTRY_VERIFY(f.index("too") >= 0);
        QVERIFY(f.project.timeline()->data() == before);
        f.project.undo();
        f.panel->rebuildNow();
        QVERIFY(f.index("two") >= 0);

        FillerDialog dialog(view->tokens(), Rational {25, 1}, QStringLiteral("en"));
        QCOMPARE(dialog.matches()->count(), 1);
        QCOMPARE(dialog.chosenRuns().size(), 1);
        dialog.matches()->item(0)->setCheckState(Qt::Unchecked);
        QVERIFY(dialog.chosenRuns().isEmpty());
        dialog.matches()->item(0)->setCheckState(Qt::Checked);
        int steps = f.project.undoStack()->index();
        QCOMPARE(f.panel->removeRuns(dialog.chosenRuns()), 1);
        QCOMPARE(f.project.undoStack()->index(), steps + 1);
        QCOMPARE(f.words(), QStringList({"one", "two", "three", "four", "five"}));

        steps = f.project.undoStack()->index();
        const int64_t length = f.duration();
        QCOMPARE(f.panel->removePauses(1.0), 1);
        QCOMPARE(f.project.undoStack()->index(), steps + 1);
        QVERIFY(f.duration() < length - 50);

        QVERIFY(f.panel->createSubtitles() != 0);
        QCOMPARE(f.project.timeline()->data().subtitleTracks.size(), size_t(1));
    }

    void queueCancelAndMediaPoolAction()
    {
        Fixture f;
        QVERIFY(f.setUp());
        f.block = true;
        QAction* action = f.actions.action(QStringLiteral("mediapool.transcribe"));
        QVERIFY(action);
        action->setData(QStringList {f.mediaId});
        action->setEnabled(true);
        action->trigger();
        QVERIFY(f.panel->queue()->busy());
        f.panel->queue()->cancel();
        QTRY_VERIFY_WITH_TIMEOUT(!f.panel->queue()->busy(), 20000);
        QVERIFY(f.project.mediaPool()->item(f.mediaId)->transcripts.isEmpty());
        f.block = false;
    }

    void sourceSelectionSetsInAndOut()
    {
        Fixture f;
        QVERIFY(f.setUp());
        QVERIFY(f.transcribe());
        ViewerPanel viewer(ViewerPanel::Mode::Source, f.ctx);
        f.panel->setSourceViewer(&viewer);
        viewer.setSourceMedia(f.mediaId);
        f.panel->setMode(TranscriptPanel::Mode::Source);
        f.panel->rebuildNow();
        QCOMPARE(f.words(), kAll);
        f.click(QStringLiteral("two"));
        f.click(QStringLiteral("three"), Qt::ShiftModifier);
        const SourcePlayer* player = viewer.sourcePlayer();
        QVERIFY(player);
        const double fps = player->fps().toDouble();
        QVERIFY(player->markIn() <= int64_t(0.8 * fps) && player->markIn() >= int64_t(0.65 * fps));
        QVERIFY(player->markOut() >= int64_t(2.4 * fps) && player->markOut() <= int64_t(2.6 * fps));
        f.panel->setSourceViewer(nullptr);
    }

    void twentyThousandWordsInTheView()
    {
        QVector<Token> tokens;
        for (int i = 0; i < 20000; ++i) {
            Token t;
            t.text = QStringLiteral("word%1").arg(i % 500);
            t.wordIndex = i;
            t.start = i * 9.0;
            t.end = i * 9.0 + 6;
            t.paragraph = i % 60 == 0;
            tokens.append(t);
        }
        TranscriptView view;
        view.resize(360, 600);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QElapsedTimer timer;
        timer.start();
        view.setTokens(tokens, Rational {25, 1});
        QVERIFY2(timer.elapsed() < 1500, "layout");
        timer.restart();
        for (int i = 0; i < 50; ++i) {
            view.verticalScrollBar()->setValue(view.verticalScrollBar()->maximum() * i / 50);
            view.viewport()->repaint();
            view.setCurrentFrame(i * 3000, false);
        }
        qInfo() << "50 repaints:" << timer.elapsed() << "ms";
        QVERIFY2(timer.elapsed() < 3000, "scrolling");
        QCOMPARE(view.find(QStringLiteral("word499"), 1), 40);
    }
    void scriptDialogMakesATimeline()
    {
        Fixture f;
        QVERIFY(f.setUp());
        {
            ScriptTimelineDialog early(&f.project, {f.mediaId});
            QCOMPARE(early.untranscribed(), QStringList {f.mediaId});
            QVERIFY(!early.findChild<QPushButton*>(QStringLiteral("ScriptCreate"))->isEnabled());
        }
        QVERIFY(f.transcribe());
        const quint64 before = f.project.activeTimelineUid();
        ScriptTimelineDialog dialog(&f.project, {f.mediaId});
        QVERIFY(dialog.untranscribed().isEmpty());
        dialog.findChild<QPlainTextEdit*>()->setPlainText(QStringLiteral("Something else entirely here."));
        QCOMPARE(dialog.create(), quint64(0));
        const QString script = f.dir.filePath(QStringLiteral("cut.txt"));
        QFile file(script);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("Four, five.\n\nOne two three!\n");
        file.close();
        QVERIFY(dialog.loadScript(script));
        const quint64 uid = dialog.create();
        QVERIFY(uid != 0 && uid != before);
        QCOMPARE(f.project.activeTimelineUid(), uid);
        const TimelineData& data = f.project.timeline()->data();
        QCOMPARE(data.name, QStringLiteral("cut"));
        const auto& clips = data.audioTracks[0].clips;
        QCOMPARE(int(clips.size()), 2);
        QVERIFY(clips[0].sourceInUs > clips[1].sourceInUs); // script order, not recording order
        QVERIFY(data.videoTracks[0].clips.empty());
    }

};

QTEST_MAIN(TestTranscriptPanel)
#include "test_transcriptpanel.moc"
