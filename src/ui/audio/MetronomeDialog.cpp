// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/audio/MetronomeDialog.h"

#include "playback/Metronome.h"

#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QSlider>
#include <QSpinBox>

#include <cmath>

namespace kk::metronome {

std::unique_ptr<QDialog> makeDialog(QWidget* parent)
{
    const auto tr = [](const char* text) {
        return QCoreApplication::translate("kk::MetronomeDialog", text);
    };
    Metronome& m = Metronome::shared();
    auto dialog = std::make_unique<QDialog>(parent);
    dialog->setObjectName(QStringLiteral("MetronomeDialog"));
    dialog->setWindowTitle(tr("Metronome"));
    auto* form = new QFormLayout(dialog.get());
    auto* tempo = new QDoubleSpinBox(dialog.get());
    tempo->setObjectName(QStringLiteral("metronomeBpm"));
    tempo->setRange(Metronome::kMinBpm, Metronome::kMaxBpm);
    tempo->setValue(m.bpm());
    auto* beats = new QSpinBox(dialog.get());
    beats->setObjectName(QStringLiteral("metronomeBeats"));
    beats->setRange(1, Metronome::kMaxBeats);
    beats->setValue(m.beatsPerBar());
    auto* level = new QSlider(Qt::Horizontal, dialog.get());
    level->setObjectName(QStringLiteral("metronomeLevel"));
    level->setRange(0, 100);
    level->setValue(int(std::lround(m.level() * 100)));
    form->addRow(tr("Beats per minute"), tempo);
    form->addRow(tr("Beats per bar"), beats);
    form->addRow(tr("Level"), level);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog.get());
    form->addRow(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog.get(), &QDialog::reject);
    QObject::connect(tempo, &QDoubleSpinBox::valueChanged, dialog.get(),
        [&m](double v) { m.setBpm(v); });
    QObject::connect(beats, &QSpinBox::valueChanged, dialog.get(),
        [&m](int v) { m.setBeatsPerBar(v); });
    QObject::connect(level, &QSlider::valueChanged, dialog.get(),
        [&m](int v) { m.setLevel(v / 100.0); });
    return dialog;
}

void editSettings(QWidget* parent)
{
    makeDialog(parent)->exec();
    Metronome::shared().save();
}

} // namespace kk::metronome
