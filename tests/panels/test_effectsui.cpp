// SPDX-License-Identifier: GPL-3.0-or-later
// Edit page effects UI (docs/behavior-spec.md section 40): the Effects library folders, applying
// a keyer from the library, the Inspector's eyedropper button and the timeline viewer's
// ColorPickOverlay (click and drag picks, one undo step, Esc, the picture before the key), the
// HSL Key's hue eyedropper, the Curves graph rows and the File rows.
#include "PanelTestUtils.h"
#include "app/Theme.h"
#include "core/CurveParam.h"
#include "core/EffectRegistry.h"
#include "core/Timeline.h"
#include "core/VideoEffectKeys.h"
#include "ui/common/Resources.h"
#include "ui/effects/EffectActions.h"
#include "ui/effects/EffectsLibraryPanel.h"
#include "ui/inspector/CurveEditor.h"
#include "ui/inspector/InspectorPanel.h"
#include "ui/viewer/ColorPickOverlay.h"
#include "ui/viewer/ViewerSurface.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTabWidget>
#include <QLineEdit>
#include <QFontMetrics>
#include <QMenu>
#include <QMouseEvent>
#include <QStandardPaths>
#include <QCollator>
#include <QDir>
#include <QTest>
#include <QToolButton>
#include <QTreeWidget>
#include <QUndoStack>
#include <QWidgetAction>

#include <memory>

using namespace kk;
using namespace kk::test;

namespace {

/// An absolute path that does not exist ("/luts/look.cube", on Windows "C:/luts/look.cube")
QString lutPath()
{
    return QDir::rootPath() + QStringLiteral("luts/look.cube");
}

const TrackRef kV1 {TrackType::Video, 0};

/// A 320 x 180 timeline with a solid clip carrying a chroma key, a raster viewer surface of
/// 656 x 376 px (picture 640 x 360 in Fit: 2 widget px per frame px) and the eyedropper.
/// The fake frame source paints the left half of the frame (0, 200, 80) and the right half
/// (40, 100, 220), and remembers the timeline it was given.
struct PickFixture
{
    PanelFixture f;
    std::unique_ptr<QWidget> host;
    ViewerSurface* surface = nullptr;
    ColorPickOverlay* overlay = nullptr;
    quint64 clipId = 0;
    quint64 keyId = 0;
    std::shared_ptr<const TimelineData> rendered;

    PickFixture()
    {
        f.project.timeline()->mutableData()
            = makeDefaultTimeline(QStringLiteral("t"), Rational {25, 1}, 320, 180, 2, 2);
        clipId = f.addClip(kV1, 0, 100, ClipKind::Solid);
        QVERIFY(effectactions::applyEffect(f.project, {clipId}, QLatin1String(fxid::ChromaKey)));
        QVERIFY(effectactions::applyEffect(f.project, {clipId}, QLatin1String(fxid::Invert)));
        keyId = f.clip(clipId)->effects[0].id;
        f.selection.selectClip(clipId);
        host = std::make_unique<QWidget>();
        surface = ViewerSurface::create(host.get());
        surface->setAspect(QSize(320, 180));
        surface->widget()->setGeometry(0, 0, 656, 376);
        overlay = new ColorPickOverlay(f.ctx, surface);
        overlay->setFrameSource([this](std::shared_ptr<const TimelineData> tl, int64_t) {
            rendered = tl;
            QImage image(320, 180, QImage::Format_ARGB32_Premultiplied);
            image.fill(QColor(40, 100, 220));
            for (int y = 0; y < 180; ++y)
                for (int x = 0; x < 160; ++x)
                    image.setPixel(x, y, qRgb(0, 200, 80));
            return image;
        });
        host->resize(656, 376);
        host->show();
        QCoreApplication::processEvents();
    }
    /// Widget position of frame pixel (x, y).
    QPoint at(int x, int y) const
    {
        const QRect pic = surface->pictureRect();
        return QPoint(pic.x() + x * pic.width() / 320 + 1, pic.y() + y * pic.height() / 180 + 1);
    }
    const EffectInstance& key() const { return f.clip(clipId)->effects[0]; }
    int undoCount() const { return f.project.undoStack()->count(); }
};

} // namespace

