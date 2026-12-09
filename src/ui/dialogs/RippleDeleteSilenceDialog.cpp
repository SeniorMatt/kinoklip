// SPDX-License-Identifier: GPL-3.0-or-later
// RippleDeleteSilenceDialog implementation.
#include "ui/dialogs/RippleDeleteSilenceDialog.h"

#include "core/EditOps.h"
#include "core/MediaPool.h"
#include "core/Plural.h"
#include "core/Project.h"
#include "core/SelectionModel.h"
#include "core/Timeline.h"
#include "ui/common/DialogSizing.h"
#include "ui/dialogs/NormalizeAudioDialog.h"

#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>

namespace kk {

namespace ops = editops;

namespace {

constexpr int kPollMs = 50;

} // namespace

QVector<quint64> silenceTargets(const Project& project, const SelectionModel& selection)
{
    const TimelineData& d = project.timeline()->data();
    QVector<quint64> out;
    QSet<quint64> groups;
    for (const quint64 id : normalizeTargets(project, selection)) {
        const ClipData* c = ops::clipById(d, id);
        if (!c)
            continue;
        if (c->linkGroup != 0 && groups.contains(c->linkGroup))
            continue; // the other half of a linked pair: it follows the first one's cuts
        if (c->linkGroup != 0)
            groups.insert(c->linkGroup);
        out.append(id);
    }
    return out;
}

RippleDeleteSilenceDialog::RippleDeleteSilenceDialog(
    Project* project, QVector<quint64> clipIds, QWidget* parent)
    : QDialog(parent)
    , m_project(project)
    , m_clips(std::move(clipIds))
{
    setObjectName(QStringLiteral("RippleDeleteSilenceDialog"));
    setWindowTitle(tr("Ripple Delete Silence"));
    QSettings settings;
    settings.beginGroup(QStringLiteral("rippleDeleteSilence"));

    m_threshold = new QDoubleSpinBox;
    m_threshold->setObjectName(QStringLiteral("SilenceThreshold"));
    m_threshold->setRange(-90.0, -1.0);
    m_threshold->setDecimals(1);
    m_threshold->setSuffix(tr(" dB"));
    m_threshold->setValue(settings.value(QStringLiteral("threshold"), -40.0).toDouble());
    m_threshold->setToolTip(tr("Audio quieter than this counts as silence"));
    auto millis = [&](const char* name, const QString& key, int value, const QString& tip) {
        auto* box = new QSpinBox;
        box->setObjectName(QString::fromLatin1(name));
        box->setRange(0, 60000);
        box->setSingleStep(50);
        box->setSuffix(tr(" ms"));
        box->setValue(settings.value(key, value).toInt());
        box->setToolTip(tip);
        return box;
    };
    m_minSilence = millis("SilenceMinLength", QStringLiteral("minLength"), 500,
        tr("Silent parts shorter than this stay"));
    m_minSilence->setRange(10, 60000);
    m_padBefore = millis("SilencePadBefore", QStringLiteral("padBefore"), 100,
        tr("Audio kept before the speech that follows a silent part"));
    m_padAfter = millis("SilencePadAfter", QStringLiteral("padAfter"), 100,
        tr("Audio kept after the speech that comes before a silent part"));
    m_fade = new QSpinBox;
    m_fade->setObjectName(QStringLiteral("SilenceFade"));
    m_fade->setRange(0, 60);
    m_fade->setSuffix(tr(" frames"));
    m_fade->setSpecialValueText(tr("None"));
    m_fade->setValue(settings.value(QStringLiteral("fade"), 0).toInt());
    m_fade->setToolTip(tr("Audio fade out and fade in at every new cut"));

    auto* form = new QFormLayout;
    form->addRow(tr("Threshold"), m_threshold);
    form->addRow(tr("Minimum silence length"), m_minSilence);
    form->addRow(tr("Padding before"), m_padBefore);
    form->addRow(tr("Padding after"), m_padAfter);
    form->addRow(tr("Audio fade at cuts"), m_fade);

    m_preview = new QLabel;
    m_preview->setObjectName(QStringLiteral("SilencePreview"));
    m_progress = new QProgressBar;
    m_progress->setObjectName(QStringLiteral("SilenceProgress"));
    m_progress->setRange(0, 1000);
    m_progress->setTextVisible(false);

    m_buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    m_buttons->button(QDialogButtonBox::Ok)->setText(tr("Ripple Delete Silence"));
    m_buttons->button(QDialogButtonBox::Ok)->setEnabled(false);
    connect(m_buttons, &QDialogButtonBox::accepted, this, [this] {
        applyCuts();
        QDialog::accept();
    });
    connect(m_buttons, &QDialogButtonBox::rejected, this, &RippleDeleteSilenceDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(m_preview);
    layout->addWidget(m_progress);
    layout->addWidget(m_buttons);

    for (QDoubleSpinBox* box : {m_threshold})
        connect(box, &QDoubleSpinBox::valueChanged, this, [this] { refresh(); });
    for (QSpinBox* box : {m_minSilence, m_padBefore, m_padAfter, m_fade})
        connect(box, &QSpinBox::valueChanged, this, [this] { refresh(); });

    // The sources are copied now: the worker never touches the project.
    const TimelineData& d = project->timeline()->data();
    std::vector<audionorm::Source> sources;
    for (const quint64 id : std::as_const(m_clips)) {
        audionorm::Source s;
        if (const ClipData* c = ops::clipById(d, id)) {
            const MediaItem* item = project->mediaPool()->item(c->mediaId);
            s = silencecut::sourceOf(d, item ? item->path : QString(), *c);
        }
        sources.push_back(s);
    }
    m_preview->setText(tr("Analysing the audio…"));
    m_shared = std::make_shared<Shared>();
    m_future = QtConcurrent::run([sources, shared = m_shared] {
        std::vector<silencecut::Levels> out;
        const double count = double(std::max<size_t>(1, sources.size()));
        for (size_t i = 0; i < sources.size(); ++i) {
            if (shared->cancel)
                break;
            out.push_back(silencecut::analyse(sources[i], &shared->cancel,
                [&](double f) { shared->permille = int(1000.0 * (double(i) + f) / count); }));
        }
        return out;
    });
    m_poll = new QTimer(this);
    m_poll->setInterval(kPollMs);
    connect(m_poll, &QTimer::timeout, this, &RippleDeleteSilenceDialog::pollProgress);
    m_poll->start();
    setMinimumWidth(380);
    dialogsizing::fit(this);
}

RippleDeleteSilenceDialog::~RippleDeleteSilenceDialog()
{
    if (m_shared)
        m_shared->cancel = true;
    if (m_future.isValid())
        m_future.waitForFinished();
}

silencecut::Params RippleDeleteSilenceDialog::params() const
{
    silencecut::Params p;
    p.thresholdDb = m_threshold->value();
    p.minSilenceSec = m_minSilence->value() / 1000.0;
    p.padBeforeSec = m_padBefore->value() / 1000.0;
    p.padAfterSec = m_padAfter->value() / 1000.0;
    p.fadeFrames = m_fade->value();
    return p;
}

void RippleDeleteSilenceDialog::setParams(const silencecut::Params& p)
{
    m_threshold->setValue(p.thresholdDb);
    m_minSilence->setValue(int(p.minSilenceSec * 1000.0 + 0.5));
    m_padBefore->setValue(int(p.padBeforeSec * 1000.0 + 0.5));
    m_padAfter->setValue(int(p.padAfterSec * 1000.0 + 0.5));
    m_fade->setValue(p.fadeFrames);
}

bool RippleDeleteSilenceDialog::isAnalysing() const
{
    return m_future.isValid();
}

void RippleDeleteSilenceDialog::waitForAnalysis()
{
    if (m_future.isValid())
        m_future.waitForFinished();
    pollProgress();
}

QString RippleDeleteSilenceDialog::previewText() const
{
    return m_preview->text();
}

void RippleDeleteSilenceDialog::pollProgress()
{
    if (m_shared)
        m_progress->setValue(m_shared->permille);
    if (m_future.isValid() && m_future.isFinished()) {
        m_poll->stop();
        finishAnalysis();
    }
}

void RippleDeleteSilenceDialog::finishAnalysis()
{
    m_levels = m_future.result();
    m_future = {};
    m_progress->setVisible(false);
    if (m_shared && m_shared->cancel)
        return;
    refresh();
}

void RippleDeleteSilenceDialog::refresh()
{
    if (m_future.isValid())
        return; // still analysing
    const TimelineData& d = m_project->timeline()->data();
    const silencecut::Params p = params();
    m_plans.clear();
    int skipped = 0;
    for (size_t i = 0; i < size_t(m_clips.size()); ++i) {
        silencecut::Levels none;
        silencecut::Plan plan = silencecut::planClip(
            d, m_clips[qsizetype(i)], i < m_levels.size() ? m_levels[i] : none, p);
        if (!plan.skipReason.isEmpty())
            ++skipped;
        m_plans.push_back(std::move(plan));
    }
    const int n = silencecut::count(m_plans);
    QString text = plural(n, tr("%n silent part"), tr("%n silent parts"))
        + tr(", %1 s").arg(silencecut::seconds(m_plans, d.fps), 0, 'f', 1);
    if (skipped > 0)
        text += QLatin1Char('\n') + plural(skipped, tr("%n clip skipped (speed change or no audio)"),
                      tr("%n clips skipped (speed change or no audio)"));
    m_preview->setText(text);
    m_buttons->button(QDialogButtonBox::Ok)->setEnabled(n > 0);
}

int RippleDeleteSilenceDialog::applyCuts()
{
    waitForAnalysis();
    refresh();
    const silencecut::Params p = params();
    QSettings settings;
    settings.beginGroup(QStringLiteral("rippleDeleteSilence"));
    settings.setValue(QStringLiteral("threshold"), p.thresholdDb);
    settings.setValue(QStringLiteral("minLength"), m_minSilence->value());
    settings.setValue(QStringLiteral("padBefore"), m_padBefore->value());
    settings.setValue(QStringLiteral("padAfter"), m_padAfter->value());
    settings.setValue(QStringLiteral("fade"), p.fadeFrames);
    if (silencecut::count(m_plans) == 0)
        return 0;
    m_project->beginEdit(tr("Ripple Delete Silence"));
    const int made = silencecut::apply(m_project->timeline()->mutableData(), m_plans, p);
    m_project->endEdit();
    return made;
}

void RippleDeleteSilenceDialog::reject()
{
    if (m_future.isValid()) {
        m_shared->cancel = true;
        m_poll->stop();
        m_future.waitForFinished();
        m_future = {};
    }
    QDialog::reject();
}

} // namespace kk
