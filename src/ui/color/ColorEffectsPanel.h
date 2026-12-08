// SPDX-License-Identifier: GPL-3.0-or-later
// ColorEffectsPanel — the Effects palette of the Color page: the video effects of the Effects
// Library (and OpenFX / plugin effects) to put on the selected node, and the effects the node
// has, each with its parameters. The node's windows, qualifier and key limit them like its
// corrections (render/GradeEval).
#pragma once

#include "ui/inspector/ParamEditHost.h"

#include "core/TimelineData.h"

#include <QPointer>
#include <QString>
#include <QVector>

#include <utility>
#include <QWidget>

class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;
class QVBoxLayout;

namespace kk {

class ColorSession;
class ParamGroupBox;

/// Top: a search field and the library (folders as in the Effects Library; double-click or Add
/// puts the effect on the selected node, a drag onto a node of the node editor does the same).
/// Below: one parameter section per effect of the node, with an enable switch, move and remove
/// buttons. The rows are the Edit page Inspector's (ParamRow): this panel is their ParamEditHost,
/// the way the Compositing Inspector is: a stand-in clip carries the node's effects, every edit
/// lands in it and is copied into the node through a ColorSession gesture.
///
/// Thread-safety: GUI thread only.
class ColorEffectsPanel : public QWidget, public ParamEditHost
{
    Q_OBJECT
public:
    explicit ColorEffectsPanel(ColorSession* session, QWidget* parent = nullptr);

    /// The library tree (folders, then effects; UserRole holds the effect id).
    [[nodiscard]] QTreeWidget* library() const { return m_library; }
    [[nodiscard]] QLineEdit* search() const { return m_search; }
    [[nodiscard]] QPushButton* addButton() const { return m_add; }
    /// The sections of the effects on the node, in order.
    [[nodiscard]] QVector<ParamGroupBox*> sections() const { return m_sections; }
    /// Puts the effect selected in the library on the selected node. Returns its id (0: failed).
    quint64 addSelected();

    // ---- ParamEditHost ----
    [[nodiscard]] const ClipData* clip(quint64 clipId) const override;
    [[nodiscard]] int64_t localFrame(quint64 clipId) const override;
    void beginParamEdit(const QString& label) override;
    void endParamEdit() override;
    void modifyClip(quint64 clipId, const std::function<void(ClipData&)>& mutate) override;
    void editClip(const QString& label, quint64 clipId,
        const std::function<void(ClipData&)>& mutate) override;
    void seekLocalFrame(quint64, int64_t) override { }
    void setActiveParam(const ParamRef&, const ParamDescriptor&) override { }
    [[nodiscard]] QColor pickColor(const QColor& initial, const QString& title) override;

private:
    void fillLibrary(const QString& filter);
    /// The node changed: rebuild the sections when the effects' list changed, else only refresh
    /// the rows (a drag of a value must not rebuild the rows under the mouse).
    void sync();
    void rebuild();
    void refreshRows();

    QPointer<ColorSession> m_session;
    QLineEdit* m_search = nullptr;
    QTreeWidget* m_library = nullptr;
    QPushButton* m_add = nullptr;
    QLabel* m_heading = nullptr;
    QVBoxLayout* m_list = nullptr;
    QVector<ParamGroupBox*> m_sections;
    ClipData m_proxy; ///< the node's effects as a clip's (ids of the node's effects)
    quint64 m_node = 0;
    QVector<std::pair<quint64, QString>> m_shape; ///< (id, type) of the sections built
    int m_openEdits = 0;
};

} // namespace kk
