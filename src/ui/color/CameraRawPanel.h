// SPDX-License-Identifier: GPL-3.0-or-later
// CameraRawPanel — the Color page's Camera Raw palette: the settings of the graded clip's media,
// changed for it and for every raw clip selected in the clips strip.
#pragma once

#include <QStringList>
#include <QWidget>

class QLabel;

namespace kk {

class CameraRawForm;
class ColorSession;
struct AppContext;
struct CameraRaw;

class CameraRawPanel : public QWidget
{
    Q_OBJECT
public:
    CameraRawPanel(AppContext& ctx, ColorSession* session, QWidget* parent = nullptr);

    /// Every setting back to its default, one undo step.
    void resetAll();
    /// Gives the media of the graded and selected raw clips @p settings, one undo step.
    bool apply(const CameraRaw& settings);

private:
    /// Media pool ids of the raw files of the graded clip (first) and the selected clips.
    [[nodiscard]] QStringList targets() const;
    void refresh();

    AppContext& m_ctx;
    ColorSession* m_session = nullptr;
    CameraRawForm* m_form = nullptr;
    QLabel* m_note = nullptr;
};

} // namespace kk
