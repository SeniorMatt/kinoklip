// SPDX-License-Identifier: GPL-3.0-or-later
// CompTimeRuler and CompTransport implementation.
#include "ui/comp/CompTransport.h"

#include "core/Project.h"
#include "core/Timeline.h"
#include "playback/PlaybackEngine.h"
#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/Icons.h"
#include "ui/common/Metrics.h"
#include "ui/common/SchemeColors.h"
#include "ui/common/StyleTokens.h"
#include "ui/common/TimecodeFormat.h"
#include "ui/common/UiFonts.h"
#include "ui/comp/CompSession.h"
#include "ui/comp/CompViewOptions.h"

#include <QGridLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLinearGradient>
#include <QPointer>
#include <QVBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QSettings>
#include <QSignalBlocker>
#include <QToolButton>

#include <algorithm>
#include <cmath>

namespace kk {

namespace {
constexpr int kRulerHeight = 32;   ///< ruler incl. its bottom line (Resolve 21 at 1920x1080)
constexpr int kRangeBarHeight = 18; ///< the range bar under the ruler
constexpr int kButtonRowHeight = 33;///< play buttons and frame fields, incl. the line above
constexpr double kRulerMarginPx = 8.0; ///< space left / right of frame 0 / the last frame
constexpr int kOldRulerHeight = 26;
constexpr double kOldMinLabelSpacingPx = 70.0; ///< before the Resolve look
constexpr double kMinLabelSpacingPx = 24.0; ///< frame numbers at least this far apart (Resolve: 5 frames of a 300-frame clip)

/// A read-only value well ("0.0", "299.0"): the dark field with a hairline of Resolve's frame
/// boxes next to the play buttons.
class FieldLabel : public QLabel
{
public:
    explicit FieldLabel(QWidget* parent = nullptr)
        : QLabel(parent)
    {
        setAlignment(Qt::AlignCenter);
        setFixedSize(48, 20);
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        QPainter p(this);
        const style::Colors c = style::colors(palette());
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(c.border, 1));
        p.setBrush(c.well);
        p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
        QLabel::paintEvent(event);
    }
};

/// The slim bar under the ruler: a rounded track over the whole clip range; a click or drag on
/// it moves the playhead like the ruler does.
class CompRangeBar : public QWidget
{
public:
    explicit CompRangeBar(CompSession* session, QWidget* parent = nullptr)
        : QWidget(parent)
        , m_session(session)
    {
        setObjectName(QStringLiteral("CompRangeBar"));
        setFixedHeight(kRangeBarHeight);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const SchemeColors& sc = schemeColors();
        const QRectF track(4, (height() - 8) / 2.0, width() - 8, 8);
        p.setPen(Qt::NoPen);
        p.setBrush(mixColors(sc.window, sc.text, 0.30));
        p.drawRoundedRect(track, 4, 4);
        p.setBrush(mixColors(sc.window, sc.text, 0.18));
        p.drawEllipse(QPointF(track.left() + 4, track.center().y()), 3.0, 3.0);
    }
    void mousePressEvent(QMouseEvent* e) override { seek(e->position().x()); }
    void mouseMoveEvent(QMouseEvent* e) override
    {
        if (e->buttons() & Qt::LeftButton)
            seek(e->position().x());
    }

private:
    void seek(double x)
    {
        const int64_t count = m_session ? m_session->compFrameCount() : 0;
        if (count <= 1 || width() < 10)
            return;
        const double f = std::round((x - 4) / double(width() - 8) * double(count - 1));
        m_session->seekCompFrame(std::clamp<int64_t>(int64_t(f), 0, count - 1));
    }
    QPointer<CompSession> m_session;
};

} // namespace

// ---- CompTimeRuler ----

CompTimeRuler::CompTimeRuler(CompSession* session, QWidget* parent)
    : QWidget(parent)
    , m_session(session)
{
    setObjectName(QStringLiteral("CompTimeRuler"));
    setMinimumHeight(style::resolveLook() ? kRulerHeight : kOldRulerHeight);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(session, &CompSession::compositionChanged, this, qOverload<>(&QWidget::update));
    connect(session, &CompSession::selectionChanged, this, qOverload<>(&QWidget::update));
    connect(session, &CompSession::clipChanged, this, qOverload<>(&QWidget::update));
}

QSize CompTimeRuler::sizeHint() const
{
    return QSize(400, style::resolveLook() ? kRulerHeight : kOldRulerHeight);
}

