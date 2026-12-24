// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/color/CameraRawPanel.h"

#include "core/EditOps.h"
#include "core/MediaPool.h"
#include "core/Project.h"
#include "media/RawDevelop.h"
#include "ui/color/ColorSession.h"
#include "ui/common/AppContext.h"
#include "ui/common/CameraRawForm.h"

#include <QLabel>
#include <QScrollArea>
#include <QVBoxLayout>

namespace kk {

CameraRawPanel::CameraRawPanel(AppContext& ctx, ColorSession* session, QWidget* parent)
    : QWidget(parent)
    , m_ctx(ctx)
    , m_session(session)
{
    setObjectName(QStringLiteral("CameraRawPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 4, 6, 4);
    m_note = new QLabel;
    m_note->setObjectName(QStringLiteral("CameraRawNote"));
    m_note->setWordWrap(true);
    layout->addWidget(m_note);
    auto* scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    m_form = new CameraRawForm;
    m_form->setCompact();
    scroll->setWidget(m_form);
    scroll->viewport()->setAutoFillBackground(false);
    m_form->setAutoFillBackground(false);
    layout->addWidget(scroll, 1);
    connect(m_form, &CameraRawForm::changed, this, &CameraRawPanel::apply);
    connect(session, &ColorSession::clipChanged, this, &CameraRawPanel::refresh);
    connect(session, &ColorSession::gradeChanged, this, &CameraRawPanel::refresh);
    connect(session, &ColorSession::selectedClipsChanged, this, &CameraRawPanel::refresh);
    refresh();
}

QStringList CameraRawPanel::targets() const
{
    QStringList out;
    if (!m_ctx.project)
        return out;
    QVector<quint64> clips {m_session->clipId()};
    clips += m_session->selectedClips();
    const TimelineData& data = m_ctx.project->timeline()->data();
    for (const quint64 id : std::as_const(clips)) {
        const ClipData* clip = editops::clipById(data, id);
        if (!clip || clip->kind != ClipKind::Media || out.contains(clip->mediaId))
            continue;
        const MediaItem* item = m_ctx.project->mediaPool()->item(clip->mediaId);
        if (item && item->kind == MediaItemKind::File && media::isRawPath(item->path))
            out.append(clip->mediaId);
    }
    return out;
}

void CameraRawPanel::refresh()
{
    const QStringList ids = targets();
    m_form->setEnabled(!ids.isEmpty());
    m_note->setText(ids.isEmpty() ? tr("The current clip is not a camera RAW file.")
            : ids.size() > 1      ? tr("Changes apply to %n raw file(s).", nullptr, int(ids.size()))
                                  : QString());
    m_note->setVisible(!m_note->text().isEmpty());
    m_form->setSettings(ids.isEmpty()
            ? CameraRaw {}
            : m_ctx.project->mediaPool()->item(ids.front())->attributes.cameraRaw);
}

bool CameraRawPanel::apply(const CameraRaw& settings)
{
    const QStringList ids = targets();
    if (ids.isEmpty())
        return false;
    bool changed = false;
    m_ctx.project->beginEdit(tr("Camera Raw"));
    for (const QString& id : ids) {
        ClipAttributes a = m_ctx.project->mediaPool()->item(id)->attributes;
        if (a.cameraRaw == settings)
            continue;
        a.cameraRaw = settings;
        m_ctx.project->mediaPool()->setItemAttributes(id, a);
        changed = true;
    }
    if (changed)
        m_ctx.project->endEdit();
    else
        m_ctx.project->cancelEdit();
    refresh();
    return changed;
}

void CameraRawPanel::resetAll()
{
    apply(CameraRaw {});
}

} // namespace kk
