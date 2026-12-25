// SPDX-License-Identifier: GPL-3.0-or-later
// TimelineDialogs implementation (plain QDialog / QMessageBox layouts; the look comes from the
// application style).
#include "ui/timeline/TimelineDialogs.h"

#include "core/ClipColors.h"
#include "core/Plural.h"
#include "core/Project.h"
#include "ui/common/TimecodeFormat.h"
#include "ui/dialogs/ProjectSettingsDialog.h"

#include <QAbstractButton>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QVBoxLayout>

#include <memory>

namespace kk::timelinedialogs {

namespace {

QString tr(const char* text)
{
    return QCoreApplication::translate("kk::TimelineDialogs", text);
}

QIcon swatch(const QColor& color)
{
    QPixmap pm(14, 14);
    pm.fill(color);
    return QIcon(pm);
}

} // namespace

QList<std::pair<QString, QColor>> markerColors()
{
    // The palette lives in core (core/ClipColors.h) so the EDL / CSV export can name colours.
    QList<std::pair<QString, QColor>> list;
    for (const PaletteColor& c : markerColorPalette())
        list.emplaceBack(QCoreApplication::translate("kk::ClipColors", c.name), QColor(c.rgb));
    return list;
}

QMessageBox* makeHandlesBox(QWidget* parent)
{
    // Resolve's text and buttons (#45); the check box is its "default in preferences".
    auto* box = new QMessageBox(QMessageBox::Question, tr("Insufficient Handles"),
        tr("Insufficient handles to apply transition. Some clips will be trimmed to create a "
           "transition of the requested length."),
        QMessageBox::NoButton, parent);
    box->setObjectName(QStringLiteral("InsufficientHandlesDialog"));
    QPushButton* trim = box->addButton(tr("Trim Clips"), QMessageBox::AcceptRole);
    box->addButton(QMessageBox::Cancel);
    auto* again = new QCheckBox(tr("Don't ask again"));
    again->setObjectName(QStringLiteral("DontAskAgain"));
    box->setCheckBox(again);
    box->setDefaultButton(trim);
    return box;
}

HandleChoice askHandles(QWidget* parent)
{
    const std::unique_ptr<QMessageBox> box(makeHandlesBox(parent));
    box->exec();
    QPushButton* trim = nullptr;
    for (QAbstractButton* b : box->buttons()) {
        if (box->buttonRole(b) == QMessageBox::AcceptRole)
            trim = qobject_cast<QPushButton*>(b);
    }
    if (box->clickedButton() != trim)
        return HandleChoice::Cancel;
    if (box->checkBox()->isChecked())
        QSettings().setValue(QStringLiteral("edit/transitionTrimAsk"), false);
    return HandleChoice::TrimClips;
}

bool editMarker(QWidget* parent, Marker& marker, bool clipMarker, Rational fps)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(clipMarker ? tr("Clip Marker") : tr("Timeline Marker"));
    auto* form = new QFormLayout;
    auto* name = new QLineEdit(marker.name);
    auto* color = new QComboBox;
    int current = 0;
    const auto colors = markerColors();
    for (int i = 0; i < colors.size(); ++i) {
        color->addItem(swatch(colors[i].second), colors[i].first, colors[i].second);
        if (colors[i].second == marker.color)
            current = i;
    }
    if (marker.color.isValid() && color->findData(marker.color) < 0) {
        color->addItem(swatch(marker.color), marker.color.name(), marker.color);
        current = color->count() - 1;
    }
    color->setCurrentIndex(current);
    // Duration as a timecode: 00:00:00:01 is a single-frame marker (spec 18.11).
    auto* duration = new QLineEdit(timecode::format(marker.duration, fps));
    duration->setObjectName(QStringLiteral("MarkerDuration"));
    duration->setToolTip(tr("Length of the marker (hh:mm:ss:ff); one frame = a single marker"));
    auto* note = new QPlainTextEdit(marker.note);
    note->setTabChangesFocus(true);
    form->addRow(tr("Name"), name);
    form->addRow(tr("Color"), color);
    form->addRow(tr("Duration"), duration);
    form->addRow(tr("Notes"), note);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto* layout = new QVBoxLayout(&dialog);
    layout->addLayout(form);
    layout->addWidget(buttons);
    name->selectAll();
    if (dialog.exec() != QDialog::Accepted)
        return false;
    marker.name = name->text();
    marker.color = color->currentData().value<QColor>();
    marker.note = note->toPlainText();
    if (const auto frames = timecode::parse(duration->text(), fps); frames && *frames > 0)
        marker.duration = *frames;
    return true;
}

