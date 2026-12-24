// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/dialogs/SubclipDialog.h"

#include "core/MediaPool.h"
#include "core/Project.h"
#include "ui/common/TimecodeFormat.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLineEdit>
#include <QPushButton>

namespace kk::subclip {

bool edit(Project& project, const QString& mediaId, QWidget* parent)
{
    const auto tr = [](const char* text) {
        return QCoreApplication::translate("kk::SubclipDialog", text);
    };
    const MediaItem* item = project.mediaPool()->item(mediaId);
    if (!item || !item->isSubclip())
        return false;
    const Rational fps
        = item->info.frameRate.isValid() ? item->info.frameRate : Rational {25, 1};
    const QString oldIn = timecode::format(usToFrames(item->startUs(), fps), fps);
    const QString oldOut = timecode::format(usToFrames(item->endUs(), fps), fps);

    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("SubclipDialog"));
    dialog.setWindowTitle(tr("Edit Subclip"));
    auto* form = new QFormLayout(&dialog);
    auto* in = new QLineEdit(oldIn, &dialog);
    in->setObjectName(QStringLiteral("subclipIn"));
    auto* out = new QLineEdit(oldOut, &dialog);
    out->setObjectName(QStringLiteral("subclipOut"));
    auto* lift = new QCheckBox(tr("Remove the limits (use the whole clip)"), &dialog);
    lift->setObjectName(QStringLiteral("subclipLift"));
    form->addRow(tr("In"), in);
    form->addRow(tr("Out"), out);
    form->addRow(lift);
    auto* buttons
        = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    // OK only with two timecodes in the right order.
    const auto validate = [&] {
        const auto a = timecode::parse(in->text(), fps);
        const auto b = timecode::parse(out->text(), fps);
        buttons->button(QDialogButtonBox::Ok)
            ->setEnabled(lift->isChecked() || (a && b && *a >= 0 && *b > *a));
        in->setEnabled(!lift->isChecked());
        out->setEnabled(!lift->isChecked());
    };
    QObject::connect(in, &QLineEdit::textChanged, &dialog, validate);
    QObject::connect(out, &QLineEdit::textChanged, &dialog, validate);
    QObject::connect(lift, &QCheckBox::toggled, &dialog, validate);
    validate();
    if (dialog.exec() != QDialog::Accepted)
        return false;
    if (lift->isChecked())
        return project.setSubclipLimits(mediaId, 0, 0);
    item = project.mediaPool()->item(mediaId);
    if (!item)
        return false;
    // An untouched field keeps its exact time (timecode rounds to whole frames).
    const int64_t inUs = in->text() == oldIn
        ? item->startUs()
        : framesToUs(timecode::parse(in->text(), fps).value_or(0), fps);
    int64_t outUs = out->text() == oldOut
        ? item->endUs()
        : framesToUs(timecode::parse(out->text(), fps).value_or(0), fps);
    if (item->info.durationUs > 0)
        outUs = std::min(outUs, item->info.durationUs);
    if (outUs <= inUs)
        return false;
    return project.setSubclipLimits(mediaId, inUs, outUs);
}

} // namespace kk::subclip
