// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/common/Page.h"

#include "ui/common/PanelSplitter.h"
#include "ui/common/PopOut.h"

#include <QCoreApplication>
#include <QEvent>
#include <QResizeEvent>
#include <QSettings>
#include <QSplitter>

#include <algorithm>

namespace kk {

namespace {

/// Dynamic property of a splitter from Page::setDefaultSizes(): true while nobody changed it.
constexpr char kDefaultSizes[] = "kkDefaultSizes";

/// Keeps one splitter at its default proportions (Page::setDefaultSizes()).
class DefaultSizes : public QObject
{
public:
    DefaultSizes(QSplitter* splitter, const QList<int>& reference, int stretch)
        : QObject(splitter)
        , m_splitter(splitter)
        , m_reference(reference)
        , m_stretch(stretch)
    {
        for (int size : reference)
            m_total += size;
        splitter->setProperty(kDefaultSizes, true);
        splitter->installEventFilter(this);
        connect(splitter, &QSplitter::splitterMoved, this,
            [this] { m_splitter->setProperty(kDefaultSizes, false); });
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        // Before QSplitter::resizeEvent(), so the panels are laid out once per resize step.
        if (watched == m_splitter && event->type() == QEvent::Resize
            && m_splitter->property(kDefaultSizes).toBool()) {
            const QSize size = static_cast<QResizeEvent*>(event)->size();
            apply(m_splitter->orientation() == Qt::Horizontal ? size.width() : size.height());
        }
        return false;
    }

private:
    void apply(int extent)
    {
        if (extent <= 0 || m_total <= 0 || m_splitter->count() != m_reference.size())
            return;
        const int scaleTo = std::min(extent, m_total);
        QList<int> sizes(m_reference.size(), 0);
        int rest = extent;
        for (int i = 0; i < int(sizes.size()); ++i) {
            if (i == m_stretch)
                continue;
            sizes[i] = int(qint64(m_reference[i]) * scaleTo / m_total);
            if (!m_splitter->widget(i)->isHidden())
                rest -= sizes[i];
        }
        sizes[m_stretch] = std::max(1, rest);
        if (auto* panels = qobject_cast<PanelSplitter*>(m_splitter))
            panels->fitPanels(); // for the new size: the minimums still belong to the old one
        m_splitter->setSizes(sizes);
    }

    QSplitter* m_splitter;
    QList<int> m_reference;
    int m_stretch;
    int m_total = 0;
};

/// Back to the default proportions, at the size @p splitter has now.
void refitDefaultSizes(QSplitter* splitter)
{
    splitter->setProperty(kDefaultSizes, true);
    QResizeEvent fit(splitter->size(), splitter->size());
    QCoreApplication::sendEvent(splitter, &fit);
}

} // namespace

PopOut* Page::addPopOut(const QString& key, QWidget* panel, const QString& title,
    ActionRegistry* actions, bool ownControls)
{
    auto* popOut = new PopOut(this, key, panel, title, actions,
        ownControls ? PopOut::Controls::Own : PopOut::Controls::Automatic);
    connect(popOut, &PopOut::floatingChanged, this, [this] {
        floatingChanged();
        // Popping out a closed panel opened it: the toolbar toggles follow.
        for (PanelId id : kAllPanels) {
            if (hasPanel(id))
                emit panelVisibilityChanged(id, isPanelVisible(id));
        }
    });
    m_popOuts << popOut;
    return popOut;
}

PopOut* Page::popOut(const QString& key) const
{
    for (PopOut* popOut : m_popOuts) {
        if (popOut->key() == key)
            return popOut;
    }
    return nullptr;
}

void Page::dockAll()
{
    for (PopOut* popOut : std::as_const(m_popOuts))
        popOut->setFloating(false);
}

void Page::saveFloating(QSettings& settings) const
{
    for (const PopOut* popOut : m_popOuts)
        popOut->save(settings);
}

void Page::restoreFloating(const QSettings& settings)
{
    for (PopOut* popOut : std::as_const(m_popOuts))
        popOut->restore(settings);
}

void Page::setDefaultSizes(QSplitter* splitter, const QList<int>& reference, int stretch)
{
    splitter->setSizes(reference);
    new DefaultSizes(splitter, reference, stretch);
}

void Page::endDefaultSizes(QSplitter* splitter)
{
    splitter->setProperty(kDefaultSizes, false);
}

void Page::saveSplitter(QSettings& settings, const QString& key, const QSplitter* splitter)
{
    settings.setValue(key, splitter->saveState());
    settings.setValue(key + QStringLiteral("Default"), splitter->property(kDefaultSizes).toBool());
}

void Page::restoreSplitter(const QSettings& settings, const QString& key, QSplitter* splitter)
{
    if (!settings.contains(key))
        return;
    if (settings.value(key + QStringLiteral("Default"), false).toBool()) {
        refitDefaultSizes(splitter);
        return;
    }
    splitter->setProperty(kDefaultSizes, false);
    splitter->restoreState(settings.value(key).toByteArray());
}

void Page::captureDefaultLayout()
{
    m_defaultSplitters.clear();
    for (QSplitter* splitter : findChildren<QSplitter*>())
        m_defaultSplitters.append({splitter, splitter->saveState()});
    m_defaultPanels.clear();
    for (PanelId id : kAllPanels) {
        if (hasPanel(id))
            m_defaultPanels.append({id, isPanelVisible(id)});
    }
}

void Page::resetLayout()
{
    for (const auto& [splitter, state] : std::as_const(m_defaultSplitters)) {
        if (!splitter)
            continue;
        splitter->restoreState(state);
        // The sizes as built belong to a 1920x1080 window: fit them to this one.
        if (splitter->property(kDefaultSizes).isValid())
            refitDefaultSizes(splitter);
    }
    for (const auto& [id, visible] : std::as_const(m_defaultPanels))
        setPanelVisible(id, visible);
}

} // namespace kk