double CompTimeRuler::xForFrame(int64_t frame) const
{
    const int64_t count = m_session ? std::max<int64_t>(1, m_session->compFrameCount()) : 1;
    const double usable = std::max(1.0, width() - 2 * kRulerMarginPx);
    return kRulerMarginPx + usable * (count > 1 ? double(frame) / double(count - 1) : 0.0);
}

int64_t CompTimeRuler::frameAt(double x) const
{
    const int64_t count = m_session ? m_session->compFrameCount() : 0;
    if (count <= 1)
        return 0;
    const double usable = std::max(1.0, width() - 2 * kRulerMarginPx);
    const double f = std::round((x - kRulerMarginPx) / usable * double(count - 1));
    return std::clamp<int64_t>(int64_t(f), 0, count - 1);
}

QVector<int64_t> CompTimeRuler::keyFrames() const
{
    QVector<int64_t> out;
    if (!m_session)
        return out;
    const CompNode* n = m_session->composition().node(m_session->currentNode());
    if (!n)
        return out;
    for (const AnimatedValue& v : n->params.values)
        for (const Keyframe& k : v.keys)
            out.append(k.frame);
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

void CompTimeRuler::paintEvent(QPaintEvent*)
{
    const SchemeColors& sc = schemeColors();
    QPainter p(this);
    const bool r21 = style::resolveLook();
    if (!r21) {
        p.fillRect(rect(), sc.ruler);
    } else {
    // Resolve's ruler: a band that is darker at the top and fades into the panel colour.
    QLinearGradient band(0, 0, 0, 16);
    band.setColorAt(0, mixColors(sc.window, QColor(Qt::black), 0.4));
    band.setColorAt(1, sc.window);
    p.fillRect(rect(), sc.window);
    p.fillRect(QRect(0, 0, width(), 16), band);
    }
    p.setPen(sc.line);
    p.drawLine(0, height() - 1, width(), height() - 1);
    if (!m_session || !m_session->clipId())
        return;
    const int64_t count = m_session->compFrameCount();
    // Label every n frames, n a 1-2-5 step that keeps labels kMinLabelSpacingPx apart.
    const double pxPerFrame
        = count > 1 ? (width() - 2 * kRulerMarginPx) / double(count - 1) : width();
    int64_t step = 1;
    for (int64_t m = 1;; m *= 10) {
        const int64_t candidates[] = {m, 2 * m, 5 * m};
        bool found = false;
        for (int64_t c : candidates) {
            if (c * pxPerFrame >= (style::resolveLook() ? kMinLabelSpacingPx : kOldMinLabelSpacingPx)) {
                step = c;
                found = true;
                break;
            }
        }
        if (found || m > count)
            break;
    }
    QFont numbers = r21 ? uifonts::font(uifonts::Role::Ruler, font()) : font();
    if (r21)
        p.setFont(numbers);
    else
        p.setPen(sc.textDim);
    const QFontMetrics fm(numbers);
    for (int64_t f = 0; f < count; f += step) {
        if (!r21) {
            const double ox = xForFrame(f);
            p.drawLine(QPointF(ox, height() - 8), QPointF(ox, height() - 1));
            p.drawText(QPointF(ox + 3, fm.ascent() + 2), QString::number(f));
            continue;
        }
        const double x = std::round(xForFrame(f));
        // The tick fades out towards the bottom, like a hairline in a mist.
        QLinearGradient tick(0, 2, 0, height() - 4);
        tick.setColorAt(0, mixColors(sc.window, sc.text, 0.42));
        tick.setColorAt(1, withAlpha(sc.window, 0));
        p.setPen(QPen(QBrush(tick), 1));
        p.drawLine(QPointF(x + 0.5, 2), QPointF(x + 0.5, height() - 4));
        p.setPen(mixColors(sc.window, sc.text, 0.5));
        p.drawText(QPointF(x + 5, 2 + fm.ascent() + 4), QString::number(f));
    }
    // Keyframe ticks of the current node.
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(sc.keyframe);
    for (int64_t f : keyFrames()) {
        if (f < 0 || f >= count)
            continue;
        const QPointF c(xForFrame(f), height() - (r21 ? 8 : 6));
        p.drawPolygon(QPolygonF(
            {c + QPointF(0, -4), c + QPointF(4, 0), c + QPointF(0, 4), c + QPointF(-4, 0)}));
    }
    // Playhead.
    const double x = xForFrame(m_session->compFrame());
    p.setPen(QPen(sc.playhead, r21 ? 2 : 1.5));
    p.drawLine(QPointF(x, 0), QPointF(x, r21 ? height() - 1 : height()));
}

void CompTimeRuler::mousePressEvent(QMouseEvent* event)
{
    if (m_session && event->button() == Qt::LeftButton)
        m_session->seekCompFrame(frameAt(event->position().x()));
}

void CompTimeRuler::mouseMoveEvent(QMouseEvent* event)
{
    if (m_session && (event->buttons() & Qt::LeftButton))
        m_session->seekCompFrame(frameAt(event->position().x()));
}

// ---- CompTransport ----

CompTransport::CompTransport(AppContext& ctx, CompSession* session, QWidget* parent)
    : QWidget(parent)
    , m_ctx(ctx)
    , m_session(session)
{
    setObjectName(QStringLiteral("CompTransport"));
    QHBoxLayout* layout = nullptr;
    const bool r21 = style::resolveLook();
    QHBoxLayout* left = nullptr;
    QHBoxLayout* middle = nullptr;
    QHBoxLayout* right = nullptr;
    if (r21) {
    // Resolve's transport: the time ruler over the full width, a slim range bar, then one row
    // with the frame range and the sound button on the left, the play buttons in the middle and
    // the current frame on the right.
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    m_ruler = new CompTimeRuler(session, this);
    root->addWidget(m_ruler);
    root->addWidget(new CompRangeBar(session, this));
    auto* row = new QWidget(this);
    row->setObjectName(QStringLiteral("CompTransportRow"));
    row->setFixedHeight(kButtonRowHeight);
    root->addWidget(row);
    auto* grid = new QGridLayout(row);
    grid->setContentsMargins(22, 0, 22, 0);
    grid->setHorizontalSpacing(0);
    grid->setColumnStretch(0, 1);
    grid->setColumnStretch(2, 1);
    left = new QHBoxLayout;
    left->setSpacing(10);
    middle = new QHBoxLayout;
    middle->setSpacing(4);
    right = new QHBoxLayout;
    right->setSpacing(metrics::kSpaceXs);
    grid->addLayout(left, 0, 0, Qt::AlignLeft | Qt::AlignVCenter);
    grid->addLayout(middle, 0, 1, Qt::AlignCenter);
    grid->addLayout(right, 0, 2, Qt::AlignRight | Qt::AlignVCenter);
    } else {
        // One row: sound, stop, play, loop, the ruler, the position text, the quality switches.
        layout = new QHBoxLayout(this);
        layout->setContentsMargins(
            metrics::kSpaceM, metrics::kSpaceXs, metrics::kSpaceM, metrics::kSpaceXs);
        layout->setSpacing(metrics::kSpaceS);
        left = middle = right = layout;
    }
    auto button = [this, r21](QHBoxLayout* into, const char* iconName, const QString& tip) {
        auto* b = new QToolButton(this);
        b->setIcon(icon(QLatin1String(iconName)));
        if (r21) {
            b->setIconSize(QSize(20, 20));
            b->setFixedSize(30, 26);
        } else {
            b->setIconSize(QSize(metrics::kTransportIconSize, metrics::kTransportIconSize));
        }
        b->setToolTip(tip);
        b->setAutoRaise(true);
        b->setFocusPolicy(Qt::NoFocus);
        into->addWidget(b);
        return b;
    };
    if (r21) {
    m_startField = new FieldLabel(this);
    m_startField->setObjectName(QStringLiteral("CompStartField"));
    m_startField->setToolTip(tr("First frame of the clip range"));
    left->addWidget(m_startField);
    m_endField = new FieldLabel(this);
    m_endField->setObjectName(QStringLiteral("CompEndField"));
    m_endField->setToolTip(tr("Last frame of the clip range"));
    left->addWidget(m_endField);
    }
    m_audioButton = button(left, "audio", QString());
    m_audioButton->setObjectName(QStringLiteral("CompAudio"));
    m_audioButton->setCheckable(true);
    if (r21) // The icon (speaker / muted) shows the state; no highlighted face.
        m_audioButton->setStyleSheet(QStringLiteral("QToolButton:checked { background: transparent; }"));
    m_audioOn = QSettings().value(QStringLiteral("compositing/audio"), true).toBool();
    connect(m_audioButton, &QToolButton::clicked, this, &CompTransport::setAudioOn);
    setAudioOn(m_audioOn);
    if (r21) {
    auto* toStart = button(middle, "go_start", tr("Go to the first frame of the clip range"));
    toStart->setObjectName(QStringLiteral("CompGoStart"));
    connect(toStart, &QToolButton::clicked, this, [this] {
        if (const ClipData* c = m_session ? m_session->clip() : nullptr)
            m_ctx.project->timeline()->setPlayhead(c->start);
    });
    auto* reverse = m_reverse = button(middle, "play_reverse", tr("Play the clip range backwards"));
    reverse->setObjectName(QStringLiteral("CompPlayReverse"));
    connect(reverse, &QToolButton::clicked, this, &CompTransport::playReverse);
    }
    m_stop = button(middle, "stop", tr("Stop"));
    m_stop->setObjectName(QStringLiteral("CompStop"));
    m_play = button(middle, "play", tr("Play the clip range"));
    m_play->setObjectName(QStringLiteral("CompPlay"));
    if (r21) {
    auto* toEnd = button(middle, "go_end", tr("Go to the last frame of the clip range"));
    toEnd->setObjectName(QStringLiteral("CompGoEnd"));
    connect(toEnd, &QToolButton::clicked, this, [this] {
        if (const ClipData* c = m_session ? m_session->clip() : nullptr)
            m_ctx.project->timeline()->setPlayhead(c->start + c->duration - 1);
    });
    }
    m_loopButton = new QToolButton(this);
    m_loopButton->setObjectName(QStringLiteral("CompLoop"));
    m_loopButton->setAutoRaise(true);
    m_loopButton->setFocusPolicy(Qt::NoFocus);
    if (r21) {
        m_loopButton->setToolButtonStyle(Qt::ToolButtonIconOnly); // the mode is in the tooltip
        m_loopButton->setIconSize(QSize(20, 20));
        m_loopButton->setFixedSize(30, 26);
    }
    middle->addWidget(m_loopButton);
    connect(m_loopButton, &QToolButton::clicked, this, &CompTransport::cycleLoopMode);
    syncLoopMode();
    if (m_ctx.actions) {
        for (const char* id : {"transport.loop", "transport.ping_pong"}) {
            if (m_ctx.actions->contains(QLatin1String(id)))
                connect(m_ctx.actions->action(QLatin1String(id)), &QAction::toggled, this,
                    &CompTransport::syncLoopMode);
        }
    }
    QFrame* qualityPopup = nullptr;
    if (!r21) {
        m_ruler = new CompTimeRuler(session, this);
        layout->addWidget(m_ruler, 1);
        m_position = new QLabel(this);
        m_position->setObjectName(QStringLiteral("CompPosition"));
        m_position->setMinimumWidth(
            fontMetrics().horizontalAdvance(QStringLiteral("Frame 00000 / 00:00:00:00")));
        layout->addWidget(m_position);
    } else {
    // The full "Frame 12 / timecode" text (tests, tooltips); the visible field shows the frame.
    m_position = new QLabel(this);
    m_position->setObjectName(QStringLiteral("CompPosition"));
    m_position->hide();
    m_frameField = new FieldLabel(this);
    m_frameField->setObjectName(QStringLiteral("CompFrameField"));
    m_frameField->setFixedSize(68, 22);
    // The viewer quality switches sit in a small popup behind a "..." button (see below).
    qualityPopup = new QFrame(this, Qt::Popup);
    qualityPopup->setObjectName(QStringLiteral("CompQualityPopup"));
    qualityPopup->setFrameShape(QFrame::StyledPanel);
    layout = new QHBoxLayout(qualityPopup);
    layout->setContentsMargins(metrics::kSpaceS, metrics::kSpaceS, metrics::kSpaceS, metrics::kSpaceS);
    layout->setSpacing(metrics::kSpaceXs);
    }

    // The viewers' quality switches (spec 121): HiQ, MB, Prx (with its ratio), APrx and Cache.
    auto toggle = [this, layout](const char* name, const QString& text, const QString& tip) {
        auto* b = new QToolButton(this);
        b->setObjectName(QLatin1String(name));
        b->setText(text);
        b->setToolTip(tip);
        b->setCheckable(true);
        b->setAutoRaise(true);
        b->setFocusPolicy(Qt::NoFocus);
        layout->addWidget(b);
        return b;
    };
    auto* hiq = toggle("CompHiQ", tr("HiQ"),
        tr("High Quality: on shows the full-quality picture; off shows a faster draft (nearest "
           "filtering, no motion blur) in the viewers. Playback and export are not affected."));
    auto* blur = toggle("CompMotionBlur", tr("MB"),
        tr("Motion Blur: shows the motion blur of the nodes that have it in the viewers (off: "
           "faster). Playback and export are not affected."));
    auto* proxy = toggle("CompProxy", tr("Prx"),
        tr("Proxy: the viewers render a smaller picture (the ratio on the right) and scale it up, "
           "to keep heavy compositions playing smoothly"));
    auto* ratio = new QToolButton(this);
    ratio->setObjectName(QStringLiteral("CompProxyRatio"));
    ratio->setAutoRaise(true);
    ratio->setFocusPolicy(Qt::NoFocus);
    ratio->setToolTip(tr("Proxy size: click to change between half and a quarter of the viewer's size"));
    layout->addWidget(ratio);
    auto* autoProxy = toggle("CompAutoProxy", tr("APrx"),
        tr("Auto Proxy: the proxy is used only while the clip plays or you are changing something, "
           "and the full picture shows when you stop"));
    auto* cache = toggle("CompDiskCache", tr("Cache"),
        tr("Disk cache: the viewers keep the pictures they render in the cache folder, so going "
           "back over a frame or looping the clip shows them at once"));
    auto sync = [=] {
        const CompViewOptionsData& o = CompViewOptions::instance().options();
        for (auto [b, on] : {std::pair<QToolButton*, bool> {hiq, o.highQuality}, {blur, o.motionBlur},
                 {proxy, o.proxy}, {autoProxy, o.autoProxy}, {cache, o.diskCache}}) {
            const QSignalBlocker block(b);
            b->setChecked(on);
        }
        ratio->setText(QStringLiteral("1:%1").arg(o.proxyRatio));
    };
    sync();
    connect(&CompViewOptions::instance(), &CompViewOptions::changed, this, sync);
    auto change = [](auto member) {
        return [member](bool on) {
            CompViewOptionsData o = CompViewOptions::instance().options();
            o.*member = on;
            CompViewOptions::instance().setOptions(o);
        };
    };
    connect(hiq, &QToolButton::clicked, this, change(&CompViewOptionsData::highQuality));
    connect(blur, &QToolButton::clicked, this, change(&CompViewOptionsData::motionBlur));
    connect(proxy, &QToolButton::clicked, this, change(&CompViewOptionsData::proxy));
    connect(autoProxy, &QToolButton::clicked, this, change(&CompViewOptionsData::autoProxy));
    connect(cache, &QToolButton::clicked, this, change(&CompViewOptionsData::diskCache));
    connect(ratio, &QToolButton::clicked, this, [] {
        CompViewOptionsData o = CompViewOptions::instance().options();
        o.proxyRatio = o.proxyRatio == 2 ? 4 : 2;
        CompViewOptions::instance().setOptions(o);
    });

    if (r21) {
    auto* qualityButton = new QToolButton(this);
    qualityButton->setObjectName(QStringLiteral("CompQualityMenu"));
    qualityButton->setIcon(icon(QStringLiteral("viewer_more")));
    qualityButton->setIconSize(QSize(20, 20));
    qualityButton->setToolTip(tr("Viewer quality: HiQ, Motion Blur, Proxy, Auto Proxy, Cache"));
    qualityButton->setAutoRaise(true);
    qualityButton->setFocusPolicy(Qt::NoFocus);
    connect(qualityButton, &QToolButton::clicked, this, [this, qualityButton, qualityPopup] {
        qualityPopup->adjustSize();
        qualityPopup->move(qualityButton->mapToGlobal(
            QPoint(qualityButton->width() - qualityPopup->width(), -qualityPopup->height() - 2)));
        qualityPopup->show();
    });
    right->addWidget(qualityButton);
    right->addSpacing(8);
    right->addWidget(m_frameField);
    }
    connect(m_play, &QToolButton::clicked, this, &CompTransport::play);
    connect(m_stop, &QToolButton::clicked, this, &CompTransport::stop);
    connect(
        ctx.project->timeline(), &Timeline::playheadChanged, this, &CompTransport::updatePosition);
    connect(session, &CompSession::clipChanged, this, &CompTransport::updatePosition);
    connect(session, &CompSession::clipChanged, this, &CompTransport::applyAudio);
    connect(session, &CompSession::clipChanged, this, &CompTransport::applyLoopRange);
    if (ctx.playback) {
        connect(
            ctx.playback, &PlaybackEngine::positionChanged, this, &CompTransport::onEnginePosition);
        connect(ctx.playback, &PlaybackEngine::rateChanged, this, [this](double rate) {
            m_play->setIcon(icon(rate > 0.0 ? QStringLiteral("pause") : QStringLiteral("play")));
            if (m_reverse)
                m_reverse->setIcon(
                    icon(rate < 0.0 ? QStringLiteral("pause") : QStringLiteral("play_reverse")));
        });
    }
    updatePosition();
}

bool CompTransport::isPlaying() const
{
    return m_ctx.playback && m_ctx.playback->isPlaying();
}

void CompTransport::setAudioOn(bool on)
{
    m_audioOn = on;
    {
        // Written only on a change: QSettings flushes the file (an fsync) when it is destroyed,
        // and the constructor calls this with the value it just read.
        QSettings settings;
        const QString key = QStringLiteral("compositing/audio");
        if (settings.value(key, true).toBool() != on) // true is the default
            settings.setValue(key, on);
    }
    const QSignalBlocker block(m_audioButton);
    m_audioButton->setChecked(on);
    m_audioButton->setIcon(icon(on ? QStringLiteral("audio") : QStringLiteral("mute")));
    m_audioButton->setToolTip(on ? tr("Audio on: the page plays the timeline's sound (click to "
                                      "turn the sound off on this page)")
                                 : tr("Audio off: the page plays silently (click to turn the "
                                      "sound on)"));
    applyAudio();
}

void CompTransport::applyAudio()
{
    PlaybackEngine* engine = m_ctx.playback;
    if (!engine)
        return;
    if (isVisible() && m_session && m_session->clipId())
        engine->setCompositionAudio(this, m_session->clipId(), m_audioOn);
    else
        engine->clearCompositionAudio(this);
}

void CompTransport::applyLoopRange()
{
    PlaybackEngine* engine = m_ctx.playback;
    if (!engine)
        return;
    const ClipData* c = isVisible() && m_session ? m_session->clip() : nullptr;
    if (c)
        engine->setLoopRange(this, c->start, c->start + c->duration);
    else
        engine->clearLoopRange(this);
}

void CompTransport::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    applyAudio();
    applyLoopRange();
}

