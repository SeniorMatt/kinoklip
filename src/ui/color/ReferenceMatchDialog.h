// SPDX-License-Identifier: GPL-3.0-or-later
// ReferenceMatchDialog — Color page > LUTs > Match Reference (spec 381): a still of the
// gallery, a media pool item or any picture or video file is the reference; the current clip
// gets a "Reference Match" node with a 3D LUT that brings its colours close to it
// (render/ReferenceMatch.h). Strength is the node's Key Output Gain.
#pragma once

#include "render/ColorMatch.h"

#include <QDialog>
#include <QImage>
#include <QPointer>

#include <vector>

class QComboBox;
class QLabel;
class QSlider;

namespace kk {

class ColorFrameSource;
class ColorSession;
class Project;

class ReferenceMatchDialog : public QDialog
{
    Q_OBJECT
public:
    /// @p stillId preselects a gallery still (ColorGallery's ids; 0: the first reference).
    ReferenceMatchDialog(ColorSession* session, Project* project, ColorFrameSource* frames,
        quint64 stillId = 0, QWidget* parent = nullptr);

    [[nodiscard]] QComboBox* referenceBox() const { return m_reference; }
    [[nodiscard]] QSlider* strengthSlider() const { return m_strength; }
    /// Adds the picture or video @p path as a reference and selects it.
    void addFile(const QString& path);
    /// The match as a node on the current clip, one undo step. False with a reason in @p error.
    bool apply(QString* error = nullptr);
    /// Writes the match at the chosen strength as a .cube file.
    bool exportLut(const QString& path, QString* error = nullptr);

private:
    [[nodiscard]] std::vector<colormatch::Rgb> referenceSamples() const;
    /// The table that matches the current clip to the chosen reference.
    [[nodiscard]] QVector<float> table(QString* error);
    void showPreview();

    QPointer<ColorSession> m_session;
    Project* m_project = nullptr;
    QPointer<ColorFrameSource> m_frames;
    QComboBox* m_reference = nullptr;
    QLabel* m_preview = nullptr;
    QSlider* m_strength = nullptr;
};

} // namespace kk
