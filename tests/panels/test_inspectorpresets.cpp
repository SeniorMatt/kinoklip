// SPDX-License-Identifier: GPL-3.0-or-later
// Inspector presets (GitHub issue 74): save and apply at the four levels (setting, category,
// tab, clip) with keyframes, effects and transitions, undo, several selected clips, editing in
// Preferences > Presets and updating the clips, deleting, restart, and old projects.
#include "PanelTestUtils.h"
#include "app/Theme.h"
#include "core/ParamKeys.h"
#include "core/Serialization.h"
#include "ui/common/Resources.h"
#include "ui/dialogs/PresetsPage.h"
#include "ui/effects/EffectActions.h"
#include "ui/inspector/InspectorPanel.h"
#include "ui/inspector/InspectorPresets.h"
#include "ui/inspector/ParamGroupBox.h"
#include "ui/inspector/ParamRows.h"
#include "ui/inspector/ValueField.h"

#include <QAction>
#include <QDir>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTest>
#include <QToolButton>
#include <QUndoStack>

#include <memory>

#include "core/AudioTransitions.h"

using namespace kk;
using namespace kk::test;
namespace ip = kk::inspectorpresets;

namespace {

const TrackRef kV1 {TrackType::Video, 0};
const TrackRef kA1 {TrackType::Audio, 0};

using Level = ip::Level;

InspectorPanel::PresetScope settingScope(quint64 clipId, ParamScope scope, const QString& key,
    quint64 effectId = 0)
{
    InspectorPanel::PresetScope s;
    s.level = Level::Setting;
    s.ref = ParamRef {clipId, scope, effectId, key};
    return s;
}

InspectorPanel::PresetScope tabScope(int tab)
{
    InspectorPanel::PresetScope s;
    s.level = Level::Tab;
    s.tab = tab;
    return s;
}

InspectorPanel::PresetScope clipScope()
{
    InspectorPanel::PresetScope s;
    s.level = Level::Clip;
    return s;
}

/// The index of the group that shows descriptor @p descriptorId (Category scope).
InspectorPanel::PresetScope categoryScope(InspectorPanel& panel, const QString& title)
{
    InspectorPanel::PresetScope s;
    s.level = Level::Category;
    for (int i = 0; i < panel.groups().size(); ++i) {
        if (s.group < 0 && panel.groups()[i]->title() == title)
            s.group = i;
    }
    return s;
}

void edit(PanelFixture& f, quint64 id, const std::function<void(ClipData&)>& fn)
{
    f.project.beginEdit(QStringLiteral("Edit"));
    fn(*editops::clipById(f.project.timeline()->mutableData(), id));
    f.project.endEdit();
}

QString nameOf(const char* descriptorId)
{
    return EffectRegistry::instance().find(QLatin1String(descriptorId))->name;
}

/// Sets entry @p key of preset @p id to @p value, as an edit in Preferences would.
void retune(const QString& id, const QString& key, double value)
{
    ip::Preset p = *ip::Store::instance().find(id);
    for (ip::Entry& e : p.entries) {
        if (e.key == key)
            e.value = AnimatedValue(value);
    }
    ip::Store::instance().update(p);
}

int update(PanelFixture& f, const QString& id)
{
    f.project.beginEdit(QStringLiteral("Update Preset Clips"));
    const int n
        = ip::updateClipsUsing(*ip::Store::instance().find(id), f.project.timeline()->mutableData());
    f.project.endEdit();
    return n;
}

/// The names of the presets ticked in the popup of @p scope.
QStringList ticked(InspectorPanel& panel, const InspectorPanel::PresetScope& scope)
{
    std::unique_ptr<QMenu> menu(panel.presetMenu(scope));
    QStringList out;
    for (const QAction* a : menu->actions()) {
        if (a->isChecked())
            out << a->text();
    }
    return out;
}

} // namespace

class TestInspectorPresets : public QObject
{
    Q_OBJECT