class TestEffectsUi : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        initResources();
        theme::apply(*qApp);
    }

    // Spec 40.1: video effects sit in folders in the library and the Add Effect menu.
    void libraryFolders()
    {
        PanelFixture f;
        EffectsLibraryPanel panel(f.ctx);
        QTreeWidgetItem* video = nullptr;
        for (int i = 0; i < panel.tree()->topLevelItemCount(); ++i) {
            if (panel.tree()->topLevelItem(i)->text(0) == QLatin1String("Video Effects"))
                video = panel.tree()->topLevelItem(i);
        }
        QVERIFY(video);
        QStringList folders;
        for (int i = 0; i < video->childCount(); ++i)
            folders.append(video->child(i)->text(0));
        QCOMPARE(folders,
            QStringList({QStringLiteral("Blur"), QStringLiteral("Color"), QStringLiteral("Distort"),
                QStringLiteral("Key"), QStringLiteral("Light"), QStringLiteral("Refine"),
                QStringLiteral("Revival"), QStringLiteral("Sharpen"), QStringLiteral("Stylize"),
                QStringLiteral("Temporal"), QStringLiteral("Texture"), QStringLiteral("Time"),
                QStringLiteral("Transform")}));
        QTreeWidgetItem* key = video->child(3);
        QStringList keyers;
        for (int i = 0; i < key->childCount(); ++i)
            keyers.append(key->child(i)->text(0));
        // The folder lists its effects alphabetically (user issue #29).
        QStringList expectedKeyers {QStringLiteral("Chroma Key"), QStringLiteral("Luma Key"),
            QStringLiteral("HSL Key"), QStringLiteral("Alpha Matte Shrink and Grow"),
            QStringLiteral("3D Keyer"), QStringLiteral("Background Removal"), QStringLiteral("Depth Map")};
        QCollator collator;
        collator.setCaseSensitivity(Qt::CaseInsensitive);
        std::sort(expectedKeyers.begin(), expectedKeyers.end(),
            [&collator](const QString& a, const QString& b) { return collator.compare(a, b) < 0; });
        QCOMPARE(keyers, expectedKeyers);
        // Every video effect is listed exactly once; searching hides empty folders.
        const QStringList all = panel.visibleDescriptorIds();
        for (const EffectDescriptor* d :
            EffectRegistry::instance().byCategory(EffectCategory::VideoEffect))
            QCOMPARE(all.count(d->id), 1);
        panel.setFilterText(QStringLiteral("chroma"));
        QCOMPARE(panel.visibleDescriptorIds(),
            QStringList({QLatin1String(fxid::ChromaticAberrationFix),
                QLatin1String(fxid::ChromaticAdaptation), QLatin1String(fxid::ChromaKey),
                QLatin1String(fxid::ChromaticAberration)}));
        QVERIFY(!key->isHidden());
        QVERIFY(video->child(0)->isHidden()); // Blur: nothing matches
        saveScreenshot(panel, QStringLiteral("effects_library_folders"));

        // Double-click semantics put the chroma key on the selected clip in one undo step.
        const quint64 clip = f.addClip(kV1, 0, 50);
        f.selection.selectClip(clip);
        const int commands = f.project.undoStack()->count();
        QVERIFY(effectactions::activate(f.ctx, QLatin1String(fxid::ChromaKey)));
        QCOMPARE(f.project.undoStack()->count(), commands + 1);
        QCOMPARE(f.clip(clip)->effects.size(), 1);
        QCOMPARE(f.clip(clip)->effects[0].type, QLatin1String(fxid::ChromaKey));

        // The Inspector's Add Effect menu has one submenu per folder.
        InspectorPanel inspector(f.ctx);
        f.selection.clear(); // the inspector follows selection changes
        f.selection.selectClip(clip);
        QToolButton* add = nullptr;
        for (QToolButton* b : inspector.findChildren<QToolButton*>()) {
            if (b->text() == QLatin1String("Add Effect"))
                add = b;
        }
        QVERIFY(add && add->menu());
        QStringList menus;
        for (QAction* a : add->menu()->actions()) {
            if (a->menu()) // the folders; the search field and its hidden flat list come too
                menus.append(a->text());
        }
        QCOMPARE(menus.size(), 13); // eight folders, Texture (spec 56.11), Refine, Revival, Sharpen
                                    // (57.1), Temporal (60.1)
        QCOMPARE(menus[3], QStringLiteral("Key"));
    }

    // Spec 52.6: typing in the Add Effect menu's search field lists the matching effects (by
    // name, folder or description) instead of the folders; Enter adds the best match.
    // Owner request 1.8.1 (spec 52.7): the Add Effect menu (search + Enter) adds to every
    // selected clip on a video track that is not locked, in one undo step.
    void addEffectMenuReachesAllSelectedClips()
    {
        PanelFixture f;
        f.project.beginEdit(QStringLiteral("tracks"));
        for (int i = 0; i < 2; ++i)
            editops::addTrack(f.project.timeline()->mutableData(), TrackType::Video);
        f.project.endEdit();
        const quint64 c1 = f.addClip(kV1, 0, 50);
        const quint64 c2 = f.addClip({TrackType::Video, 1}, 0, 50);
        const quint64 c3 = f.addClip({TrackType::Video, 2}, 0, 50);
        const quint64 au = f.addClip({TrackType::Audio, 0}, 0, 50);
        f.project.timeline()->mutableData().videoTracks[2].locked = true;
        InspectorPanel inspector(f.ctx);
        f.selection.setClips({c1, au, c3, c2});
        inspector.tabs()->setCurrentIndex(InspectorPanel::EffectsTab);
        auto* search = inspector.findChild<QLineEdit*>(QStringLiteral("add-effect-search"));
        QVERIFY(search);
        search->setText(QStringLiteral("strobe"));
        const int commands = f.project.undoStack()->count();
        emit search->returnPressed();
        QCOMPARE(f.project.undoStack()->count(), commands + 1);
        QCOMPARE(f.clip(c1)->effects.size(), 1);
        QCOMPARE(f.clip(c2)->effects.size(), 1);
        QCOMPARE(f.clip(c3)->effects.size(), 0);
        QCOMPARE(f.clip(au)->effects.size(), 0);
    }

    void addEffectMenuKeepsItsWidth()
    {
        // The menu was measured with every effect listed: taller than the screen, QMenu laid it
        // out in columns and the popup came out as wide as the window.
        PanelFixture f;
        const quint64 clip = f.addClip(kV1, 0, 50);
        InspectorPanel inspector(f.ctx);
        f.selection.clear();
        f.selection.selectClip(clip);
        inspector.tabs()->setCurrentIndex(InspectorPanel::EffectsTab);
        auto* search = inspector.findChild<QLineEdit*>(QStringLiteral("add-effect-search"));
        QVERIFY(search);
        QMenu* menu = qobject_cast<QMenu*>(search->parentWidget()->parentWidget());
        QVERIFY(menu);
        emit menu->aboutToShow();
        const int avg = QFontMetrics(menu->font()).averageCharWidth();
        QVERIFY2(menu->width() < 60 * avg, qPrintable(QString::number(menu->width())));
        QVERIFY(menu->width() >= menu->sizeHint().width() || menu->width() > 20 * avg);
    }

    void addEffectMenuSearch()
    {
        PanelFixture f;
        const quint64 clip = f.addClip(kV1, 0, 50);
        InspectorPanel inspector(f.ctx);
        f.selection.clear();
        f.selection.selectClip(clip);
        inspector.tabs()->setCurrentIndex(InspectorPanel::EffectsTab);
        auto* search = inspector.findChild<QLineEdit*>(QStringLiteral("add-effect-search"));
        QVERIFY(search);
        QMenu* menu = qobject_cast<QMenu*>(search->parentWidget()->parentWidget());
        QVERIFY(menu);
        auto visible = [menu](bool folders) {
            QStringList out;
            for (QAction* a : menu->actions()) {
                if (a->isVisible() && !a->isSeparator() && a->isEnabled()
                    && !qobject_cast<QWidgetAction*>(a) && bool(a->menu()) == folders)
                    out.append(a->text());
            }
            return out;
        };
        QVERIFY(visible(true).size() > 5);
        QVERIFY(visible(false).isEmpty());
        search->setText(QStringLiteral("stro"));
        QVERIFY(visible(true).isEmpty());
        const QStringList hits = visible(false);
        QVERIFY(!hits.isEmpty());
        QVERIFY(hits.join(QLatin1Char('|')).contains(QStringLiteral("Strobe")));
        // Matches by name come before matches found only in the description.
        search->setText(QStringLiteral("background"));
        QVERIFY(visible(false).value(0).startsWith(QStringLiteral("Background Removal")));
        search->setText(QStringLiteral("zzzz no such effect"));
        QVERIFY(visible(false).isEmpty());
        search->setText(QStringLiteral("strobe"));
        const int commands = f.project.undoStack()->count();
        emit search->returnPressed();
        QCOMPARE(f.project.undoStack()->count(), commands + 1);
        QCOMPARE(f.clip(clip)->effects.size(), 1);
        QCOMPARE(f.clip(clip)->effects[0].type, QLatin1String(fxid::Strobe));
        search->clear();
        QVERIFY(visible(true).size() > 5);

        // Spec 96.1: typing never changes the open menu's size (a popup that resizes is moved
        // by the window system: the menu jumped up while typing).
        menu->popup(QPoint(100, 100));
        QTRY_VERIFY(menu->isVisible());
        const QSize open = menu->size();
        for (const char* text : {"b", "blur", "bl", "a", "zzzz no such effect", ""}) {
            search->setText(QString::fromLatin1(text));
            QCoreApplication::processEvents();
            QCOMPARE(menu->size(), open);
        }
        search->setText(QStringLiteral("a"));
        QVERIFY(visible(false).size() <= 14);
        QVERIFY(!visible(false).isEmpty());
        menu->close();
    }

    // Spec 40.3: the eyedropper button of the key colour drives SelectionModel::colorPicker().
    void inspectorPickerButton()
    {
        PickFixture p;
        InspectorPanel inspector(p.f.ctx);
        p.f.selection.clear(); // the inspector follows selection changes
        p.f.selection.selectClip(p.clipId);
        auto* button = inspector.findChild<QToolButton*>(QStringLiteral("ColorPickerButton"));
        QVERIFY(button);
        QVERIFY(!button->isChecked());
        QVERIFY(!p.overlay->isPicking());
        button->click();
        const ColorPickTarget& t = p.f.selection.colorPicker();
        QCOMPARE(t.clipId, p.clipId);
        QCOMPARE(t.effectId, p.keyId);
        QCOMPARE(t.key, fxkeys::KeyColor);
        QVERIFY(p.overlay->isPicking());
        QVERIFY(p.overlay->isVisible());
        button->click(); // off again
        QVERIFY(!p.f.selection.colorPicker().isActive());
        QVERIFY(!p.overlay->isPicking());
        // Only colour parameters marked for the viewer have the button (one per chroma key).
        QCOMPARE(
            inspector.findChildren<QToolButton*>(QStringLiteral("ColorPickerButton")).size(), 1);
        // A pick unchecks the button.
        button->click();
        QTest::mouseClick(p.overlay, Qt::LeftButton, {}, p.at(40, 90));
        QVERIFY(!button->isChecked());
    }

    // Spec 40.3: click and drag picks, one undo step, the picture before the key, Esc.
    void overlayPicks()
    {
        PickFixture p;
        p.f.selection.setColorPicker({p.clipId, p.keyId, fxkeys::KeyColor});
        QVERIFY(p.overlay->isPicking());
        const int before = p.undoCount();
        QTest::mouseClick(p.overlay, Qt::LeftButton, {}, p.at(40, 90));
        QCOMPARE(p.undoCount(), before + 1);
        QCOMPARE(p.f.project.undoStack()->text(p.undoCount() - 1), QStringLiteral("Pick Color"));
        QCOMPARE(
            p.key().params.statics.value(fxkeys::KeyColor).value<QColor>(), QColor(0, 200, 80));
        QCOMPARE(p.key().params.statics.value(fxkeys::Screen).toString(), fxchoice::Custom);
        QVERIFY(!p.f.selection.colorPicker().isActive()); // one pick per button press
        QVERIFY(!p.overlay->isPicking());
        // The frame was rendered with the key and the effects after it switched off.
        QVERIFY(p.rendered);
        const ClipData* shown = editops::clipById(*p.rendered, p.clipId);
        QVERIFY(shown && shown->effects.size() == 2);
        QVERIFY(!shown->effects[0].enabled && !shown->effects[1].enabled);
        QVERIFY(p.f.clip(p.clipId)->effects[0].enabled); // the project itself is unchanged

        // A drag across both halves averages the area (equal parts of each colour).
        p.f.selection.setColorPicker({p.clipId, p.keyId, fxkeys::KeyColor});
        QTest::mousePress(p.overlay, Qt::LeftButton, {}, p.at(120, 40));
        QMouseEvent move(QEvent::MouseMove, QPointF(p.at(200, 140)), QPointF(p.at(200, 140)),
            Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(p.overlay, &move);
        QTest::mouseRelease(p.overlay, Qt::LeftButton, {}, p.at(199, 140));
        const QColor mean = p.key().params.statics.value(fxkeys::KeyColor).value<QColor>();
        QVERIFY2(std::abs(mean.red() - 20) <= 2 && std::abs(mean.green() - 150) <= 2
                && std::abs(mean.blue() - 150) <= 2,
            qPrintable(mean.name()));
        // Undo restores the previous colour.
        p.f.project.undoStack()->undo();
        QCOMPARE(
            p.key().params.statics.value(fxkeys::KeyColor).value<QColor>(), QColor(0, 200, 80));

        // Esc cancels without an edit; outside the clip the eyedropper is off.
        p.f.selection.setColorPicker({p.clipId, p.keyId, fxkeys::KeyColor});
        const int count = p.undoCount();
        p.overlay->setFocus();
        QTest::keyClick(p.overlay, Qt::Key_Escape);
        QVERIFY(!p.f.selection.colorPicker().isActive());
        QCOMPARE(p.undoCount(), count);
        p.f.selection.setColorPicker({p.clipId, p.keyId, fxkeys::KeyColor});
        p.f.project.timeline()->setPlayhead(150);
        QVERIFY(!p.overlay->isPicking());
    }

    void averageColorIgnoresTransparency()
    {
        QImage image(4, 1, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        image.setPixel(0, 0, qRgba(100, 50, 0, 255));
        image.setPixel(1, 0, qRgba(50, 25, 0, 128)); // the same colour, half covered
        QCOMPARE(ColorPickOverlay::averageColor(image, QRect(0, 0, 4, 1)), QColor(100, 50, 0));
        QVERIFY(!ColorPickOverlay::averageColor(image, QRect(2, 0, 2, 1)).isValid());
        QVERIFY(!ColorPickOverlay::averageColor(image, QRect(10, 10, 2, 2)).isValid());
    }
    // Spec 40.21: the HSL Key's hue has an eyedropper too; a pick writes the colour's hue.
    void hslKeyHuePick()
    {
        PickFixture p;
        QVERIFY(effectactions::applyEffect(p.f.project, {p.clipId}, QLatin1String(fxid::HslKey)));
        const quint64 hslId = p.f.clip(p.clipId)->effects.last().id;
        InspectorPanel inspector(p.f.ctx);
        p.f.selection.clear();
        p.f.selection.selectClip(p.clipId);
        // Chroma Key's colour and HSL Key's hue.
        QCOMPARE(
            inspector.findChildren<QToolButton*>(QStringLiteral("ColorPickerButton")).size(), 2);
        p.f.selection.setColorPicker({p.clipId, hslId, fxkeys::Hue});
        QVERIFY(p.overlay->isPicking());
        const int before = p.undoCount();
        QTest::mouseClick(p.overlay, Qt::LeftButton, {}, p.at(40, 90)); // (0, 200, 80)
        QCOMPARE(p.undoCount(), before + 1);
        const double hue = p.f.clip(p.clipId)->effects.last().params.value(fxkeys::Hue, 0, -1);
        QVERIFY2(
            std::abs(hue - QColor(0, 200, 80).hslHueF() * 360.0) < 0.5, QByteArray::number(hue));
        QVERIFY(!p.f.selection.colorPicker().isActive());
        // An animated hue gets a key at the playhead.
        AnimatedValue& v = p.f.project.timeline()
                               ->mutableData()
                               .videoTracks[0]
                               .clips[0]
                               .effects.last()
                               .params.values[fxkeys::Hue];
        v.setKey(0, 10.0);
        v.setKey(50, 20.0);
        p.f.project.timeline()->setPlayhead(30);
        p.f.selection.setColorPicker({p.clipId, hslId, fxkeys::Hue});
        QTest::mouseClick(p.overlay, Qt::LeftButton, {}, p.at(250, 90)); // (40, 100, 220)
        const AnimatedValue& after
            = p.f.clip(p.clipId)->effects.last().params.values.value(fxkeys::Hue);
        QVERIFY(after.hasKeyAt(30));
        QVERIFY(std::abs(after.valueAt(30) - QColor(40, 100, 220).hslHueF() * 360.0) < 0.5);
    }

    // Issue 46: the Shadertoy effect's Shader row has tabs (Image, Common, Buffer A to D), each
    // with its channel sources; pasting an export into Image fills every tab.
    void shadertoyTabs()
    {
        PickFixture p;
        QVERIFY(effectactions::applyEffect(p.f.project, {p.clipId}, QLatin1String(fxid::Shadertoy)));
        InspectorPanel inspector(p.f.ctx);
        inspector.resize(420, 1600);
        inspector.show();
        p.f.selection.clear();
        p.f.selection.selectClip(p.clipId);
        QCoreApplication::processEvents();
        auto* tabs = inspector.findChild<QTabWidget*>(QStringLiteral("ShadertoyTabs"));
        QVERIFY(tabs);
        QCOMPARE(tabs->count(), 6);
        QVERIFY(tabs->tabText(0).startsWith(QStringLiteral("Image")));
        QVERIFY(tabs->tabText(1).startsWith(QStringLiteral("Common")));
        QVERIFY(tabs->tabText(2).startsWith(QStringLiteral("Buffer A")));
        QVERIFY(tabs->tabText(5).startsWith(QStringLiteral("Buffer D")));
        const auto effect = [&]() -> const EffectInstance& { return p.f.clip(p.clipId)->effects.last(); };
        // Typing in a buffer tab, and choosing a channel source.
        auto* bufferA = inspector.findChild<QPlainTextEdit*>(QStringLiteral("text:shadertoyBufferA"));
        QVERIFY(bufferA);
        bufferA->setPlainText(QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = vec4(1.0); }"));
        QVERIFY(effect().params.staticValue(fxkeys::shadertoyBuffer(0)).toString().contains(QStringLiteral("vec4(1.0)")));
        auto* combo = inspector.findChild<QComboBox*>(QStringLiteral("choice:") + fxkeys::shadertoyBinding(4, 1));
        QVERIFY(combo);
        const int at = combo->findData(QStringLiteral("bufferA"));
        QVERIFY(at >= 0);
        combo->setCurrentIndex(at);
        emit combo->activated(at);
        QCOMPARE(effect().params.staticValue(fxkeys::shadertoyBinding(4, 1)).toString(), QStringLiteral("bufferA"));
        QCoreApplication::processEvents();
        QVERIFY(tabs->tabText(2).contains(QStringLiteral("•"))); // a tab with code is marked
        // A pasted export is split into the tabs.
        auto* image = inspector.findChild<QPlainTextEdit*>(QStringLiteral("text:") + fxkeys::ShadertoyCode);
        QVERIFY(image);
        image->setPlainText(QStringLiteral(
            R"({"Shader":{"renderpass":[
              {"inputs":[],"outputs":[],"code":"float k = 1.0;","name":"Common","type":"common"},
              {"inputs":[{"id":5,"channel":0,"ctype":"buffer"}],"outputs":[{"id":5,"channel":0}],"code":"void mainImage(out vec4 f, in vec2 p){ f = vec4(k); }","name":"Buffer B","type":"buffer"},
              {"inputs":[{"id":5,"channel":0,"ctype":"buffer"}],"outputs":[],"code":"void mainImage(out vec4 f, in vec2 p){ f = texture(iChannel0, p); }","name":"Image","type":"image"}]}})"));
        QTest::qWait(1200);
        QCOMPARE(effect().params.staticValue(fxkeys::ShadertoyCommon).toString(), QStringLiteral("float k = 1.0;"));
        QVERIFY(effect().params.staticValue(fxkeys::shadertoyBuffer(1)).toString().contains(QStringLiteral("vec4(k)")));
        QVERIFY(effect().params.staticValue(fxkeys::shadertoyBuffer(0)).toString().isEmpty()); // replaced
        QVERIFY(effect().params.staticValue(fxkeys::ShadertoyCode).toString().contains(QStringLiteral("iChannel0")));
        QCOMPARE(effect().params.staticValue(fxkeys::shadertoyBinding(4, 0)).toString(), QStringLiteral("bufferB"));
        QCOMPARE(effect().params.staticValue(fxkeys::shadertoyBinding(1, 0)).toString(), QStringLiteral("bufferB"));
        // #46: a new shader pasted over the whole Image leaves nothing of the old one behind.
        QApplication::clipboard()->setText(
            QStringLiteral("void mainImage(out vec4 f, in vec2 p){ f = vec4(0.5); }"));
        image->selectAll();
        image->paste();
        QTest::qWait(1200);
        QVERIFY(effect().params.staticValue(fxkeys::ShadertoyCode).toString().contains(QStringLiteral("vec4(0.5)")));
        QVERIFY(effect().params.staticValue(fxkeys::shadertoyBuffer(1)).toString().isEmpty());
        QVERIFY(effect().params.staticValue(fxkeys::ShadertoyCommon).toString().isEmpty());
        QCOMPARE(effect().params.staticValue(fxkeys::shadertoyBinding(4, 0)).toString(), QStringLiteral("default"));
        // #46: New Shader empties the other tabs and sets the channels back to Default.
        auto* fresh = inspector.findChild<QPushButton*>(QStringLiteral("ShadertoyNew"));
        QVERIFY(fresh);
        saveScreenshot(inspector, QStringLiteral("shadertoy_new_shader"));
        fresh->click();
        QCoreApplication::processEvents();
        QVERIFY(effect().params.staticValue(fxkeys::shadertoyBuffer(1)).toString().isEmpty());
        QVERIFY(effect().params.staticValue(fxkeys::ShadertoyCommon).toString().isEmpty());
        QCOMPARE(effect().params.staticValue(fxkeys::shadertoyBinding(4, 0)).toString(), QStringLiteral("default"));
        QVERIFY(effect().params.staticValue(fxkeys::ShadertoyCode).toString().contains(QStringLiteral("mainImage")));
    }

    // Spec 40.21: Curves rows show a curve graph; dragging bends the curve in one undo step.
    void curveRowEdits()
    {
        PickFixture p;
        QVERIFY(effectactions::applyEffect(p.f.project, {p.clipId}, QLatin1String(fxid::Curves)));
        InspectorPanel inspector(p.f.ctx);
        inspector.resize(420, 1600);
        inspector.show();
        p.f.selection.clear();
        p.f.selection.selectClip(p.clipId);
        QCoreApplication::processEvents();
        auto* editor = inspector.findChild<CurveEditor*>(QStringLiteral("curve:masterCurve"));
        QVERIFY(editor);
        QVERIFY(inspector.findChild<CurveEditor*>(QStringLiteral("curve:blueCurve")));
        QCOMPARE(editor->points(), curve::identity());
        const int before = p.undoCount();
        const QPoint start = editor->toWidget({0.5, 0.5}).toPoint();
        const QPoint end = editor->toWidget({0.5, 0.75}).toPoint();
        QTest::mousePress(editor, Qt::LeftButton, {}, start);
        QMouseEvent move(QEvent::MouseMove, QPointF(end), editor->mapToGlobal(QPointF(end)),
            Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(editor, &move);
        QTest::mouseRelease(editor, Qt::LeftButton, {}, end);
        QCOMPARE(p.undoCount(), before + 1);
        const curve::Points edited = curve::parse(
            p.f.clip(p.clipId)->effects.last().params.staticValue(fxkeys::MasterCurve).toString());
        QCOMPARE(edited.size(), 3);
        QVERIFY(std::abs(edited[1].y - 0.75) < 0.03);
        // Right-click removes the point (one more step); undo brings it back.
        QTest::mouseClick(editor, Qt::RightButton, {}, editor->toWidget(edited[1]).toPoint());
        QCOMPARE(p.undoCount(), before + 2);
        QVERIFY(curve::isIdentity(curve::parse(p.f.clip(p.clipId)
                                                   ->effects.last()
                                                   .params.staticValue(fxkeys::MasterCurve)
                                                   .toString())));
        p.f.project.undoStack()->undo();
        QCOMPARE(curve::parse(p.f.clip(p.clipId)
                                  ->effects.last()
                                  .params.staticValue(fxkeys::MasterCurve)
                                  .toString())
                     .size(),
            3);
    }

    // Spec 40.21: a File row chooses the LUT file through the file dialog, in one undo step.
    void fileRowPicks()
    {
        PickFixture p;
        QVERIFY(effectactions::applyEffect(p.f.project, {p.clipId}, QLatin1String(fxid::ApplyLut)));
        InspectorPanel inspector(p.f.ctx);
        QString askedFilter;
        inspector.setFilePicker([&](const QString&, const QString&, const QString& filter) {
            askedFilter = filter;
            return lutPath(); // an absolute path on every system
        });
        p.f.selection.clear();
        p.f.selection.selectClip(p.clipId);
        auto* browse = inspector.findChild<QToolButton*>(QStringLiteral("browse:lutFile"));
        auto* name = inspector.findChild<QLineEdit*>(QStringLiteral("file:lutFile"));
        QVERIFY(browse && name);
        QVERIFY(name->text().isEmpty());
        const int before = p.undoCount();
        browse->click();
        QVERIFY(askedFilter.contains(QLatin1String("*.cube")));
        QCOMPARE(p.undoCount(), before + 1);
        QCOMPARE(p.f.clip(p.clipId)->effects.last().params.staticValue(fxkeys::LutFile).toString(),
            lutPath());
        QCoreApplication::processEvents();
        QCOMPARE(name->text(), QStringLiteral("look.cube"));
        QVERIFY(name->font().italic()); // the file does not exist
        // Undo restores the empty path: the edit did not write into the undo snapshot (the
        // effect list is shared with it until the edit detaches it).
        p.f.project.undoStack()->undo();
        QVERIFY(p.f.clip(p.clipId)
                    ->effects.last()
                    .params.staticValue(fxkeys::LutFile)
                    .toString()
                    .isEmpty());
    }
};

QTEST_MAIN(TestEffectsUi)

#include "test_effectsui.moc"
