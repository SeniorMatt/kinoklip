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

namespace {

QString translated(const char* text)
{
    return QCoreApplication::translate("kk::SubclipDialog", text);
}

Rational rateOf(const MediaItem& item)
{
    return item.info.frameRate.isValid() ? item.info.frameRate : Rational {25, 1};
}

} // namespace

std::unique_ptr<QDialog> makeDialog(Project& project, const QString& mediaId, QWidget* parent)
{
    const MediaItem* item = project.mediaPool()->item(mediaId);
    if (!item || !item->isSubclip())
        return nullptr;
    const Rational fps = rateOf(*item);
    auto dialog = std::make_unique<QDialog>(parent);
    dialog->setObjectName(QStringLiteral("SubclipDialog"));
    dialog->setWindowTitle(translated("Edit Subclip"));
    auto* form = new QFormLayout(dialog.get());
    auto* in = new QLineEdit(
        timecode::format(usToFrames(item->startUs(), fps), fps), dialog.get());
    in->setObjectName(QStringLiteral("subclipIn"));
    auto* out
        = new QLineEdit(timecode::format(usToFrames(item->endUs(), fps), fps), dialog.get());
    out->setObjectName(QStringLiteral("subclipOut"));
    auto* lift
        = new QCheckBox(translated("Remove the limits (use the whole clip)"), dialog.get());
    lift->setObjectName(QStringLiteral("subclipLift"));
    form->addRow(translated("In"), in);
    form->addRow(translated("Out"), out);
    form->addRow(lift);
    auto* buttons
        = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog.get());
    form->addRow(buttons);
    QDialog* d = dialog.get();
    QObject::connect(buttons, &QDialogButtonBox::accepted, d, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, d, &QDialog::reject);
    // OK only with two timecodes in the right order.
    const auto validate = [=] {
        const auto a = timecode::parse(in->text(), fps);
        const auto b = timecode::parse(out->text(), fps);
        buttons->button(QDialogButtonBox::Ok)
            ->setEnabled(lift->isChecked() || (a && b && *a >= 0 && *b > *a));
        in->setEnabled(!lift->isChecked());
        out->setEnabled(!lift->isChecked());
    };
    QObject::connect(in, &QLineEdit::textChanged, d, validate);
    QObject::connect(out, &QLineEdit::textChanged, d, validate);
    QObject::connect(lift, &QCheckBox::toggled, d, validate);
    validate();
    return dialog;
}

bool edit(Project& project, const QString& mediaId, QWidget* parent)
{
    const auto dialog = makeDialog(project, mediaId, parent);
    if (!dialog)
        return false;
    const auto* in = dialog->findChild<QLineEdit*>(QStringLiteral("subclipIn"));
    const auto* out = dialog->findChild<QLineEdit*>(QStringLiteral("subclipOut"));
    const QString oldIn = in->text();
    const QString oldOut = out->text();
    if (dialog->exec() != QDialog::Accepted)
        return false;
    if (dialog->findChild<QCheckBox*>(QStringLiteral("subclipLift"))->isChecked())
        return project.setSubclipLimits(mediaId, 0, 0);
    const MediaItem* item = project.mediaPool()->item(mediaId);
    if (!item)
        return false;
    const Rational fps = rateOf(*item);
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
