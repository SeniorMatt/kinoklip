// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/timeline/BoringDetector.h"

#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QSettings>
#include <QSpinBox>

#include <algorithm>
#include <optional>

namespace kk::boring {

namespace {
constexpr const char* kOnKey = "view/boringDetector";
constexpr const char* kLongKey = "view/boringLongSeconds";
constexpr const char* kShortKey = "view/boringShortFrames";
std::optional<Limits> cached; // GUI thread only
} // namespace

Mark markOf(int64_t frames, Rational fps, const Limits& limits)
{
    if (!limits.on || frames <= 0 || !fps.isValid())
        return Mark::None;
    if (frames < limits.shortFrames)
        return Mark::Short;
    return double(frames) / fps.toDouble() > limits.longSeconds ? Mark::Long : Mark::None;
}

Limits limits()
{
    if (!cached) {
        const QSettings s;
        Limits l;
        l.on = s.value(QLatin1String(kOnKey), l.on).toBool();
        l.longSeconds
            = std::clamp(s.value(QLatin1String(kLongKey), l.longSeconds).toDouble(), 0.5, 3600.0);
        l.shortFrames
            = std::clamp(s.value(QLatin1String(kShortKey), l.shortFrames).toInt(), 1, 1000);
        cached = l;
    }
    return *cached;
}

void setLimits(const Limits& l)
{
    cached = l;
    QSettings s;
    s.setValue(QLatin1String(kOnKey), l.on);
    s.setValue(QLatin1String(kLongKey), l.longSeconds);
    s.setValue(QLatin1String(kShortKey), l.shortFrames);
}

QColor markColor(Mark mark)
{
    return mark == Mark::Long ? QColor(230, 60, 60, 110)
        : mark == Mark::Short ? QColor(250, 200, 40, 150)
                              : QColor(0, 0, 0, 0);
}

std::unique_ptr<QDialog> makeLimitsDialog(QWidget* parent)
{
    const auto tr = [](const char* text) {
        return QCoreApplication::translate("kk::BoringDetector", text);
    };
    const Limits l = limits();
    auto dialog = std::make_unique<QDialog>(parent);
    dialog->setObjectName(QStringLiteral("BoringDetectorDialog"));
    dialog->setWindowTitle(tr("Boring Detector"));
    auto* form = new QFormLayout(dialog.get());
    auto* longer = new QDoubleSpinBox(dialog.get());
    longer->setObjectName(QStringLiteral("boringLong"));
    longer->setRange(0.5, 3600);
    longer->setValue(l.longSeconds);
    auto* shorter = new QSpinBox(dialog.get());
    shorter->setObjectName(QStringLiteral("boringShort"));
    shorter->setRange(1, 1000);
    shorter->setValue(l.shortFrames);
    form->addRow(tr("Mark clips longer than (seconds)"), longer);
    form->addRow(tr("Mark jump cuts shorter than (frames)"), shorter);
    auto* buttons
        = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog.get());
    form->addRow(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, dialog.get(), &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog.get(), &QDialog::reject);
    return dialog;
}

bool editLimits(QWidget* parent)
{
    const auto dialog = makeLimitsDialog(parent);
    if (dialog->exec() != QDialog::Accepted)
        return false;
    Limits l;
    l.longSeconds
        = dialog->findChild<QDoubleSpinBox*>(QStringLiteral("boringLong"))->value();
    l.shortFrames = dialog->findChild<QSpinBox*>(QStringLiteral("boringShort"))->value();
    setLimits(l);
    return true;
}

} // namespace kk::boring
