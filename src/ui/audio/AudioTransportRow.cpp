// SPDX-License-Identifier: GPL-3.0-or-later
// AudioTransportRow and AudioToolRow implementation.
#include "ui/audio/AdrPanel.h"
#include "ui/audio/AudioTransportRow.h"

#include "core/Project.h"
#include "core/Timeline.h"
#include "ui/audio/AutomationBar.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/Icons.h"
#include "ui/common/SchemeColors.h"
#include "ui/common/TimecodeFormat.h"
#include "ui/common/UiFonts.h"
#include "ui/timeline/TimelineLayout.h"

#include <QAction>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include "playback/Metronome.h"
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QMenu>
#include <QSlider>
#include <QSpinBox>
#include <cmath>
#include <QCoreApplication>
#include <QToolButton>
#include <QVBoxLayout>

namespace kk {

namespace {

constexpr int kIconSize = 22;
constexpr int kButtonSize = 30;
constexpr int kToolRowHeight = 51; ///< R21: 294..344 incl. the bottom line; the ruler then starts at y = 345 like the mixer title

/// A widget with a flat fill and one-pixel hairlines (top and bottom) in the chrome colours.
class FlatRow : public QWidget
{
public:
    FlatRow(bool bottomLine, QWidget* parent = nullptr, bool topLine = true)
        : QWidget(parent)
        , m_bottom(bottomLine)
        , m_top(topLine)
    {
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const SchemeColors& sc = schemeColors();
        QPainter p(this);
        p.fillRect(rect(), sc.chromePanelTitle);
        if (m_top)
            p.fillRect(QRect(0, 0, width(), 1), sc.chromeSeparator);
        if (m_bottom)
            p.fillRect(QRect(0, height() - 1, width(), 1), sc.chromeSeparator);
    }

private:
    bool m_bottom;
    bool m_top;
};

QToolButton* actionButton(QWidget* parent, const AppContext& ctx, const char* id)
{
    if (!ctx.actions || !ctx.actions->contains(QLatin1String(id)))
        return nullptr;
    auto* b = new QToolButton(parent);
    b->setObjectName(QStringLiteral("AudioButton_") + QLatin1String(id));
    b->setDefaultAction(ctx.actions->action(QLatin1String(id)));
    b->setAutoRaise(true);
    b->setFocusPolicy(Qt::NoFocus);
    b->setIconSize(QSize(kIconSize, kIconSize));
    b->setToolButtonStyle(Qt::ToolButtonIconOnly);
    b->setProperty("kkFrameless", true); // no plate: the icon alone, lit while on
    b->setFixedSize(kButtonSize, kButtonSize);
    return b;
}

/// Tempo, bar and level of the metronome; applied while they are changed.
void editMetronome(QWidget* parent)
{
    const auto tr = [](const char* text) {
        return QCoreApplication::translate("kk::AudioTransportRow", text);
    };
    Metronome& m = Metronome::shared();
    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("MetronomeDialog"));
    dialog.setWindowTitle(tr("Metronome"));
    auto* form = new QFormLayout(&dialog);
    auto* tempo = new QDoubleSpinBox(&dialog);
    tempo->setObjectName(QStringLiteral("metronomeBpm"));
    tempo->setRange(Metronome::kMinBpm, Metronome::kMaxBpm);
    tempo->setValue(m.bpm());
    auto* beats = new QSpinBox(&dialog);
    beats->setObjectName(QStringLiteral("metronomeBeats"));
    beats->setRange(1, Metronome::kMaxBeats);
    beats->setValue(m.beatsPerBar());
    auto* level = new QSlider(Qt::Horizontal, &dialog);
    level->setObjectName(QStringLiteral("metronomeLevel"));
    level->setRange(0, 100);
    level->setValue(int(std::lround(m.level() * 100)));
    form->addRow(tr("Beats per minute"), tempo);
    form->addRow(tr("Beats per bar"), beats);
    form->addRow(tr("Level"), level);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    form->addRow(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(tempo, &QDoubleSpinBox::valueChanged, &dialog,
        [&m](double v) { m.setBpm(v); });
    QObject::connect(beats, &QSpinBox::valueChanged, &dialog,
        [&m](int v) { m.setBeatsPerBar(v); });
    QObject::connect(level, &QSlider::valueChanged, &dialog,
        [&m](int v) { m.setLevel(v / 100.0); });
    dialog.exec();
    m.save();
}

} // namespace

AudioTransportRow::AudioTransportRow(AppContext& ctx, MixerController* mixer, QWidget* parent)
    : QWidget(parent)
    , m_ctx(ctx)
{
    setObjectName(QStringLiteral("AudioTransportRow"));
    setFixedHeight(kHeight);
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto* row = new FlatRow(true, nullptr, false); // the splitter handle above draws the top line
    outer->addWidget(row);
    auto* h = new QHBoxLayout(row);
    h->setContentsMargins(0, 1, 8, 1);
    h->setSpacing(0);

    m_timecode = new QLabel(timecode::format(0, Rational {}));
    m_timecode->setObjectName(QStringLiteral("AudioTimecode"));
    m_timecode->setAlignment(Qt::AlignCenter);
    m_timecode->setFixedWidth(AudioTransportRow::kHeaderColumnWidth);
    m_timecode->setToolTip(tr("Current timecode"));
    uifonts::bindLabel(m_timecode, uifonts::Role::Timecode);
    {
        // White on the dark scheme (black on a light one), brighter than the other labels.
        QPalette pal = m_timecode->palette();
        pal.setColor(QPalette::WindowText, schemeColors().dark ? Qt::white : Qt::black);
        m_timecode->setPalette(pal);
    }
    h->addWidget(m_timecode);

    m_name = new QLabel;
    m_name->setObjectName(QStringLiteral("AudioTimelineName"));
    m_name->setContentsMargins(40, 0, 0, 0);
    uifonts::bindLabel(m_name, uifonts::Role::Small);
    h->addWidget(m_name);
    h->addStretch(1);

    auto* buttons = new QHBoxLayout;
    buttons->setSpacing(6);
    // Plain buttons that trigger the registry commands (the shuttle commands have no icon of
    // their own: rewind and fast forward use the double chevrons).
    struct Entry
    {
        const char* id;
        const char* icon; ///< icon name; null = the action's own
    };
    const Entry entries[] = {{"transport.shuttle_reverse", "prev_edit"},
        {"transport.shuttle_forward", "next_edit"}, {"transport.play_pause", nullptr},
        {"transport.shuttle_stop", nullptr}, {"transport.record", nullptr},
        {"transport.loop", nullptr}};
    for (const Entry& e : entries) {
        QToolButton* b = actionButton(row, ctx, e.id);
        if (!b)
            continue;
        if (e.icon) {
            // A plain button (not the action's default one) so it keeps this icon.
            QAction* action = ctx.actions->action(QLatin1String(e.id));
            delete b;
            b = new QToolButton(row);
            b->setObjectName(QStringLiteral("AudioButton_") + QLatin1String(e.id));
            b->setAutoRaise(true);
            b->setFocusPolicy(Qt::NoFocus);
            b->setIconSize(QSize(kIconSize, kIconSize));
            b->setFixedSize(kButtonSize, kButtonSize);
            b->setProperty("kkFrameless", true);
            b->setIcon(icon(QLatin1String(e.icon)));
            b->setToolTip(action->toolTip());
            connect(b, &QToolButton::clicked, action, &QAction::trigger);
            connect(action, &QAction::changed, b, [b, action] { b->setToolTip(action->toolTip()); });
        }
        buttons->addWidget(b);
    }
    if (ctx.voiceOver) {
        auto* adr = new QToolButton(row);
        adr->setObjectName(QStringLiteral("AudioAdrButton"));
        adr->setText(tr("ADR"));
        adr->setToolTip(tr("Cue list for re-recording dialogue"));
        adr->setAutoRaise(true);
        adr->setFocusPolicy(Qt::NoFocus);
        connect(adr, &QToolButton::clicked, adr, [&ctx, adr] {
            openAdrPanel(ctx, adr->window());
        });
        buttons->addWidget(adr);
    }
    {
        // Metronome: clicks on the beats while the timeline plays; never exported.
        Metronome::shared().load();
        auto* click = new QToolButton(row);
        click->setObjectName(QStringLiteral("AudioMetronomeButton"));
        click->setText(tr("Click"));
        click->setToolTip(tr("Metronome: clicks on the beats while the timeline plays"));
        click->setCheckable(true);
        click->setChecked(Metronome::shared().on());
        click->setAutoRaise(true);
        click->setFocusPolicy(Qt::NoFocus);
        click->setPopupMode(QToolButton::MenuButtonPopup);
        auto* menu = new QMenu(click);
        menu->addAction(tr("Metronome Settings…"), click,
            [click] { editMetronome(click->window()); });
        click->setMenu(menu);
        connect(click, &QToolButton::toggled, click,
            [](bool on) { Metronome::shared().setOn(on); });
        buttons->addWidget(click);
    }
    if (ctx.actions && ctx.actions->contains(QStringLiteral("view.toggle_sound_library"))) {
        auto* library = new QToolButton(row);
        library->setObjectName(QStringLiteral("AudioSoundLibraryButton"));
        library->setDefaultAction(
            ctx.actions->action(QStringLiteral("view.toggle_sound_library")));
        library->setAutoRaise(true);
        library->setFocusPolicy(Qt::NoFocus);
        buttons->addWidget(library);
    }
    h->addLayout(buttons);
    h->addStretch(1);

    m_automation = new AutomationBar(mixer);
    h->addWidget(m_automation);

    if (ctx.project && ctx.project->timeline()) {
        connect(ctx.project->timeline(), &Timeline::playheadChanged, this,
            &AudioTransportRow::refreshTimecode);
        connect(ctx.project->timeline(), &Timeline::changed, this,
            &AudioTransportRow::refreshTimecode);
    }
    refreshTimecode();
}

void AudioTransportRow::refreshTimecode()
{
    if (!m_ctx.project || !m_ctx.project->timeline())
        return;
    const Timeline* t = m_ctx.project->timeline();
    m_timecode->setText(timecode::formatRecord(t->playhead(), t->data()));
    m_name->setText(t->data().name);
}

AudioToolRow::AudioToolRow(AppContext& ctx, QWidget* parent)
    : QWidget(parent)
    , m_ctx(ctx)
{
    setObjectName(QStringLiteral("AudioToolRow"));
    setFixedHeight(kToolRowHeight);
    auto* outer = new QHBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    // Left: the in and out timecodes in boxes as wide as the track headers.
    auto* marks = new FlatRow(true, nullptr, false);
    marks->setFixedWidth(AudioTransportRow::kHeaderColumnWidth);
    auto* mv = new QVBoxLayout(marks);
    mv->setContentsMargins(0, 1, 0, 0);
    mv->setSpacing(0);
    auto makeMark = [&](const QString& iconName, const QString& tip, QLabel*& label) {
        auto* line = new QWidget;
        auto* lh = new QHBoxLayout(line);
        lh->setContentsMargins(14, 0, 8, 0);
        auto* ic = new QLabel;
        ic->setPixmap(icon(iconName).pixmap(QSize(16, 16)));
        ic->setFixedWidth(30);
        label = new QLabel;
        label->setToolTip(tip);
        uifonts::bindLabel(label, uifonts::Role::Body);
        lh->addWidget(ic);
        lh->addWidget(label, 1);
        lh->addStretch(0);
        mv->addWidget(line, 1);
    };
    makeMark(QStringLiteral("mark_in"), tr("In point"), m_in);
    makeMark(QStringLiteral("mark_out"), tr("Out point"), m_out);
    outer->addWidget(marks);

    auto* tools = new FlatRow(true, nullptr, false);
    outer->addWidget(tools, 1);
    auto* h = new QHBoxLayout(tools);
    // The icons sit in the upper 50 px of the row; the rest is the ruler's top part.
    h->setContentsMargins(14, 1, 14, 14);
    h->setSpacing(18);
    auto add = [&](const char* id) {
        if (QToolButton* b = actionButton(tools, ctx, id))
            h->addWidget(b);
    };
    add("timeline.zoom_fit");
    h->addStretch(1);
    for (const char* id : {"tool.select", "tool.trim", "tool.blade", "timeline.snapping",
             "timeline.linked_selection", "mark.add_marker"})
        add(id);
    h->addStretch(1);

    if (ctx.project && ctx.project->timeline()) {
        connect(ctx.project->timeline(), &Timeline::changed, this, &AudioToolRow::refreshMarks);
    }
    refreshMarks();
}

void AudioToolRow::refreshMarks()
{
    if (!m_ctx.project || !m_ctx.project->timeline())
        return;
    const TimelineData& d = m_ctx.project->timeline()->data();
    const int64_t in = d.markIn >= 0 ? d.markIn : 0;
    const int64_t out = d.markOut > 0 ? d.markOut : d.duration();
    m_in->setText(timecode::formatRecord(in, d));
    m_out->setText(timecode::formatRecord(out, d));
}

} // namespace kk