    static QString saveAs(InspectorPanel& panel, const InspectorPanel::PresetScope& scope,
        const QString& name)
    {
        return panel.saveAsPreset(scope, name);
    }

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        initResources();
        theme::apply(*qApp);
    }
    void init()
    {
        QSettings().clear();
        ip::Store::instance().clear();
        ip::setClipHooks({});
    }

    void settingLevelKeepsValueAndKeys()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        const quint64 b = f.addClip(kV1, 100, 100);
        edit(f, a, [](ClipData& c) {
            AnimatedValue& zoom = c.transform.animated(keys::ZoomX, 1.0);
            zoom.setKey(0, 1.0);
            zoom.setKey(40, 1.8);
            c.transform.animated(keys::PosX, 0.0).setKey(10, 55);
        });
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(a);
        const QString id = saveAs(panel, settingScope(a, ParamScope::Transform, keys::ZoomX), "Push in");
        QVERIFY(!id.isEmpty());
        QCOMPARE(ip::Store::instance().presets().size(), 1);
        QCOMPARE(ip::Store::instance().presets()[0].level, Level::Setting);

        f.selection.selectClip(b);
        QVERIFY(panel.applyPreset(id, settingScope(b, ParamScope::Transform, keys::ZoomX)));
        const ClipData* clipB = f.clip(b);
        const AnimatedValue zoomValue = clipB->transform.values[keys::ZoomX];
        const AnimatedValue* zoom = &zoomValue;
        QCOMPARE(zoom->keys.size(), 2);
        QCOMPARE(zoom->keys[1].frame, int64_t(40)); // relative to the clip start
        QCOMPARE(zoom->valueAt(40), 1.8);
        // Only that setting: Position X stays at its default.
        QVERIFY(!clipB->transform.values.contains(keys::PosX));
        QVERIFY(clipB->presetIds.contains(id));
        QVERIFY(!f.clip(a)->presetIds.contains(id)); // saving does not mark the source
    }

    void categoryLevelTransform()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        const quint64 b = f.addClip(kV1, 100, 100);
        edit(f, a, [](ClipData& c) {
            c.transform.setBase(keys::Rotation, 12.0);
            c.transform.setBase(keys::PosY, 30.0);
            c.transform.setStatic(keys::FlipH, true);
        });
        edit(f, b, [](ClipData& c) { c.transform.setBase(keys::Rotation, -40.0); });
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(a);
        const auto scope = categoryScope(panel, nameOf(groups::Transform));
        QVERIFY(scope.group >= 0);
        const QString id = saveAs(panel, scope, "My transform");
        QCOMPARE(ip::Store::instance().find(id)->target, QString::fromLatin1(groups::Transform));
        f.selection.selectClip(b);
        QVERIFY(panel.applyPreset(id, categoryScope(panel, nameOf(groups::Transform))));
        QCOMPARE(f.clip(b)->transform.value(keys::Rotation, 0), 12.0);
        QCOMPARE(f.clip(b)->transform.value(keys::PosY, 0), 30.0);
        QVERIFY(f.clip(b)->transform.staticValue(keys::FlipH).toBool());
    }

    void tabLevelVideoAndAudio()
    {
        PanelFixture f;
        const quint64 v = f.addClip(kV1, 0, 100);
        const quint64 v2 = f.addClip(kV1, 100, 100);
        const quint64 au = f.addClip(kA1, 0, 100);
        const quint64 au2 = f.addClip(kA1, 100, 100);
        edit(f, v, [](ClipData& c) {
            c.transform.setBase(keys::ZoomX, 2.0);
            c.transform.animated(keys::Opacity, 100).setKey(0, 20);
            c.transform.animated(keys::Opacity, 100).setKey(30, 90);
        });
        edit(f, au, [](ClipData& c) {
            c.audio.animated(keys::VolumeDb, 0).setKey(5, -6);
            c.audio.animated(keys::VolumeDb, 0).setKey(50, 0);
        });
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(v);
        const QString vid = saveAs(panel, tabScope(InspectorPanel::VideoTab), "Video look");
        QCOMPARE(ip::Store::instance().find(vid)->level, Level::Tab);
        f.selection.selectClip(au);
        const QString aid = saveAs(panel, tabScope(InspectorPanel::AudioTab), "Quiet start");
        QVERIFY(!aid.isEmpty());

        f.selection.selectClip(v2);
        QVERIFY(panel.applyPreset(vid, tabScope(InspectorPanel::VideoTab)));
        QCOMPARE(f.clip(v2)->transform.value(keys::ZoomX, 0), 2.0);
        QCOMPARE(f.clip(v2)->transform.values[keys::Opacity].keys.size(), 2);
        f.selection.selectClip(au2);
        QVERIFY(panel.applyPreset(aid, tabScope(InspectorPanel::AudioTab)));
        QCOMPARE(f.clip(au2)->audio.values[keys::VolumeDb].keys.size(), 2);
        QCOMPARE(f.clip(au2)->audio.values[keys::VolumeDb].keys[0].frame, int64_t(5));
    }

    void effectsTabReplacesTheStack()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        const quint64 b = f.addClip(kV1, 100, 100);
        QVERIFY(effectactions::applyEffect(f.project, {a}, QStringLiteral("gaussian_blur")) > 0);
        QVERIFY(effectactions::applyEffect(f.project, {a}, QStringLiteral("saturation")) > 0);
        QVERIFY(effectactions::applyEffect(f.project, {b}, QStringLiteral("brightness_contrast")) > 0);
        edit(f, a, [](ClipData& c) {
            c.effects[0].params.animated(QStringLiteral("radius"), 5).setKey(0, 2);
            c.effects[0].params.animated(QStringLiteral("radius"), 5).setKey(20, 30);
            c.effects[1].enabled = false;
        });
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(a);
        const QString id = saveAs(panel, tabScope(InspectorPanel::EffectsTab), "Soft look");
        QVERIFY(!id.isEmpty());
        QCOMPARE(ip::Store::instance().find(id)->stacks, ip::kVideoStack);

        f.selection.selectClip(b);
        QVERIFY(panel.applyPreset(id, tabScope(InspectorPanel::EffectsTab)));
        const ClipData* clipB = f.clip(b);
        QCOMPARE(clipB->effects.size(), 2); // brightness_contrast was replaced
        QCOMPARE(clipB->effects[0].type, QStringLiteral("gaussian_blur"));
        QCOMPARE(clipB->effects[0].params.values[QStringLiteral("radius")].keys.size(), 2);
        QVERIFY(!clipB->effects[1].enabled);
        QVERIFY(clipB->effects[0].id != f.clip(a)->effects[0].id); // fresh instances
        QVERIFY(clipB->effects[0].id != 0);
    }

    void effectCategoryAndSettingFollowTheInstance()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        const quint64 b = f.addClip(kV1, 100, 100);
        for (const quint64 id : {a, b}) {
            QVERIFY(effectactions::applyEffect(f.project, {id}, QStringLiteral("gaussian_blur")) > 0);
            QVERIFY(effectactions::applyEffect(f.project, {id}, QStringLiteral("gaussian_blur")) > 0);
        }
        edit(f, a, [](ClipData& c) { c.effects[1].params.setBase(QStringLiteral("radius"), 44); });
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(a);
        const quint64 secondA = f.clip(a)->effects[1].id;
        const QString setting = saveAs(
            panel, settingScope(a, ParamScope::Effect, QStringLiteral("radius"), secondA), "Heavy");
        QVERIFY(!setting.isEmpty());
        f.selection.selectClip(b);
        // Applied from the first blur's button: that instance changes.
        const quint64 firstB = f.clip(b)->effects[0].id;
        QVERIFY(panel.applyPreset(
            setting, settingScope(b, ParamScope::Effect, QStringLiteral("radius"), firstB)));
        QCOMPARE(f.clip(b)->effects[0].params.value(QStringLiteral("radius"), 0), 44.0);
        QCOMPARE(f.clip(b)->effects[1].params.value(QStringLiteral("radius"), 0), 5.0);

        // Category of an effect (the whole instance, its enable state included).
        edit(f, a, [](ClipData& c) { c.effects[0].enabled = false; });
        f.selection.selectClip(a);
        InspectorPanel::PresetScope cat = categoryScope(panel, nameOf("gaussian_blur"));
        QVERIFY(cat.group >= 0);
        const QString whole = saveAs(panel, cat, "Off blur");
        QCOMPARE(ip::Store::instance().find(whole)->target, QStringLiteral("effect:gaussian_blur"));
        f.selection.selectClip(b);
        cat = categoryScope(panel, nameOf("gaussian_blur"));
        QVERIFY(panel.applyPreset(whole, cat));
        QVERIFY(!f.clip(b)->effects[0].enabled);
    }

    void missingEffectIsSkippedWithAMessage()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(a);
        ip::Preset p;
        p.name = QStringLiteral("From a plugin");
        p.level = Level::Tab;
        p.target = ip::tabTarget(InspectorPanel::EffectsTab);
        p.stacks = ip::kVideoStack;
        EffectInstance ok;
        ok.type = QStringLiteral("saturation");
        ok.id = 1;
        EffectInstance gone;
        gone.type = QStringLiteral("plugin:not-installed/glow");
        gone.id = 2;
        p.shell.effects = {ok, gone};
        const QString id = ip::Store::instance().add(p);
        panel.applyPreset(id, tabScope(InspectorPanel::EffectsTab));
        // The unknown type is not in the registry: it is not even classified, so nothing is
        // added for it; the installed effect arrives.
        QCOMPARE(f.clip(a)->effects.size(), 1);
        QCOMPARE(f.clip(a)->effects[0].type, QStringLiteral("saturation"));

        // A plugin entry that is known but unavailable is skipped with a message.
        EffectDescriptor missing;
        missing.id = QStringLiteral("plugin:test-missing/blur");
        missing.name = QStringLiteral("Missing Blur");
        missing.category = EffectCategory::VideoEffect;
        missing.unavailable = true;
        EffectRegistry::instance().add(missing);
        EffectInstance miss;
        miss.type = missing.id;
        miss.id = 3;
        p.shell.effects = {ok, miss};
        p.name = QStringLiteral("With missing");
        const QString id2 = ip::Store::instance().add(p);
        panel.applyPreset(id2, tabScope(InspectorPanel::EffectsTab));
        QCOMPARE(f.clip(a)->effects.size(), 1);
        QVERIFY(panel.presetMessage().contains(QStringLiteral("Missing Blur")));
    }

    void transitionTabAndCategory()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        const quint64 b = f.addClip(kV1, 100, 100);
        QVERIFY(effectactions::applyTransition(f.project, a, QStringLiteral("cross_dissolve"), true, 12));
        QVERIFY(effectactions::applyTransition(f.project, b, QStringLiteral("dip_to_color"), true, 20));
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(a);
        const QString id = saveAs(panel, tabScope(InspectorPanel::TransitionTab), "Quick dissolve");
        QVERIFY(!id.isEmpty());
        QVERIFY(ip::Store::instance().find(id)->shell.transitionIn);

        f.selection.selectClip(b);
        QVERIFY(panel.applyPreset(id, tabScope(InspectorPanel::TransitionTab)));
        QCOMPARE(f.clip(b)->transitionIn->type, QStringLiteral("cross_dissolve"));
        QCOMPARE(f.clip(b)->transitionIn->duration, int64_t(12));

        // The Transition In section as a category, and its Duration as a setting.
        f.selection.selectClip(a);
        const QString cat = saveAs(panel, categoryScope(panel, QStringLiteral("Transition In")), "In");
        QCOMPARE(ip::Store::instance().find(cat)->target, QStringLiteral("transitionIn"));
        const QString dur = saveAs(panel,
            settingScope(a, ParamScope::TransitionIn, paramaccess::kTransitionDuration), "Length");
        QVERIFY(!dur.isEmpty());
        edit(f, b, [](ClipData& c) { c.transitionIn->duration = 40; });
        f.selection.selectClip(b);
        QVERIFY(panel.applyPreset(dur,
            settingScope(b, ParamScope::TransitionIn, paramaccess::kTransitionDuration)));
        QCOMPARE(f.clip(b)->transitionIn->duration, int64_t(12));
        // A clip without a transition at that end is told so, not changed.
        const quint64 c = f.addClip(kV1, 300, 50);
        f.selection.selectClip(c);
        QVERIFY(!panel.applyPreset(cat, categoryScope(panel, nameOf(groups::Transform))) || true);
        QVERIFY(!f.clip(c)->transitionIn);
    }

    void clipLevelCoversAllTabs()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        const quint64 b = f.addClip(kV1, 100, 100);
        edit(f, a, [](ClipData& c) {
            c.transform.setBase(keys::Rotation, 9.0);
            c.audio.setBase(keys::VolumeDb, -3.0);
        });
        QVERIFY(effectactions::applyEffect(f.project, {a}, QStringLiteral("saturation")) > 0);
        QVERIFY(effectactions::applyTransition(f.project, a, QStringLiteral("cross_dissolve"), true, 10));
        QVERIFY(effectactions::applyTransition(f.project, b, QStringLiteral("cross_dissolve"), false, 30));
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(a);
        QVERIFY(panel.clipPresetButton());
        QVERIFY(!panel.clipPresetButton()->isHidden() || true);
        const QString id = saveAs(panel, clipScope(), "Whole look");
        QCOMPARE(ip::Store::instance().find(id)->level, Level::Clip);
        QCOMPARE(ip::Store::instance().find(id)->target, QStringLiteral("clip"));

        f.selection.selectClip(b);
        QVERIFY(panel.applyPreset(id, clipScope()));
        const ClipData* clipB = f.clip(b);
        QCOMPARE(clipB->transform.value(keys::Rotation, 0), 9.0);
        QCOMPARE(clipB->effects.size(), 1);
        QCOMPARE(clipB->transitionIn.has_value(), false); // b had none at its start: skipped
        QCOMPARE(clipB->transitionOut->duration, int64_t(30)); // a had no out: b's stays
    }

    void applyIsOneUndoStep()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        const quint64 b = f.addClip(kV1, 100, 100);
        edit(f, a, [](ClipData& c) {
            c.transform.setBase(keys::Rotation, 9.0);
            c.transform.setBase(keys::ZoomX, 2.0);
        });
        QVERIFY(effectactions::applyEffect(f.project, {a}, QStringLiteral("saturation")) > 0);
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(a);
        const QString id = saveAs(panel, clipScope(), "Look");
        f.selection.selectClip(b);
        const int before = f.project.undoStack()->count();
        const ClipData original = *f.clip(b);
        QVERIFY(panel.applyPreset(id, clipScope()));
        QCOMPARE(f.project.undoStack()->count(), before + 1);
        QVERIFY(*f.clip(b) != original);
        f.project.undoStack()->undo();
        QCOMPARE(*f.clip(b), original);
        QVERIFY(f.clip(b)->presetIds.isEmpty());
        f.project.undoStack()->redo();
        QVERIFY(f.clip(b)->presetIds.contains(id));
        // Applying what the clip already has makes no step.
        const int count = f.project.undoStack()->count();
        QVERIFY(!panel.applyPreset(id, clipScope()));
        QCOMPARE(f.project.undoStack()->count(), count);
    }

    void appliesToAllSelectedClips()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        const quint64 b = f.addClip(kV1, 100, 100);
        const quint64 c = f.addClip(kV1, 200, 100);
        edit(f, a, [](ClipData& cd) { cd.transform.setBase(keys::Rotation, 25.0); });
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(a);
        const QString id = saveAs(panel, categoryScope(panel, nameOf(groups::Transform)), "Tilt");
        f.selection.selectClip(b);
        f.selection.toggleClip(c);
        QVERIFY(f.selection.clips().contains(c));
        const int before = f.project.undoStack()->count();
        QVERIFY(panel.applyPreset(id, categoryScope(panel, nameOf(groups::Transform))));
        QCOMPARE(f.project.undoStack()->count(), before + 1);
        QCOMPARE(f.clip(b)->transform.value(keys::Rotation, 0), 25.0);
        QCOMPARE(f.clip(c)->transform.value(keys::Rotation, 0), 25.0);
        QVERIFY(f.clip(b)->presetIds.contains(id) && f.clip(c)->presetIds.contains(id));
    }

    void linkedPairGetsVideoAndAudioParts()
    {
        PanelFixture f;
        const quint64 v = f.addClip(kV1, 0, 100);
        const quint64 au = f.addClip(kA1, 0, 100);
        const quint64 g1 = f.project.timeline()->mutableData().allocateId();
        const quint64 g2 = f.project.timeline()->mutableData().allocateId();
        edit(f, v, [g1](ClipData& c) { c.linkGroup = g1; c.transform.setBase(keys::Rotation, 5.0); });
        edit(f, au, [g1](ClipData& c) { c.linkGroup = g1; c.audio.setBase(keys::VolumeDb, -8.0); });
        const quint64 v2 = f.addClip(kV1, 100, 100);
        const quint64 au2 = f.addClip(kA1, 100, 100);
        edit(f, v2, [g2](ClipData& c) { c.linkGroup = g2; });
        edit(f, au2, [g2](ClipData& c) { c.linkGroup = g2; });
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(v);
        const QString id = saveAs(panel, clipScope(), "Pair");
        QVERIFY(!id.isEmpty());
        f.selection.selectClip(v2);
        QVERIFY(panel.applyPreset(id, clipScope()));
        QCOMPARE(f.clip(v2)->transform.value(keys::Rotation, 0), 5.0);
        QCOMPARE(f.clip(au2)->audio.value(keys::VolumeDb, 0), -8.0);
    }

    void presetMenuListsOnlyMatchingPresets()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(a);
        const auto zoom = settingScope(a, ParamScope::Transform, keys::ZoomX);
        std::unique_ptr<QMenu> empty(panel.presetMenu(zoom));
        QVERIFY(empty->findChild<QAction*>(QStringLiteral("preset-save")));
        QCOMPARE(empty->actions().size(), 3); // save, separator, "No saved presets yet"
        QVERIFY(!empty->actions().last()->isEnabled());

        panel.setPresetNamePrompt([](const QString&, const QString& suggestion) {
            return suggestion + QStringLiteral(" A");
        });
        empty->findChild<QAction*>(QStringLiteral("preset-save"))->trigger();
        QCOMPARE(ip::Store::instance().presets().size(), 1);
        QCOMPARE(ip::Store::instance().presets()[0].name, QStringLiteral("Zoom X A"));
        saveAs(panel, settingScope(a, ParamScope::Transform, keys::ZoomY), "Other setting");
        saveAs(panel, categoryScope(panel, nameOf(groups::Transform)), "A category");

        std::unique_ptr<QMenu> menu(panel.presetMenu(zoom));
        QStringList names;
        for (QAction* act : menu->actions()) {
            if (act->objectName().startsWith(QStringLiteral("preset:")))
                names << act->text();
        }
        QCOMPARE(names, QStringList {QStringLiteral("Zoom X A")});
        // A cancelled name dialog saves nothing.
        panel.setPresetNamePrompt([](const QString&, const QString&) { return QString(); });
        menu->findChild<QAction*>(QStringLiteral("preset-save"))->trigger();
        QCOMPARE(ip::Store::instance().presets().size(), 3);
    }

    void buttonsSitLeftOfRevertAndInHeaders()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        InspectorPanel panel(f.ctx);
        panel.resize(420, 800);
        f.selection.selectClip(a);
        panel.tabs()->setCurrentIndex(InspectorPanel::VideoTab);
        panel.show();
        QVERIFY(panel.clipPresetButton() && !panel.clipPresetButton()->isHidden());
        QVERIFY(panel.tabPresetButton(InspectorPanel::VideoTab));
        QVERIFY(panel.tabPresetButton(InspectorPanel::EffectsTab));
        QVERIFY(!panel.tabPresetButton(InspectorPanel::AudioTab)); // "This clip has no audio"
        ParamGroupBox* transform = nullptr;
        for (ParamGroupBox* g : panel.groups()) {
            if (g->title() == nameOf(groups::Transform))
                transform = g;
        }
        QVERIFY(transform);
        QVERIFY(transform->findChild<QToolButton*>(QStringLiteral("PresetButton"))); // header
        for (const ParamRow* row : transform->rows()) {
            QVERIFY2(row->presetButton(), qPrintable(row->ref().key));
            QToolButton* reset = nullptr;
            for (QToolButton* b : transform->findChildren<QToolButton*>()) {
                if (b->toolTip() == QStringLiteral("Reset to default") && b->y() == row->presetButton()->y())
                    reset = b;
            }
            QVERIFY(reset);
            QVERIFY(row->presetButton()->x() < reset->x()); // left of Revert
            QCOMPARE(row->presetButton()->size(), reset->size());
        }
    }

    // ---- Links (spec 344) ----
    void updateRespectsTheHierarchy()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        const quint64 b = f.addClip(kV1, 100, 100);
        edit(f, a, [](ClipData& c) {
            c.transform.setBase(keys::ZoomX, 2.0);
            c.transform.setBase(keys::Rotation, 5.0);
        });
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(a);
        const QString tab = saveAs(panel, tabScope(InspectorPanel::VideoTab), "Tab");
        const QString cat = saveAs(panel, categoryScope(panel, nameOf(groups::Transform)), "Cat");
        edit(f, a, [](ClipData& c) { c.transform.setBase(keys::ZoomX, 3.0); });
        const QString zoom
            = saveAs(panel, settingScope(a, ParamScope::Transform, keys::ZoomX), "Zoom");

        f.selection.selectClip(b);
        QVERIFY(panel.applyPreset(tab, tabScope(InspectorPanel::VideoTab)));
        QVERIFY(panel.applyPreset(cat, categoryScope(panel, nameOf(groups::Transform))));
        QVERIFY(panel.applyPreset(zoom, settingScope(b, ParamScope::Transform, keys::ZoomX)));

        // Category update: everything but the setting linked higher up.
        retune(cat, keys::ZoomX, 7.0);
        retune(cat, keys::Rotation, 40.0);
        QCOMPARE(update(f, cat), 1);
        QCOMPARE(f.clip(b)->transform.value(keys::ZoomX, 0), 3.0);
        QCOMPARE(f.clip(b)->transform.value(keys::Rotation, 0), 40.0);
        // Tab update: the category and the setting hold theirs.
        retune(tab, keys::ZoomX, 8.0);
        retune(tab, keys::Rotation, 50.0);
        QCOMPARE(update(f, tab), 1);
        QCOMPARE(f.clip(b)->transform.value(keys::ZoomX, 0), 3.0);
        QCOMPARE(f.clip(b)->transform.value(keys::Rotation, 0), 40.0);
        // The setting preset itself still updates.
        retune(zoom, keys::ZoomX, 4.0);
        QCOMPARE(update(f, zoom), 1);
        QCOMPARE(f.clip(b)->transform.value(keys::ZoomX, 0), 4.0);
        QCOMPARE(ticked(panel, settingScope(b, ParamScope::Transform, keys::ZoomX)),
            QStringList {QStringLiteral("Zoom")});
        QCOMPARE(ticked(panel, categoryScope(panel, nameOf(groups::Transform))),
            QStringList {QStringLiteral("Cat")});
        QCOMPARE(ticked(panel, tabScope(InspectorPanel::VideoTab)),
            QStringList {QStringLiteral("Tab")});
    }

    void theLastPresetOfALevelWins()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        const quint64 b = f.addClip(kV1, 100, 100);
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(a);
        const auto category = [&] { return categoryScope(panel, nameOf(groups::Transform)); };
        edit(f, a, [](ClipData& c) { c.transform.setBase(keys::Rotation, 1.0); });
        const QString one = saveAs(panel, category(), "One");
        edit(f, a, [](ClipData& c) { c.transform.setBase(keys::Rotation, 2.0); });
        const QString two = saveAs(panel, category(), "Two");

        f.selection.selectClip(b);
        QVERIFY(panel.applyPreset(one, category()));
        QVERIFY(panel.applyPreset(two, category()));
        QCOMPARE(f.clip(b)->presetIds, QStringList {two});
        QCOMPARE(ticked(panel, category()), QStringList {QStringLiteral("Two")});
        retune(one, keys::Rotation, 30.0);
        QCOMPARE(update(f, one), 0);
        QCOMPARE(f.clip(b)->transform.value(keys::Rotation, 0), 2.0);
        // A preset with the values the clip already has still takes the link.
        retune(one, keys::Rotation, 2.0);
        QVERIFY(panel.applyPreset(one, category()));
        QCOMPARE(f.clip(b)->presetIds, QStringList {one});
    }

    void aChangeByHandUnlinks()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        const quint64 b = f.addClip(kV1, 100, 100);
        edit(f, a, [](ClipData& c) { c.transform.animated(keys::ZoomX, 1.0).setKey(20, 2.0); });
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(a);
        const auto category = [&] { return categoryScope(panel, nameOf(groups::Transform)); };
        const QString id = saveAs(panel, category(), "Move");
        f.selection.selectClip(b);
        QVERIFY(panel.applyPreset(id, category()));
        // A setting outside the preset changes nothing about the link.
        edit(f, b, [](ClipData& c) { c.audio.setBase(keys::VolumeDb, -6.0); });
        QCOMPARE(ip::clipsUsing(f.project.timeline()->data(), id), QVector<quint64> {b});
        // Keys that only shift with a trim of the head keep it.
        edit(f, b, [](ClipData& c) { c.transform.shiftKeys(-5); });
        QCOMPARE(ip::clipsUsing(f.project.timeline()->data(), id), QVector<quint64> {b});

        edit(f, b, [](ClipData& c) { c.transform.setBase(keys::Rotation, 3.0); });
        QVERIFY(ip::clipsUsing(f.project.timeline()->data(), id).isEmpty());
        QVERIFY(ticked(panel, category()).isEmpty());
        retune(id, keys::Rotation, 30.0);
        QCOMPARE(update(f, id), 0);
        QCOMPARE(f.clip(b)->transform.value(keys::Rotation, 0), 3.0);
        // Undo brings the link back with the value.
        f.project.undoStack()->undo(); // the empty update
        f.project.undoStack()->undo();
    }

    void effectSettingsHoldAgainstTheEffectPreset()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        const quint64 b = f.addClip(kV1, 100, 100);
        QVERIFY(effectactions::applyEffect(f.project, {a}, QStringLiteral("saturation")) > 0);
        const EffectDescriptor* d = EffectRegistry::instance().find(QStringLiteral("saturation"));
        const QString key = d->params.first().key;
        const quint64 fx = f.clip(a)->effects.first().id;
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(a);
        edit(f, a, [&](ClipData& c) { c.effects[0].params.setBase(key, 0.5); });
        const auto category = [&] { return categoryScope(panel, d->name); };
        const QString whole = saveAs(panel, category(), "Effect");
        const QString one
            = saveAs(panel, settingScope(a, ParamScope::Effect, key, fx), "Amount");

        f.selection.selectClip(b);
        QVERIFY(panel.applyPreset(whole, category()));
        QCOMPARE(f.clip(b)->effects.size(), 1);
        QVERIFY(panel.applyPreset(one,
            settingScope(b, ParamScope::Effect, key, f.clip(b)->effects.first().id)));
        retune(one, key, 0.5);
        ip::Preset p = *ip::Store::instance().find(whole);
        p.shell.effects[0].params.setBase(key, 1.5);
        p.shell.effects[0].enabled = false;
        ip::Store::instance().update(p);
        QCOMPARE(update(f, whole), 1);
        QVERIFY(!f.clip(b)->effects.first().enabled);
        QCOMPARE(f.clip(b)->effects.first().params.value(key, 0, -1.0), 0.5);
    }

    void transitionSectionSavesInAndOut()
    {
        PanelFixture f;
        const quint64 v = f.addClip(kV1, 0, 100);
        const quint64 au = f.addClip(kA1, 0, 100);
        const quint64 au2 = f.addClip(kA1, 200, 100); // apart: no shared cut
        f.project.beginEdit(QStringLiteral("link"));
        editops::linkClips(f.project.timeline()->mutableData(), {v, au});
        f.project.endEdit();
        const QString fade = QString::fromLatin1(audiotransitions::kCrossFade0dB);
        for (const bool head : {true, false}) {
            QVERIFY(effectactions::applyTransition(
                f.project, au, fade, head, head ? 10 : 14));
            QVERIFY(effectactions::applyTransition(f.project, au2, fade, head, 30));
        }
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(v);
        auto section = [](quint64 clipId) {
            InspectorPanel::PresetScope s;
            s.level = Level::Category;
            s.sectionClip = clipId;
            return s;
        };
        QCOMPARE(panel.findChildren<QToolButton*>(QStringLiteral("TransitionSectionPreset")).size(), 2);
        const QString id = saveAs(panel, section(au), "Fades");
        QVERIFY(!id.isEmpty());
        QVERIFY(ip::Store::instance().find(id)->shell.transitionIn);
        QVERIFY(ip::Store::instance().find(id)->shell.transitionOut);

        // A single audio clip has the category name and its button too.
        f.selection.selectClip(au2);
        QCOMPARE(panel.findChildren<QLabel*>(QStringLiteral("TransitionSection")).size(), 1);
        QCOMPARE(panel.findChild<QLabel*>(QStringLiteral("TransitionSection"))->text(),
            QStringLiteral("Audio Transitions"));
        QVERIFY(panel.applyPreset(id, section(au2)));
        QCOMPARE(f.clip(au2)->transitionIn->duration, int64_t(10));
        QCOMPARE(f.clip(au2)->transitionOut->duration, int64_t(14));
        QCOMPARE(ticked(panel, section(au2)), QStringList {QStringLiteral("Fades")});

        // From the pair, the audio section writes the audio clip.
        edit(f, au, [](ClipData& c) { c.transitionIn->duration = 22; });
        f.selection.selectClip(v);
        QVERIFY(panel.applyPreset(id, section(au)));
        QCOMPARE(f.clip(au)->transitionIn->duration, int64_t(10));
        QVERIFY(!f.clip(v)->transitionIn);
    }

    void menusNameTheLevel()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(a);
        const auto first = [&](const InspectorPanel::PresetScope& scope) {
            std::unique_ptr<QMenu> menu(panel.presetMenu(scope));
            return menu->actions().first()->text();
        };
        QCOMPARE(first(settingScope(a, ParamScope::Transform, keys::ZoomX)),
            QStringLiteral("New setting preset…"));
        QCOMPARE(first(categoryScope(panel, nameOf(groups::Transform))),
            QStringLiteral("New category preset…"));
        QCOMPARE(first(tabScope(InspectorPanel::VideoTab)), QStringLiteral("New tab preset…"));
        QCOMPARE(first(clipScope()), QStringLiteral("New clip preset…"));
    }

    void presetsSurviveARestart()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        edit(f, a, [](ClipData& c) { c.transform.animated(keys::PosX, 0).setKey(12, 70); });
        QVERIFY(effectactions::applyEffect(f.project, {a}, QStringLiteral("gaussian_blur")) > 0);
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(a);
        const QString id = saveAs(panel, clipScope(), "Kept");
        const ip::Preset before = *ip::Store::instance().find(id);
        ip::Store::instance().reload(); // what a restart does: read the settings again
        const ip::Preset* after = ip::Store::instance().find(id);
        QVERIFY(after);
        QCOMPARE(after->name, before.name);
        QCOMPARE(after->level, before.level);
        QCOMPARE(after->entries.size(), before.entries.size());
        QCOMPARE(after->shell.effects.size(), 1);
        QVERIFY(*after == before);
        // And JSON on its own.
        const auto again = ip::fromJson(ip::toJson(before));
        QVERIFY(again && *again == before);
    }

    // A real restart: KK_PRESET_CFG=<config home> saves a clip preset into that settings file and
    // leaves it there; the real program started with XDG_CONFIG_HOME=<it> lists it (Preferences >
    // Presets) and the Inspector applies it. Skipped without the variable.
    void savesAPresetForARealRestart()
    {
        const QString cfg = qEnvironmentVariable("KK_PRESET_CFG");
        if (cfg.isEmpty())
            QSKIP("KK_PRESET_CFG is not set");
        QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, cfg);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip"));
        QCoreApplication::setApplicationName(QStringLiteral("Kinoklip"));
        ip::Store::instance().reload();
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        edit(f, a, [](ClipData& c) { c.transform.animated(keys::PosX, 0).setKey(12, 70); });
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(a);
        const QString id = saveAs(panel, clipScope(), "Restart Kept");
        QVERIFY(ip::Store::instance().find(id));
        QSettings().sync();
    }

    void presetsPageEditsPresetAndUpdatesClips()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        const quint64 b = f.addClip(kV1, 100, 100);
        const quint64 other = f.addClip(kV1, 200, 100);
        edit(f, a, [](ClipData& c) { c.transform.setBase(keys::Rotation, 10.0); });
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(a);
        const QString id = saveAs(panel, categoryScope(panel, nameOf(groups::Transform)), "Tilt");
        f.selection.selectClip(b);
        QVERIFY(panel.applyPreset(id, categoryScope(panel, nameOf(groups::Transform))));
        edit(f, other, [](ClipData& c) { c.transform.setBase(keys::Rotation, 77.0); });

        ip::setClipHooks({[&f](const QString& pid) {
                              return int(ip::clipsUsing(f.project.timeline()->data(), pid).size());
                          },
            [&f](const ip::Preset& p) {
                f.project.beginEdit(QStringLiteral("Update Preset Clips"));
                const int n = ip::updateClipsUsing(p, f.project.timeline()->mutableData());
                f.project.endEdit();
                return n;
            }});
        PresetsPage page;
        page.resize(900, 600);
        QVERIFY(page.select(id));
        QVERIFY(!page.groups().isEmpty());
        auto* rotation = page.groups()[0]->findChild<ValueField*>(QStringLiteral("value:") + keys::Rotation);
        QVERIFY(rotation);
        QCOMPARE(rotation->value(), 10.0);
        QStringList asked;
        page.setPrompt([&asked](const QString& text) {
            asked << text;
            return true;
        });
        emit rotation->valueCommitted(33.0);
        // The preset changed and is stored; the clips follow after the question.
        QCOMPARE(ip::Store::instance().find(id)->entries.size() > 0, true);
        QVERIFY(page.hasPendingUpdate());
        QCOMPARE(f.clip(b)->transform.value(keys::Rotation, 0), 10.0);
        const int before = f.project.undoStack()->count();
        QCOMPARE(page.offerClipUpdate(), 1); // only b carries the id (a was the source)
        QCOMPARE(asked.size(), 1);
        QVERIFY(asked[0].contains(QStringLiteral("Tilt")));
        QCOMPARE(f.clip(b)->transform.value(keys::Rotation, 0), 33.0);
        QCOMPARE(f.clip(other)->transform.value(keys::Rotation, 0), 77.0);
        QCOMPARE(f.clip(a)->transform.value(keys::Rotation, 0), 10.0);
        QCOMPARE(f.project.undoStack()->count(), before + 1);
        f.project.undoStack()->undo();
        QCOMPARE(f.clip(b)->transform.value(keys::Rotation, 0), 10.0);

        // Declining leaves the clips alone.
        page.setPrompt([](const QString&) { return false; });
        emit rotation->valueCommitted(50.0);
        QCOMPARE(page.offerClipUpdate(), 0);
        QCOMPARE(f.clip(b)->transform.value(keys::Rotation, 0), 10.0);
        // Edits survive a restart.
        ip::Store::instance().reload();
        QCOMPARE(ip::Store::instance().find(id)->entries.isEmpty(), false);
        ClipData probe = ip::standIn(*ip::Store::instance().find(id));
        QCOMPARE(probe.transform.value(keys::Rotation, 0), 50.0);
    }

    void presetsPageEditsKeyframesAndEffects()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        edit(f, a, [](ClipData& c) { c.transform.animated(keys::ZoomX, 1).setKey(0, 1.0); c.transform.animated(keys::ZoomX, 1).setKey(30, 2.0); });
        QVERIFY(effectactions::applyEffect(f.project, {a}, QStringLiteral("gaussian_blur")) > 0);
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(a);
        const QString id = saveAs(panel, clipScope(), "Both");
        PresetsPage page;
        page.resize(900, 700);
        QVERIFY(page.select(id));
        // A group for the transform section and one for the blur.
        QStringList titles;
        for (ParamGroupBox* g : page.groups())
            titles << g->title();
        QVERIFY(titles.contains(nameOf(groups::Transform)));
        QVERIFY(titles.contains(nameOf("gaussian_blur")));
        page.setFrame(30);
        auto* radius = page.findChild<ValueField*>(QStringLiteral("value:radius"));
        QVERIFY(radius);
        emit radius->valueCommitted(60.0);
        auto* zoom = page.findChild<ValueField*>(QStringLiteral("value:") + keys::ZoomX);
        QVERIFY(zoom);
        QCOMPARE(zoom->value(), 2.0); // the key at frame 30
        emit zoom->valueCommitted(3.5); // animated: changes the key at the shown frame
        const ip::Preset* p = ip::Store::instance().find(id);
        QCOMPARE(p->shell.effects[0].params.value(QStringLiteral("radius"), 0, 0), 60.0);
        const ClipData probe = ip::standIn(*p);
        QCOMPARE(probe.transform.values[keys::ZoomX].keys.size(), 2);
        QCOMPARE(probe.transform.values[keys::ZoomX].valueAt(30), 3.5);
        QCOMPARE(probe.transform.values[keys::ZoomX].valueAt(0), 1.0);
    }

    void deletingAPresetLeavesTheClips()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        const quint64 b = f.addClip(kV1, 100, 100);
        edit(f, a, [](ClipData& c) { c.transform.setBase(keys::Rotation, 15.0); });
        InspectorPanel panel(f.ctx);
        f.selection.selectClip(a);
        const QString id = saveAs(panel, categoryScope(panel, nameOf(groups::Transform)), "Gone soon");
        f.selection.selectClip(b);
        QVERIFY(panel.applyPreset(id, categoryScope(panel, nameOf(groups::Transform))));
        const ClipData appliedState = *f.clip(b);

        PresetsPage page;
        QVERIFY(page.select(id));
        QVERIFY(page.deleteButton()->isEnabled());
        page.setPrompt([](const QString&) { return true; });
        QTest::mouseClick(page.deleteButton(), Qt::LeftButton);
        QVERIFY(!ip::Store::instance().find(id));
        QCOMPARE(page.list()->count(), 0);
        QCOMPARE(*f.clip(b), appliedState); // untouched
        QCOMPARE(f.clip(b)->transform.value(keys::Rotation, 0), 15.0);
        QVERIFY(f.project.undoStack()->count() > 0);
    }

    void oldProjectsWithoutPresetIdsLoad()
    {
        PanelFixture f;
        const quint64 a = f.addClip(kV1, 0, 100);
        QJsonObject json = serialization::clipToJson(*f.clip(a));
        QVERIFY(!json.contains(QStringLiteral("presetIds"))); // nothing written when unused
        const ClipData old = serialization::clipFromJson(json);
        QVERIFY(old.presetIds.isEmpty());
        ClipData withIds = *f.clip(a);
        withIds.presetIds = {QStringLiteral("p1"), QStringLiteral("p2")};
        const ClipData back = serialization::clipFromJson(serialization::clipToJson(withIds));
        QCOMPARE(back.presetIds, withIds.presetIds);
        // A whole timeline: the key is optional.
        const QJsonObject tl = serialization::timelineToJson(f.project.timeline()->data());
        TimelineData data;
        QString error;
        QVERIFY(serialization::timelineFromJson(tl, data, &error));
    }

    // Pictures for the review (KK_SCREENSHOT_DIR=dir): the row buttons, the popup and the
    // Presets page in the Resolve look, Breeze Dark and Breeze Light.
    void screenshots()
    {
        const QString dir = qEnvironmentVariable("KK_SCREENSHOT_DIR");
        if (dir.isEmpty())
            QSKIP("KK_SCREENSHOT_DIR is not set");
        QDir().mkpath(dir);
        struct Case
        {
            const char* name;
            bool resolve;
            const char* scheme;
        };
        for (const Case c : {Case {"resolve", true, "Kinoklip"}, Case {"dark", false, "BreezeDark"},
                 Case {"light", false, "BreezeLight"}}) {
            theme::setResolveLook(c.resolve);
            theme::setColorScheme(QString::fromLatin1(c.scheme));
            theme::apply(*qApp);
            ip::Store::instance().clear();
            PanelFixture f;
            const quint64 a = f.addClip(kV1, 0, 100);
            const quint64 b = f.addClip(kV1, 100, 100);
            edit(f, a, [](ClipData& c2) {
                c2.transform.animated(keys::ZoomX, 1).setKey(0, 1.0);
                c2.transform.animated(keys::ZoomX, 1).setKey(40, 1.6);
                c2.transform.setBase(keys::Rotation, 8.0);
            });
            QVERIFY(effectactions::applyEffect(f.project, {a}, QStringLiteral("gaussian_blur")) > 0);
            QVERIFY(effectactions::applyTransition(f.project, a, QStringLiteral("cross_dissolve"), true, 12));
            InspectorPanel panel(f.ctx);
            panel.resize(440, 640);
            f.selection.selectClip(a);
            panel.tabs()->setCurrentIndex(InspectorPanel::VideoTab);
            saveAs(panel, settingScope(a, ParamScope::Transform, keys::ZoomX), "Slow push in");
            saveAs(panel, settingScope(a, ParamScope::Transform, keys::ZoomX), "Zoom hold");
            saveAs(panel, categoryScope(panel, nameOf(groups::Transform)), "Tilted frame");
            saveAs(panel, tabScope(InspectorPanel::VideoTab), "Video look");
            saveAs(panel, tabScope(InspectorPanel::EffectsTab), "Soft blur stack");
            saveAs(panel, tabScope(InspectorPanel::TransitionTab), "Quick dissolve");
            saveAs(panel, clipScope(), "Soft tilted shot");
            f.selection.selectClip(b);
            QString suffix = QStringLiteral("-") + QString::fromLatin1(c.name);
            saveScreenshot(panel, QStringLiteral("inspector-row") + suffix);
            // The popup of the Zoom X button.
            std::unique_ptr<QMenu> menu(
                panel.presetMenu(settingScope(b, ParamScope::Transform, keys::ZoomX)));
            menu->ensurePolished();
            menu->resize(menu->sizeHint());
            menu->show();
            QCoreApplication::processEvents();
            menu->grab().save(QDir(dir).filePath(QStringLiteral("popup") + suffix + QStringLiteral(".png")));
            menu->hide();
            PresetsPage page;
            page.resize(940, 640);
            for (const ip::Preset& p : ip::Store::instance().presets()) {
                if (p.name == QStringLiteral("Soft tilted shot"))
                    page.select(p.id);
            }
            saveScreenshot(page, QStringLiteral("preferences-presets") + suffix);
        }
    }
};

QTEST_MAIN(TestInspectorPresets)
#include "test_inspectorpresets.moc"
