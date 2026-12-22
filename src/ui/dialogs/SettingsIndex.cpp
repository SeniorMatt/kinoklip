// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/dialogs/SettingsIndex.h"

#include "ui/dialogs/PreferencesDialog.h"

#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QCheckBox>
#include <QComboBox>
#include <QElapsedTimer>
#include <QEvent>
#include <QFormLayout>
#include <QLabel>
#include <QLoggingCategory>
#include <QRadioButton>
#include <QScrollBar>
#include <QSet>

#include <memory>

namespace kk {

namespace {

Q_LOGGING_CATEGORY(lcSettingsIndex, "kk.settingsindex", QtWarningMsg)

QString cleaned(QString text)
{
    text.remove(QLatin1Char('&'));
    text = text.trimmed();
    while (text.endsWith(QLatin1Char(':')) || text.endsWith(QChar(0x2026)))
        text.chop(1);
    return text;
}

struct Collector
{
    QVector<SettingControl> controls;
    QSet<QString> ids;

    void add(QWidget* widget, const QString& label, QWidget* labelWidget)
    {
        if (label.isEmpty())
            return;
        const QString id = widget->objectName().isEmpty() ? label : widget->objectName();
        if (ids.contains(id))
            return;
        ids.insert(id);
        controls.append({id, label, widget, labelWidget});
    }

    void visit(QWidget* widget, const QString& formLabel, QWidget* labelWidget)
    {
        // Hidden on purpose (not merely not shown yet).
        if (widget->testAttribute(Qt::WA_WState_ExplicitShowHide) && widget->isHidden())
            return;
        if (qobject_cast<QCheckBox*>(widget) || qobject_cast<QRadioButton*>(widget)) {
            const QString text = cleaned(static_cast<QAbstractButton*>(widget)->text());
            add(widget,
                formLabel.isEmpty() || formLabel == text ? text
                                                         : formLabel + QStringLiteral(": ") + text,
                labelWidget);
        } else if (qobject_cast<QComboBox*>(widget) || qobject_cast<QAbstractSpinBox*>(widget)
            || (qobject_cast<QAbstractSlider*>(widget) && !qobject_cast<QScrollBar*>(widget))) {
            add(widget, formLabel.isEmpty() ? cleaned(widget->accessibleName()) : formLabel,
                labelWidget);
        } else if (widget->layout()) {
            visit(widget->layout(), formLabel, labelWidget);
        }
    }

    void visit(QLayout* layout, const QString& formLabel, QWidget* labelWidget)
    {
        if (auto* form = qobject_cast<QFormLayout*>(layout)) {
            for (int row = 0; row < form->rowCount(); ++row) {
                QString label = formLabel;
                QWidget* rowLabel = labelWidget;
                if (QLayoutItem* item = form->itemAt(row, QFormLayout::LabelRole)) {
                    if (auto* text = qobject_cast<QLabel*>(item->widget());
                        text && !text->text().isEmpty()) {
                        label = cleaned(text->text());
                        rowLabel = text;
                    }
                }
                for (const auto role : {QFormLayout::FieldRole, QFormLayout::SpanningRole}) {
                    if (QLayoutItem* item = form->itemAt(row, role))
                        visit(item, label, rowLabel);
                }
            }
            return;
        }
        for (int i = 0; i < layout->count(); ++i)
            visit(layout->itemAt(i), formLabel, labelWidget);
    }

    void visit(QLayoutItem* item, const QString& formLabel, QWidget* labelWidget)
    {
        if (QWidget* widget = item->widget())
            visit(widget, formLabel, labelWidget);
        else if (QLayout* layout = item->layout())
            visit(layout, formLabel, labelWidget);
    }
};

} // namespace

QVector<SettingControl> settingControls(QWidget* page)
{
    Collector collector;
    if (page && page->layout())
        collector.visit(page->layout(), QString(), nullptr);
    return collector.controls;
}

SettingsIndex::SettingsIndex(
    const SettingsPageRegistry& registry, QWidget* window, QObject* parent)
    : QObject(parent)
    , m_registry(registry)
    , m_window(window)
{
    m_timer.setInterval(0);
    connect(&m_timer, &QTimer::timeout, this, &SettingsIndex::step);
    if (m_window)
        m_window->installEventFilter(this);
}

SettingsIndex::~SettingsIndex()
{
    delete m_holder;
}

void SettingsIndex::collect()
{
    if (m_complete) {
        emit ready();
        return;
    }
    if (m_timer.isActive())
        return;
    m_entries.clear();
    m_queue.clear();
    for (const PreferencesSection& section : preferencesSections(m_registry.pages())) {
        for (const SettingsPageInfo& info : section.pages) {
            if (info.searchable)
                m_queue.append({section.title, info});
        }
    }
    delete m_holder;
    m_holder = new QWidget;
    m_holder->setProperty(SettingsPage::kIndexing, true);
    m_timer.start();
}

void SettingsIndex::step()
{
    if (!m_queue.isEmpty()) {
        const auto [section, info] = m_queue.takeFirst();
        QElapsedTimer time;
        time.start();
        const std::unique_ptr<SettingsPage> page(info.create(m_holder));
        for (const SettingControl& control : settingControls(page.get()))
            m_entries.append({info.id + QLatin1Char('/') + control.id, control.label, section});
        qCDebug(lcSettingsIndex) << info.id << time.nsecsElapsed() / 1000000.0 << "ms";
    }
    if (m_queue.isEmpty()) {
        m_timer.stop();
        delete m_holder;
        m_holder = nullptr;
        m_complete = true;
        emit ready();
    }
}

void SettingsIndex::clear()
{
    m_timer.stop();
    m_queue.clear();
    m_entries.clear();
    delete m_holder;
    m_holder = nullptr;
    m_complete = false;
}

bool SettingsIndex::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_window && event->type() == QEvent::LanguageChange)
        clear();
    return false;
}

} // namespace kk