std::optional<PasteAttributeSet> askPasteAttributes(QWidget* parent, bool remove)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(remove ? tr("Remove Attributes") : tr("Paste Attributes"));
    const PasteAttributeSet defaults;
    auto* videoBox = new QGroupBox(tr("Video Attributes"));
    auto* transform = new QCheckBox(tr("Transform, Cropping and Composite"));
    auto* effects = new QCheckBox(tr("Effects"));
    auto* audioBox = new QGroupBox(tr("Audio Attributes"));
    auto* volume = new QCheckBox(tr("Volume"));
    auto* pan = new QCheckBox(tr("Pan"));
    auto* audioEffects = new QCheckBox(tr("Effects"));
    auto* otherBox = new QGroupBox(tr("Other"));
    auto* speed = new QCheckBox(tr("Speed Change"));
    transform->setChecked(defaults.transform);
    effects->setChecked(defaults.effects);
    volume->setChecked(defaults.volume);
    pan->setChecked(defaults.pan);
    audioEffects->setChecked(defaults.audioEffects);
    speed->setChecked(defaults.speed);
    (new QVBoxLayout(videoBox))->addWidget(transform);
    videoBox->layout()->addWidget(effects);
    (new QVBoxLayout(audioBox))->addWidget(volume);
    audioBox->layout()->addWidget(pan);
    audioBox->layout()->addWidget(audioEffects);
    (new QVBoxLayout(otherBox))->addWidget(speed);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(remove ? tr("Remove") : tr("Apply"));
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto* layout = new QVBoxLayout(&dialog);
    layout->addWidget(videoBox);
    layout->addWidget(audioBox);
    layout->addWidget(otherBox);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return std::nullopt;
    PasteAttributeSet s;
    s.transform = transform->isChecked();
    s.effects = effects->isChecked();
    s.volume = volume->isChecked();
    s.pan = pan->isChecked();
    s.audioEffects = audioEffects->isChecked();
    s.speed = speed->isChecked();
    return s;
}

std::optional<QString> askName(QWidget* parent, const QString& title, const QString& label,
    const QString& suggestion, const QString& okText)
{
    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("NameDialog"));
    dialog.setWindowTitle(title);
    auto* layout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout;
    auto* edit = new QLineEdit(suggestion);
    edit->setObjectName(QStringLiteral("Name"));
    edit->selectAll();
    edit->setMinimumWidth(260);
    form->addRow(label, edit);
    layout->addLayout(form);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(okText);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return std::nullopt;
    return edit->text();
}

