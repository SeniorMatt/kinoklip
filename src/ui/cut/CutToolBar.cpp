// SPDX-License-Identifier: GPL-3.0-or-later
// CutToolBar implementation.
#include "ui/audio/VoiceOverPanel.h"
#include "ui/cut/CutToolBar.h"

#include "ui/common/ActionRegistry.h"
#include "ui/common/AppContext.h"
#include "ui/common/Icons.h"
#include "ui/common/Metrics.h"
#include "ui/common/StyleTokens.h"

#include <QAction>
#include <QHBoxLayout>
#include <QLabel>
#include <QSizePolicy>
#include <QToolBar>
#include <QTimer>
#include <QToolButton>

namespace kk {

namespace {

constexpr int kMessageMs = 5000; ///< how long a refused-edit message stays
constexpr int kRowHeight = 44; ///< Resolve 21: 44 px row under the viewer and media pool
// The icons are 22 px with the Resolve look (36 px pitch), else the 18 px transport size.
int iconSize() { return style::resolveLook() ? 22 : metrics::kTransportIconSize; }
int buttonGap() { return style::resolveLook() ? 14 : metrics::kSpaceXs; }

/// Left-hand groups in Resolve's Cut page order; true = show the name next to the icon.
struct Entry
{
    const char* id;
    bool withText;
};
constexpr Entry kSmartEdits[]
    = {{"cut.smart_insert", true}, {"cut.append", true}, {"cut.ripple_overwrite", true},
        {"cut.close_up", true}, {"cut.place_on_top", true}, {"cut.source_overwrite", true}};
constexpr Entry kTools[]
    = {{"edit.split", false}, {"edit.ripple_delete", false}, {"timeline.snapping", false}};

} // namespace

CutToolBar::CutToolBar(AppContext& ctx, QWidget* parent)
    : QWidget(parent)
    , m_ctx(ctx)
{
    setObjectName(QStringLiteral("CutToolBar"));
    const bool r21 = style::resolveLook();
    // Resolve 21's row under the media pool: 44 px, icon buttons only, the fast review and the
    // timeline tools at the left, the smart edits in the middle, the split tools at the right.
    // Without the Resolve look: one row of buttons (the smart edits with their names).
    if (r21)
        setFixedHeight(kRowHeight);
    auto* layout = new QHBoxLayout(this);
    if (r21)
        layout->setContentsMargins(metrics::kSpaceS, 0, metrics::kSpaceS, 0);
    else
        layout->setContentsMargins(
            metrics::kSpaceS, metrics::kSpaceXs, metrics::kSpaceS, metrics::kSpaceXs);
    layout->setSpacing(metrics::kSpaceXs);
    // The buttons sit in QToolBars: the ones that do not fit move, in order, into their "»"
    // menu, so the bar never decides the minimum width of the Cut page (spec 89.14).
    auto makeBar = [this](const char* name) {
        auto* bar = new QToolBar(this);
        bar->setObjectName(QLatin1String(name));
        bar->setMovable(false);
        bar->setFloatable(false);
        bar->setContextMenuPolicy(Qt::PreventContextMenu);
        bar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        bar->layout()->setContentsMargins(0, 0, 0, 0);
        bar->layout()->setSpacing(buttonGap());
        return bar;
    };
    QToolBar* left = r21 ? makeBar("CutToolBarLeft") : nullptr;
    m_bar = makeBar("CutToolBarButtons");
    QToolBar* right = r21 ? makeBar("CutToolBarRight") : m_bar;
    if (r21) {
        layout->addWidget(left);
        layout->addStretch(1);
        layout->addWidget(m_bar);
        layout->addStretch(1);
        layout->addWidget(right);
        if (QToolButton* review = addActionButton("cut.fast_review", false))
            left->addWidget(review);
    } else {
        layout->addWidget(m_bar);
    }
    for (const Entry& e : kSmartEdits) {
        if (QToolButton* b = addActionButton(e.id, e.withText && !r21))
            m_bar->addWidget(b);
    }
    if (!r21)
        m_bar->addSeparator();
    for (const Entry& e : kTools) {
        if (QToolButton* b = addActionButton(e.id, e.withText))
            right->addWidget(b);
    }
    // Quick Export (File > Export > Quick Export): render the timeline with a preset.
    if (QToolButton* quick = addActionButton("file.quick_export", !r21))
        right->addWidget(quick);
    // The quick dissolve button: Add Default Transition (a cross dissolve at the edit nearest
    // to the playhead) with a dissolve icon; a plain button so the action keeps its own icon.
    if (m_ctx.actions && m_ctx.actions->contains(QStringLiteral("timeline.add_transition"))) {
        QAction* transition = m_ctx.actions->action(QStringLiteral("timeline.add_transition"));
        auto* b = new QToolButton(this);
        b->setObjectName(QStringLiteral("CutDissolveButton"));
        b->setAutoRaise(true);
        b->setFocusPolicy(Qt::NoFocus);
        b->setIcon(icon(QStringLiteral("dissolve")));
        b->setIconSize(QSize(iconSize(), iconSize()));
        // The key follows Keyboard Customization.
        m_ctx.actions->bindToolTip(b, QStringLiteral("timeline.add_transition"), tr("Dissolve"));
        b->setEnabled(transition->isEnabled());
        connect(b, &QToolButton::clicked, transition, &QAction::trigger);
        connect(transition, &QAction::changed, b,
            [b, transition] { b->setEnabled(transition->isEnabled()); });
        right->addWidget(b);
    }
    if (m_ctx.voiceOver)
        right->addWidget(makeVoiceOverButton(m_ctx, this, iconSize()));
    if (!r21) {
        m_bar->addSeparator();
        if (QToolButton* review = addActionButton("cut.fast_review", true))
            m_bar->addWidget(review);
    }

    m_message = new QLabel(this);
    m_message->setObjectName(QStringLiteral("CutToolBarMessage"));
    m_message->setContentsMargins(metrics::kSpaceM, 0, metrics::kSpaceM, 0);
    m_message->setSizePolicy(r21 ? QSizePolicy::Maximum : QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_message->setVisible(!r21); // R21: shown only while a message is up
    layout->addWidget(m_message, r21 ? 0 : 1);
    m_messageTimer = new QTimer(this);
    m_messageTimer->setSingleShot(true);
    m_messageTimer->setInterval(kMessageMs);
    connect(m_messageTimer, &QTimer::timeout, this, [this] { showMessage({}); });

    // Zoom of the lower timeline (the registry zoom actions also reach the page).
    for (const auto& [name, zoomIn] : {std::pair {"zoom_out", false}, {"zoom_in", true}}) {
        auto* b = new QToolButton(this);
        b->setAutoRaise(true);
        b->setFocusPolicy(Qt::NoFocus);
        b->setIcon(icon(QLatin1String(name)));
        b->setIconSize(QSize(iconSize(), iconSize()));
        b->setToolTip(
            zoomIn ? tr("Zoom the lower timeline in") : tr("Zoom the lower timeline out"));
        connect(b, &QToolButton::clicked, this,
            zoomIn ? &CutToolBar::zoomInRequested : &CutToolBar::zoomOutRequested);
        layout->addWidget(b);
    }
}

CutTimelineBar::CutTimelineBar(AppContext& ctx, QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("CutTimelineBar"));
    setFixedHeight(38);
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(18, 0, 8, 0);
    layout->setSpacing(18);
    for (const char* id : {"timeline.zoom_fit", "edit.split", "mark.add_marker"}) {
        if (!ctx.actions || !ctx.actions->contains(QLatin1String(id)))
            continue;
        auto* b = new QToolButton(this);
        b->setObjectName(QStringLiteral("CutTimelineButton_") + QLatin1String(id));
        b->setDefaultAction(ctx.actions->action(QLatin1String(id)));
        b->setAutoRaise(true);
        b->setFocusPolicy(Qt::NoFocus);
        b->setIconSize(QSize(iconSize(), iconSize()));
        b->setToolButtonStyle(Qt::ToolButtonIconOnly);
        layout->addWidget(b);
    }
    layout->addStretch(1);
}

QToolButton* CutToolBar::addActionButton(const char* actionId, bool withText)
{
    if (!m_ctx.actions || !m_ctx.actions->contains(QLatin1String(actionId)))
        return nullptr;
    QAction* action = m_ctx.actions->action(QLatin1String(actionId));
    auto* b = new QToolButton(this);
    b->setObjectName(QStringLiteral("CutButton_") + QLatin1String(actionId));
    b->setDefaultAction(action);
    b->setAutoRaise(true);
    b->setFocusPolicy(Qt::NoFocus);
    b->setIconSize(QSize(iconSize(), iconSize()));
    b->setToolButtonStyle(withText ? Qt::ToolButtonTextBesideIcon : Qt::ToolButtonIconOnly);
    // The tooltip is the action's own: its text and current shortcut, kept up to date by the
    // registry (QToolButton copies it again whenever the action changes).
    return b;
}

QToolButton* CutToolBar::button(const QString& actionId) const
{
    return findChild<QToolButton*>(QStringLiteral("CutButton_") + actionId);
}

void CutToolBar::showMessage(const QString& text)
{
    m_message->setText(text);
    m_message->setVisible(!style::resolveLook() || !text.isEmpty());
    if (text.isEmpty())
        m_messageTimer->stop();
    else
        m_messageTimer->start();
}

} // namespace kk
