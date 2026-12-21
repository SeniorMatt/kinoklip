// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/keyframes/EasingLibrary.h"

#include <QInputDialog>
#include <QJsonArray>
#include <QLineEdit>
#include <QJsonDocument>
#include <QListWidget>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSettings>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>

namespace kk {

namespace {
constexpr auto kSettingsKey = "easing/user";
constexpr int kIdRole = Qt::UserRole;

void storeUser(const QVector<easing::Preset>& list)
{
    QJsonArray array;
    for (const easing::Preset& p : list)
        array.append(easing::toJson(p));
    QSettings().setValue(
        QLatin1String(kSettingsKey), QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
}
} // namespace

QVector<easing::Preset> EasingLibrary::userPresets()
{
    const QByteArray text = QSettings().value(QLatin1String(kSettingsKey)).toString().toUtf8();
    QVector<easing::Preset> result;
    const QJsonDocument doc = QJsonDocument::fromJson(text);
    for (const QJsonValue& v : doc.array()) {
        if (auto p = easing::fromJson(v.toObject()))
            result.append(*p);
    }
    return result;
}

easing::Preset EasingLibrary::addUserPreset(const QString& name, const easing::Preset& shape)
{
    easing::Preset p = shape;
    p.builtin = false;
    p.shape = easing::Shape::Bezier;
    p.name = name.trimmed().isEmpty() ? QStringLiteral("Preset") : name.trimmed();
    p.id = QStringLiteral("user:") + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QVector<easing::Preset> list = userPresets();
    list.append(p);
    storeUser(list);
    return p;
}

bool EasingLibrary::renameUserPreset(const QString& id, const QString& name)
{
    if (name.trimmed().isEmpty())
        return false;
    QVector<easing::Preset> list = userPresets();
    for (easing::Preset& p : list) {
        if (p.id == id) {
            p.name = name.trimmed();
            storeUser(list);
            return true;
        }
    }
    return false;
}

bool EasingLibrary::deleteUserPreset(const QString& id)
{
    QVector<easing::Preset> list = userPresets();
    const qsizetype before = list.size();
    list.erase(std::remove_if(list.begin(), list.end(),
                   [&](const easing::Preset& p) { return p.id == id; }),
        list.end());
    if (list.size() == before)
        return false;
    storeUser(list);
    return true;
}

QPixmap EasingLibrary::thumbnail(
    const easing::Preset& preset, const QSize& size, const QPalette& palette, qreal dpr)
{
    QPixmap pm(size * dpr);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF frame = QRectF(QPointF(0, 0), QSizeF(size)).adjusted(0.5, 0.5, -0.5, -0.5);
    p.setPen(QPen(palette.color(QPalette::Mid), 1));
    p.setBrush(palette.color(QPalette::Base));
    p.drawRoundedRect(frame, 3, 3);
    // The curve 0..1 in the middle band; overshoot (back, elastic) stays inside the frame.
    const QRectF plot = frame.adjusted(6, size.height() * 0.22, -6, -size.height() * 0.22);
    p.setPen(QPen(palette.color(QPalette::Mid), 1, Qt::DotLine));
    p.drawLine(QPointF(plot.left(), plot.top()), QPointF(plot.right(), plot.top()));
    p.drawLine(QPointF(plot.left(), plot.bottom()), QPointF(plot.right(), plot.bottom()));
    QPainterPath path;
    constexpr int kSteps = 48;
    for (int i = 0; i <= kSteps; ++i) {
        const double t = double(i) / kSteps;
        const double v = std::clamp(easing::value(preset, t), -0.4, 1.4);
        const QPointF pt(plot.left() + t * plot.width(), plot.bottom() - v * plot.height());
        if (i == 0)
            path.moveTo(pt);
        else
            path.lineTo(pt);
    }
    p.setPen(QPen(palette.color(QPalette::Highlight), 1.6, Qt::SolidLine, Qt::RoundCap));
    p.setBrush(Qt::NoBrush);
    p.drawPath(path);
    return pm;
}

EasingLibrary::EasingLibrary(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("EasingLibrary"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 6, 6, 6);
    m_list = new QListWidget;
    m_list->setObjectName(QStringLiteral("EasingLibraryList"));
    m_list->setAccessibleName(tr("Easing presets"));
    m_list->setViewMode(QListView::IconMode);
    m_list->setResizeMode(QListView::Adjust);
    m_list->setMovement(QListView::Static);
    m_list->setWrapping(true);
    m_list->setWordWrap(true);
    m_list->setIconSize(QSize(72, 44));
    m_list->setGridSize(QSize(92, 84));
    m_list->setUniformItemSizes(true);
    m_list->setMinimumSize(3 * 92 + 24, 3 * 84 + 4);
    m_list->setContextMenuPolicy(Qt::CustomContextMenu);
    layout->addWidget(m_list);
    m_save = new QPushButton(tr("Save curve as preset..."));
    m_save->setObjectName(QStringLiteral("EasingSaveButton"));
    m_save->setAccessibleName(tr("Save the selected keyframe curve as an easing preset"));
    m_save->setToolTip(tr("Saves the curve of the selected keyframe segment as your own preset"));
    layout->addWidget(m_save);

    connect(m_list, &QListWidget::itemActivated, this, [this](QListWidgetItem* item) {
        const QString id = item->data(kIdRole).toString();
        for (const easing::Preset& p : easing::builtinPresets() + userPresets()) {
            if (p.id == id) {
                emit presetChosen(p);
                return;
            }
        }
    });
    connect(m_list, &QListWidget::itemClicked, this,
        [this](QListWidgetItem* item) { emit m_list->itemActivated(item); });
    connect(m_list, &QListWidget::customContextMenuRequested, this, &EasingLibrary::showItemMenu);
    connect(m_save, &QPushButton::clicked, this, &EasingLibrary::saveRequested);
    reload();
}

void EasingLibrary::setCanSave(bool can)
{
    m_save->setEnabled(can);
}

void EasingLibrary::reload()
{
    m_list->clear();
    const qreal dpr = devicePixelRatioF();
    for (const easing::Preset& p : easing::builtinPresets() + userPresets()) {
        auto* item = new QListWidgetItem(
            QIcon(thumbnail(p, m_list->iconSize(), palette(), dpr)), easing::displayName(p));
        item->setData(kIdRole, p.id);
        item->setToolTip(easing::displayName(p));
        item->setTextAlignment(Qt::AlignHCenter | Qt::AlignTop);
        m_list->addItem(item);
    }
}

void EasingLibrary::showItemMenu(const QPoint& pos)
{
    QListWidgetItem* item = m_list->itemAt(pos);
    if (!item || !item->data(kIdRole).toString().startsWith(QLatin1String("user:")))
        return; // built-ins can not be changed
    const QString id = item->data(kIdRole).toString();
    QMenu menu(this);
    QAction* rename = menu.addAction(tr("Rename..."));
    QAction* remove = menu.addAction(tr("Delete"));
    QAction* chosen = menu.exec(m_list->viewport()->mapToGlobal(pos));
    if (chosen == rename) {
        bool ok = false;
        const QString name
            = QInputDialog::getText(this, tr("Rename Preset"), tr("Name:"), QLineEdit::Normal,
                item->text(), &ok);
        if (ok && renameUserPreset(id, name)) {
            reload();
            emit changed();
        }
    } else if (chosen == remove) {
        if (deleteUserPreset(id)) {
            reload();
            emit changed();
        }
    }
}

} // namespace kk
