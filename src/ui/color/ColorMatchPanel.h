// SPDX-License-Identifier: GPL-3.0-or-later
// ColorMatchPanel — the Color page's Color Match palette (spec 315): a grid laid over a
// ColorChecker Classic chart in the viewer, the source and target gamma, Match, and every
// patch with its reference colour and its error before and after. The maths is
// render/ColorMatch.h; the result is a "Color Match" corrector node (RGB Mixer in linear
// light).
#pragma once

#include "render/ColorMatch.h"

#include <QWidget>

class QComboBox;
class QLabel;
class QToolButton;

namespace kk {

class ColorFrameSource;
class ColorSession;
class ColorViewerOverlay;
class ColorPatchView;

class ColorMatchPanel : public QWidget
{
    Q_OBJECT
public:
    ColorMatchPanel(ColorSession* session, ColorFrameSource* frames, ColorViewerOverlay* overlay,
        QWidget* parent = nullptr);

    /// Shows the grid over the viewer while the palette is the current one and Chart Grid is on.
    void setShown(bool shown);
    /// Solves the chart under the grid and writes the node. False (with a message in the
    /// panel) when no chart can be read there.
    bool match();
    /// Removes the Color Match node.
    void resetAll();

    [[nodiscard]] grademath::ChartGamma sourceGamma() const;
    [[nodiscard]] grademath::ChartGamma targetGamma() const;
    [[nodiscard]] const colormatch::ChartSolve& lastSolve() const { return m_solve; }

private:
    /// The grade without a Color Match node at its end (what a new match reads).
    [[nodiscard]] ClipGrade gradeBefore() const;
    void syncGrid();

    ColorSession* m_session = nullptr;
    ColorFrameSource* m_frames = nullptr;
    ColorViewerOverlay* m_overlay = nullptr;
    QComboBox* m_source = nullptr;
    QComboBox* m_target = nullptr;
    QToolButton* m_grid = nullptr;
    QToolButton* m_match = nullptr;
    QLabel* m_summary = nullptr;
    ColorPatchView* m_patches = nullptr;
    colormatch::ChartSolve m_solve;
    bool m_shown = false;
};

} // namespace kk