std::optional<TimelineController::NewTimelineOptions> askNewTimeline(
    QWidget* parent, const TimelineController::NewTimelineOptions& suggestion, Rational fps)
{
    const auto tr
        = [](const char* text) { return QCoreApplication::translate("kk::timelinedialogs", text); };
    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("NewTimelineDialog"));
    dialog.setWindowTitle(tr("Create New Timeline"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout;
    auto* start = new QLineEdit(timecode::format(suggestion.startTimecode, fps));
    start->setObjectName(QStringLiteral("StartTimecode"));
    start->setInputMask(QStringLiteral("99:99:99:99"));
    form->addRow(tr("Start Timecode"), start);
    auto* name = new QLineEdit(suggestion.name);
    name->setObjectName(QStringLiteral("Name"));
    name->setMinimumWidth(260);
    form->addRow(tr("Timeline Name"), name);
    auto* video = new QSpinBox;
    video->setObjectName(QStringLiteral("VideoTracks"));
    auto* audio = new QSpinBox;
    audio->setObjectName(QStringLiteral("AudioTracks"));
    for (QSpinBox* spin : {video, audio})
        spin->setRange(1, 32);
    video->setValue(suggestion.videoTracks);
    audio->setValue(suggestion.audioTracks);
    form->addRow(tr("No. of Video Tracks"), video);
    form->addRow(tr("No. of Audio Tracks"), audio);
    auto* audioType = new QComboBox;
    audioType->setObjectName(QStringLiteral("AudioTrackType"));
    audioType->addItem(tr("Stereo"), false);
    audioType->addItem(tr("Mono"), true);
    audioType->setCurrentIndex(suggestion.monoAudio ? 1 : 0);
    form->addRow(tr("Audio Track Type"), audioType);
    auto* empty = new QCheckBox(tr("Empty Timeline"));
    empty->setObjectName(QStringLiteral("EmptyTimeline"));
    empty->setChecked(suggestion.empty);
    empty->setToolTip(tr("Unchecked, the clips selected in the media pool are added to the new "
                         "timeline."));
    form->addRow(QString(), empty);
    auto* useProject = new QCheckBox(tr("Use Project Settings"));
    useProject->setObjectName(QStringLiteral("UseProjectSettings"));
    useProject->setChecked(suggestion.useProjectSettings);
    form->addRow(QString(), useProject);
    // Own format: only while Use Project Settings is off.
    auto* width = new QSpinBox;
    width->setObjectName(QStringLiteral("TimelineWidth"));
    auto* height = new QSpinBox;
    height->setObjectName(QStringLiteral("TimelineHeight"));
    for (QSpinBox* spin : {width, height}) {
        spin->setRange(16, 8192);
        spin->setSuffix(QStringLiteral(" px"));
    }
    width->setValue(suggestion.width > 0 ? suggestion.width : 1920);
    height->setValue(suggestion.height > 0 ? suggestion.height : 1080);
    auto* rate = new QComboBox;
    rate->setObjectName(QStringLiteral("TimelineFrameRate"));
    for (const Rational& r : ProjectSettingsDialog::frameRates())
        rate->addItem(QStringLiteral("%1 fps").arg(QString::number(r.toDouble(), 'g', 5)),
            QVariant::fromValue(QPoint(r.num, r.den)));
    const Rational startRate = suggestion.fps.isValid() ? suggestion.fps : fps;
    rate->setCurrentIndex(std::max(0, rate->findData(QPoint(startRate.num, startRate.den))));
    form->addRow(tr("Timeline resolution"), width);
    form->addRow(QString(), height);
    form->addRow(tr("Timeline frame rate"), rate);
    const auto syncFormat = [=] {
        for (QWidget* w : {static_cast<QWidget*>(width), static_cast<QWidget*>(height),
                 static_cast<QWidget*>(rate)})
            w->setEnabled(!useProject->isChecked());
    };
    QObject::connect(useProject, &QCheckBox::toggled, &dialog, syncFormat);
    syncFormat();
    layout->addLayout(form);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Create"));
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    // The name is what people change: it has the focus, selected, as in askName().
    name->selectAll();
    name->setFocus();
    if (dialog.exec() != QDialog::Accepted)
        return std::nullopt;
    TimelineController::NewTimelineOptions result = suggestion;
    result.name = name->text();
    result.videoTracks = video->value();
    result.audioTracks = audio->value();
    result.monoAudio = audioType->currentData().toBool();
    result.empty = empty->isChecked();
    result.useProjectSettings = useProject->isChecked();
    if (!result.useProjectSettings) {
        result.width = width->value();
        result.height = height->value();
        const QPoint r = rate->currentData().toPoint();
        result.fps = Rational {r.x(), r.y()};
    }
    if (const auto frames = timecode::parse(start->text(), fps))
        result.startTimecode = *frames;
    return result;
}

void editTimelineSettings(QWidget* parent, Project& project, quint64 uid)
{
    const auto data = project.timelineData(uid);
    if (!data)
        return;
    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("TimelineSettingsDialog"));
    dialog.setWindowTitle(QCoreApplication::translate("kk::timelinedialogs", "Timeline Settings")
        + QStringLiteral(" - ") + data->name);
    auto* layout = new QVBoxLayout(&dialog);
    auto* follow
        = new QCheckBox(QCoreApplication::translate("kk::timelinedialogs", "Use project settings"));
    follow->setObjectName(QStringLiteral("UseProjectSettings"));
    follow->setChecked(data->useProjectSettings);
    layout->addWidget(follow);
    auto* box = new QGroupBox(QCoreApplication::translate("kk::timelinedialogs", "Format"));
    auto* form = new QFormLayout(box);
    auto* width = new QSpinBox;
    auto* height = new QSpinBox;
    for (QSpinBox* spin : {width, height}) {
        spin->setRange(16, 8192);
        spin->setSuffix(QStringLiteral(" px"));
    }
    width->setValue(data->width);
    height->setValue(data->height);
    width->setObjectName(QStringLiteral("TimelineWidth"));
    height->setObjectName(QStringLiteral("TimelineHeight"));
    // Resolve's resolution presets above the sizes (Custom unlocks them).
    auto* presets = new QComboBox;
    presets->setObjectName(QStringLiteral("TimelineResolution"));
    ProjectSettingsDialog::bindResolutionPresets(presets, width, height);
    form->addRow(
        QCoreApplication::translate("kk::timelinedialogs", "Timeline resolution"), presets);
    auto* size = new QHBoxLayout;
    size->addWidget(width);
    size->addWidget(new QLabel(QStringLiteral("x")));
    size->addWidget(height);
    form->addRow(QString(), size);
    auto* fps = new QComboBox;
    for (const Rational& r : ProjectSettingsDialog::frameRates())
        fps->addItem(QStringLiteral("%1 fps").arg(QString::number(r.toDouble(), 'g', 5)),
            QVariant::fromValue(QPoint(r.num, r.den)));
    int index = fps->findData(QPoint(data->fps.num, data->fps.den));
    if (index < 0) {
        fps->addItem(QStringLiteral("%1 fps").arg(QString::number(data->fps.toDouble(), 'g', 5)),
            QVariant::fromValue(QPoint(data->fps.num, data->fps.den)));
        index = fps->count() - 1;
    }
    fps->setCurrentIndex(index);
    form->addRow(QCoreApplication::translate("kk::timelinedialogs", "Timeline frame rate"), fps);
    // A timeline with clips can change its frame rate: the clips, markers and keyframes are
    // converted so they stay at the same time (spec 25.13); the user is asked first.
    const bool hasClips = data->duration() > 0;
    auto* rateNote = new QLabel;
    rateNote->setObjectName(QStringLiteral("TimelineFrameRateNote"));
    rateNote->setWordWrap(true);
    rateNote->setVisible(hasClips);
    rateNote->setText(QCoreApplication::translate("kk::timelinedialogs",
        "This timeline has clips. Changing the frame rate keeps every clip, marker and "
        "keyframe at the same time (a clip edge can move by up to half a frame)."));
    form->addRow(QString(), rateNote);
    layout->addWidget(box);
    box->setEnabled(!follow->isChecked());
    QObject::connect(follow, &QCheckBox::toggled, box, [box](bool on) { box->setEnabled(!on); });
    // Starting timecode (spec 25.12): the record timecode of the timeline's first frame.
    auto* startForm = new QFormLayout;
    auto* start = new QLineEdit(timecode::format(data->startTimecode, data->fps));
    start->setObjectName(QStringLiteral("StartingTimecode"));
    start->setInputMask(QStringLiteral("99:99:99:99"));
    startForm->addRow(
        QCoreApplication::translate("kk::timelinedialogs", "Starting timecode"), start);
    // Audio main bus format: stereo, mono, or 5.1 / 7.1 surround (the mixer then pans in a room
    // and exports that many channels).
    auto* busFormat = new QComboBox;
    busFormat->setObjectName(QStringLiteral("TimelineBusFormat"));
    busFormat->addItem(
        QCoreApplication::translate("kk::timelinedialogs", "Stereo"), int(BusFormat::Stereo));
    busFormat->addItem(QCoreApplication::translate("kk::timelinedialogs", "5.1 Surround"),
        int(BusFormat::Surround51));
    busFormat->addItem(QCoreApplication::translate("kk::timelinedialogs", "7.1 Surround"),
        int(BusFormat::Surround71));
    busFormat->addItem(
        QCoreApplication::translate("kk::timelinedialogs", "Mono"), int(BusFormat::Mono));
    busFormat->setCurrentIndex(std::max(0, busFormat->findData(int(data->mixer.format))));
    startForm->addRow(
        QCoreApplication::translate("kk::timelinedialogs", "Audio main bus format"), busFormat);
    auto* busNote = new QLabel;
    busNote->setObjectName(QStringLiteral("TimelineBusFormatNote"));
    busNote->setWordWrap(true);
    startForm->addRow(QString(), busNote);
    auto describe = [busFormat, busNote] {
        switch (BusFormat(busFormat->currentData().toInt())) {
        case BusFormat::Surround51:
            busNote->setText(QCoreApplication::translate("kk::timelinedialogs",
                "In 5.1 the tracks are panned in a room and the file has six channels (L R C LFE "
                "Ls Rs)."));
            break;
        case BusFormat::Surround71:
            busNote->setText(QCoreApplication::translate("kk::timelinedialogs",
                "In 7.1 the tracks are panned in a room and the file has eight channels (L R C "
                "LFE Lb Rb Ls Rs)."));
            break;
        case BusFormat::Mono:
            busNote->setText(QCoreApplication::translate("kk::timelinedialogs",
                "In mono the left and right side are averaged and the file has one channel."));
            break;
        case BusFormat::Stereo:
            busNote->clear();
            break;
        }
    };
    QObject::connect(busFormat, &QComboBox::currentIndexChanged, busNote, describe);
    describe();
    layout->addLayout(startForm);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return;
    const QPoint rate = fps->currentData().toPoint();
    const bool followProject = follow->isChecked();
    const Rational chosen {rate.x(), rate.y()};
    const Rational target = followProject ? project.settings().fps : chosen;
    const bool convert = hasClips && target.isValid() && target != data->fps;
    if (convert) {
        const auto answer = QMessageBox::question(parent,
            QCoreApplication::translate("kk::timelinedialogs", "Change Frame Rate"),
            QCoreApplication::translate("kk::timelinedialogs",
                "Change the frame rate of \"%1\" from %2 to %3 fps?\n\nClips, markers and "
                "effects stay at the same time and the keyframes are re-timed. A clip edge can "
                "move by up to half a frame. You can undo this.")
                .arg(data->name, QString::number(data->fps.toDouble(), 'g', 5),
                    QString::number(target.toDouble(), 'g', 5)),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Yes);
        if (answer != QMessageBox::Yes)
            return;
    }
    project.beginEdit(QCoreApplication::translate("kk::timelinedialogs", "Timeline Settings"));
    if (convert) {
        // Leave the project settings first, so the project's own rate stays when this timeline
        // is given its own.
        if (data->useProjectSettings && !followProject)
            project.setTimelineFormat(uid, false, width->value(), height->value(), data->fps);
        project.convertTimelineFrameRate(uid, target, true);
    }
    project.setTimelineFormat(uid, followProject, width->value(), height->value(), chosen);
    if (const auto now = project.timelineData(uid)) {
        if (const auto frames = timecode::parse(start->text(), now->fps);
            frames && start->text() != timecode::format(data->startTimecode, data->fps))
            project.setTimelineStartTimecode(uid, *frames);
        project.setTimelineBusFormat(uid, BusFormat(busFormat->currentData().toInt()));
    }
    project.endEdit();
}

bool editStartingTimecode(QWidget* parent, Project& project, quint64 uid)
{
    const auto data = project.timelineData(uid);
    if (!data)
        return false;
    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("StartingTimecodeDialog"));
    dialog.setWindowTitle(QCoreApplication::translate("kk::timelinedialogs", "Starting Timecode"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout;
    const QString before = timecode::format(data->startTimecode, data->fps);
    auto* edit = new QLineEdit(before);
    edit->setObjectName(QStringLiteral("StartingTimecode"));
    edit->setInputMask(QStringLiteral("99:99:99:99"));
    form->addRow(QCoreApplication::translate("kk::timelinedialogs", "Starting timecode"), edit);
    layout->addLayout(form);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted || edit->text() == before)
        return false;
    const auto frames = timecode::parse(edit->text(), data->fps);
    return frames && project.setTimelineStartTimecode(uid, *frames);
}

} // namespace kk::timelinedialogs