void CompTransport::hideEvent(QHideEvent* event)
{
    QWidget::hideEvent(event);
    applyAudio();
    applyLoopRange();
}

CompTransport::~CompTransport()
{
    if (m_ctx.playback) {
        m_ctx.playback->clearCompositionAudio(this);
        m_ctx.playback->clearLoopRange(this);
    }
}

QString CompTransport::positionText() const
{
    return m_position->text();
}

void CompTransport::updatePosition()
{
    m_ruler->update();
    if (!m_session || !m_session->clipId()) {
        m_position->clear();
        if (m_frameField) {
            m_frameField->clear();
            m_startField->clear();
            m_endField->clear();
        }
        return;
    }
    const Timeline* tl = m_ctx.project->timeline();
    m_position->setText(tr("Frame %1 / %2")
                            .arg(m_session->compFrame())
                            .arg(timecode::formatRecord(tl->playhead(), tl->data())));
    if (!m_frameField)
        return;
    m_frameField->setText(QStringLiteral("%1.0").arg(m_session->compFrame()));
    m_frameField->setToolTip(m_position->text());
    m_startField->setText(QStringLiteral("0.0"));
    m_endField->setText(
        QStringLiteral("%1.0").arg(std::max<int64_t>(0, m_session->compFrameCount() - 1)));
}

