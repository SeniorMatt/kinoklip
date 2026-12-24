// SPDX-License-Identifier: GPL-3.0-or-later
// InspectorLens — the camera and lens rows of the Lens Correction effect: a searchable list of
// the profiles (core/LensDb.h) and "Fill In From File". Part of InspectorPanel.
#include "ui/inspector/InspectorPanel.h"

#include "core/LensDb.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "core/VideoEffectKeys.h"
#include "ui/common/AppContext.h"
#include "media/LensMetadata.h"
#include "ui/effects/EffectActions.h"
#include "ui/inspector/ParamAccess.h"
#include "ui/inspector/ParamGroupBox.h"

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>

namespace kk {

namespace {

namespace k = fxkeys;

/// A search field over a list of (name, id); returns the chosen id or an empty string.
/// @p all, when given, supplies the list with "Show all lenses" checked.
QString chooseProfile(QWidget* parent, const QString& title,
    const std::function<QVector<std::pair<QString, QString>>(const QString&, bool)>& list,
    bool offerAll)
{
    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("LensChooser"));
    dialog.setWindowTitle(title);
    auto* layout = new QVBoxLayout(&dialog);
    auto* search = new QLineEdit;
    search->setObjectName(QStringLiteral("LensSearch"));
    search->setPlaceholderText(InspectorPanel::tr("Search by name"));
    search->setClearButtonEnabled(true);
    layout->addWidget(search);
    auto* all = new QCheckBox(InspectorPanel::tr("Show lenses of every mount"));
    all->setVisible(offerAll);
    layout->addWidget(all);
    auto* results = new QListWidget;
    results->setObjectName(QStringLiteral("LensResults"));
    results->setUniformItemSizes(true);
    layout->addWidget(results, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    auto fill = [&] {
        results->clear();
        for (const auto& [name, id] : list(search->text(), all->isChecked())) {
            auto* item = new QListWidgetItem(name, results);
            item->setData(Qt::UserRole, id);
        }
        results->setCurrentRow(0);
    };
    QObject::connect(search, &QLineEdit::textChanged, &dialog, fill);
    QObject::connect(all, &QCheckBox::toggled, &dialog, fill);
    QObject::connect(results, &QListWidget::itemActivated, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    fill();
    dialog.resize(440, 480);
    search->setFocus();
    if (dialog.exec() != QDialog::Accepted || !results->currentItem())
        return {};
    return results->currentItem()->data(Qt::UserRole).toString();
}

} // namespace

void InspectorPanel::buildLensControls(
    ParamGroupBox* group, const EffectInstance& fx, quint64 clipId)
{
    if (fx.type != QLatin1String(fxid::LensCorrection))
        return;
    const quint64 effectId = fx.id;
    auto* camera = new QPushButton;
    camera->setObjectName(QStringLiteral("LensCamera"));
    auto* lensButton = new QPushButton;
    lensButton->setObjectName(QStringLiteral("LensModel"));
    auto* fromFile = new QPushButton(tr("Fill In From File"));
    fromFile->setObjectName(QStringLiteral("LensFromFile"));
    fromFile->setToolTip(tr("Set camera, lens, focal length and aperture from what the clip's "
                            "file says about itself"));
    auto* status = new QLabel;
    status->setObjectName(QStringLiteral("LensStatus"));
    status->setWordWrap(true);
    group->addWidgetRow(tr("Camera"), camera);
    group->addWidgetRow(tr("Lens"), lensButton);
    group->addWidgetRow(QString(), fromFile);
    group->addWidgetRow(QString(), status);

    auto refresh = [effectId, camera, lensButton, status](const ClipData& cd) {
        const EffectInstance* e = paramaccess::effect(cd, effectId);
        if (!e)
            return;
        const lens::Database& db = lens::Database::instance();
        const lens::Camera* c = db.camera(e->params.statics.value(k::LensCamera).toString());
        const lens::Lens* l = db.lens(e->params.statics.value(k::LensModel).toString());
        // A long name must not widen the Inspector: shortened, with the full one in the tip.
        auto show = [](QPushButton* b, const QString& name) {
            const QString text = name.isEmpty() ? tr("Choose...") : name;
            b->setText(b->fontMetrics().elidedText(text, Qt::ElideMiddle, 200));
            b->setToolTip(name);
        };
        show(camera, c ? c->name() : QString());
        show(lensButton, l ? l->name() : QString());
        status->setText(l ? QString() : tr("Choose a lens to correct the picture."));
        status->setVisible(!l);
    };
    group->addHeaderRefresh(refresh);
    if (const ClipData* c = clip(clipId))
        refresh(*c);

    // Writes the chosen ids (empty = leave) and, with them, the shooting settings.
    auto apply = [this, clipId, effectId](const QString& cameraId, const QString& lensId,
                     double focal, double aperture, double distance) {
        editClip(tr("Lens Profile"), clipId, [=](ClipData& cd) {
            EffectInstance* e = paramaccess::effect(cd, effectId);
            if (!e)
                return;
            if (!cameraId.isEmpty())
                e->params.setStatic(k::LensCamera, cameraId);
            if (!lensId.isEmpty())
                e->params.setStatic(k::LensModel, lensId);
            if (focal > 0)
                e->params.setBase(k::LensFocal, focal);
            if (aperture > 0)
                e->params.setBase(k::LensAperture, aperture);
            if (distance > 0)
                e->params.setBase(k::FocusDistance, distance);
        });
    };
    // The ids stored in the effect right now.
    auto current = [this, clipId, effectId](const QString& key) {
        const ClipData* c = clip(clipId);
        const EffectInstance* e = c ? paramaccess::effect(*c, effectId) : nullptr;
        return e ? e->params.statics.value(key).toString() : QString();
    };

    connect(camera, &QPushButton::clicked, this, [this, apply] {
        const lens::Database& db = lens::Database::instance();
        const QString id = chooseProfile(this, tr("Choose Camera"),
            [&db](const QString& text, bool) {
                QVector<std::pair<QString, QString>> out;
                for (const lens::Camera* c : db.searchCameras(text))
                    out.append({c->name(), c->id()});
                return out;
            },
            false);
        const lens::Camera* c = db.camera(id);
        if (!c)
            return;
        // A camera with a built-in lens needs no second choice.
        const lens::Guess g = db.guess({c->maker, c->model, {}, 0, 0, 0});
        apply(id, g.lens ? g.lens->id() : QString(), 0, 0, 0);
    });
    connect(lensButton, &QPushButton::clicked, this, [this, apply, current] {
        const lens::Database& db = lens::Database::instance();
        const lens::Camera* c = db.camera(current(k::LensCamera));
        const QString id = chooseProfile(this, tr("Choose Lens"),
            [&db, c](const QString& text, bool all) {
                QVector<std::pair<QString, QString>> out;
                for (const lens::Lens* l : db.searchLenses(text, all ? nullptr : c))
                    out.append({l->name(), l->id()});
                return out;
            },
            c != nullptr);
        if (!id.isEmpty())
            apply({}, id, 0, 0, 0);
    });
    connect(fromFile, &QPushButton::clicked, this, [this, clipId, apply, status] {
        const ClipData* c = clip(clipId);
        const MediaItem* item = c && m_ctx.project && m_ctx.project->mediaPool()
            ? m_ctx.project->mediaPool()->item(c->mediaId)
            : nullptr;
        const lens::FileMeta meta
            = item ? media::readLensMetadata(item->path) : lens::FileMeta {};
        const lens::Guess g = lens::Database::instance().guess(meta);
        if (!g.camera && !g.lens) {
            status->setText(tr("The file does not name a camera or lens that has a profile."));
            status->setVisible(true);
            return;
        }
        apply(g.camera ? g.camera->id() : QString(), g.lens ? g.lens->id() : QString(),
            meta.focal, meta.aperture, meta.distance);
    });
}

} // namespace kk
