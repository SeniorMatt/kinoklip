// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/dialogs/MediaSelectionWidget.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QHBoxLayout>
#include <QSpinBox>
#include <QVBoxLayout>

namespace kk {

MediaSelectionWidget::MediaSelectionWidget(const QString& prefix, QWidget* parent)
    : QWidget(parent)
{
    const auto tr = [](const char* text) {
        return QCoreApplication::translate("MediaSelectionWidget", text);
    };
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    m_usedOnly = new QCheckBox(tr("Only Media Used in Timelines"), this);
    m_usedOnly->setObjectName(prefix + QStringLiteral("UsedOnly"));
    layout->addWidget(m_usedOnly);
    auto* row = new QHBoxLayout;
    m_trim = new QCheckBox(tr("Trim Used Media, Keep"), this);
    m_trim->setObjectName(prefix + QStringLiteral("Trim"));
    m_handles = new QSpinBox(this);
    m_handles->setObjectName(prefix + QStringLiteral("Handles"));
    m_handles->setRange(0, 9999);
    m_handles->setValue(24);
    m_handles->setSuffix(QLatin1Char(' ') + tr("frame handles"));
    m_handles->setEnabled(false);
    row->addWidget(m_trim);
    row->addWidget(m_handles);
    row->addStretch(1);
    layout->addLayout(row);
    m_trim->setToolTip(tr("Files are cut without recoding, at key frames. A file that cannot be "
                          "cut that way is copied whole."));
    connect(m_trim, &QCheckBox::toggled, m_handles, &QWidget::setEnabled);
}

pack::SelectionOptions MediaSelectionWidget::options() const
{
    pack::SelectionOptions o;
    o.usedOnly = m_usedOnly->isChecked();
    o.trim = m_trim->isChecked();
    o.handleFrames = m_handles->value();
    return o;
}

} // namespace kk