void CompTransport::play()
{
    PlaybackEngine* engine = m_ctx.playback;
    const ClipData* c = m_session ? m_session->clip() : nullptr;
    if (!c)
        return;
    if (engine && engine->rate() > 0.0) {
        stop();
        return;
    }
    Timeline* tl = m_ctx.project->timeline();
    if (tl->playhead() < c->start || tl->playhead() >= c->start + c->duration - 1)
        tl->setPlayhead(c->start);
    if (engine)
        engine->play();
}

void CompTransport::playReverse()
{
    PlaybackEngine* engine = m_ctx.playback;
    const ClipData* c = m_session ? m_session->clip() : nullptr;
    if (!c || !engine)
        return;
    if (engine->rate() < 0.0) {
        stop();
        return;
    }
    Timeline* tl = m_ctx.project->timeline();
    if (tl->playhead() <= c->start || tl->playhead() > c->start + c->duration - 1)
        tl->setPlayhead(c->start + c->duration - 1);
    engine->setRate(-1.0);
}

void CompTransport::stop()
{
    if (m_ctx.playback)
        m_ctx.playback->pause();
}

void CompTransport::setLoopMode(CompLoopMode mode)
{
    // The shared actions are the state (the Playback menu, the viewers' Loop buttons and the
    // Color page see it too); the engine is told directly as well, for a window without them.
    const bool loop = mode == CompLoopMode::Loop;
    const bool pingPong = mode == CompLoopMode::PingPong;
    if (m_ctx.actions && m_ctx.actions->contains(QStringLiteral("transport.loop"))
        && m_ctx.actions->contains(QStringLiteral("transport.ping_pong"))) {
        QAction* loopAction = m_ctx.actions->action(QStringLiteral("transport.loop"));
        QAction* pingPongAction = m_ctx.actions->action(QStringLiteral("transport.ping_pong"));
        // Off first: switching one on switches the other off through the actions.
        if (!loop)
            loopAction->setChecked(false);
        if (!pingPong)
            pingPongAction->setChecked(false);
        loopAction->setChecked(loop);
        pingPongAction->setChecked(pingPong);
    }
    if (PlaybackEngine* engine = m_ctx.playback) {
        engine->setLoop(loop);
        engine->setPingPong(pingPong);
    }
    syncLoopMode();
}

void CompTransport::syncLoopMode()
{
    CompLoopMode mode = CompLoopMode::Once;
    if (m_ctx.actions && m_ctx.actions->contains(QStringLiteral("transport.loop"))) {
        if (m_ctx.actions->action(QStringLiteral("transport.loop"))->isChecked())
            mode = CompLoopMode::Loop;
        else if (m_ctx.actions->action(QStringLiteral("transport.ping_pong"))->isChecked())
            mode = CompLoopMode::PingPong;
    } else if (m_ctx.playback) {
        mode = m_ctx.playback->pingPong() ? CompLoopMode::PingPong
            : m_ctx.playback->loop()      ? CompLoopMode::Loop
                                          : CompLoopMode::Once;
    } else {
        mode = m_loop;
    }
    m_loop = mode;
    static const char* const kText[] = {
        QT_TR_NOOP("Loop"), QT_TR_NOOP("Ping-pong"), QT_TR_NOOP("Once")};
    m_loopButton->setText(tr(kText[int(mode)]));
    if (!style::resolveLook()) {
        m_loopButton->setToolTip(
            tr("At the end of the clip range: Loop, Ping-pong or play Once (click to change)"));
    } else {
    // The loop icon in the accent colour while it loops; the other modes show it plain.
    m_loopButton->setIcon(mode == CompLoopMode::Loop
            ? icon(QStringLiteral("loop"), schemeColors().playhead)
            : icon(QStringLiteral("loop")));
    m_loopButton->setToolTip(tr("At the end of the clip range: Loop, Ping-pong or play Once "
                                "(click to change). Now: %1")
                                 .arg(tr(kText[int(mode)])));
    }
}

void CompTransport::cycleLoopMode()
{
    // Loop -> Ping-pong -> Once -> Loop
    static const CompLoopMode kNext[] = {
        CompLoopMode::PingPong, CompLoopMode::Once, CompLoopMode::Loop};
    setLoopMode(kNext[int(m_loop)]);
}

void CompTransport::onEnginePosition(int64_t frame)
{
    // Loop and Ping-pong are the engine's (setLoopRange()); only Once stops at the clip's end.
    PlaybackEngine* engine = m_ctx.playback;
    if (m_loop != CompLoopMode::Once || !m_session || !engine || !engine->isPlaying()
        || !isVisible())
        return;
    const ClipData* c = m_session->clip();
    if (!c)
        return;
    const int64_t last = c->start + c->duration - 1;
    if (engine->rate() < 0.0) {
        if (frame <= c->start) {
            stop();
            engine->seek(c->start);
        }
    } else if (frame >= last && frame >= c->start) {
        stop();
        engine->seek(last);
    }
}

} // namespace kk
