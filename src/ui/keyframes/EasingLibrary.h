// SPDX-License-Identifier: GPL-3.0-or-later
// EasingLibrary — the easing preset picker (spec 15.26): thumbnails of the built-in and the
// user's own curves. One widget shared by the Edit page's Keyframes panel and the Compositing
// Spline / Keyframes panels (all three are one KeyframesPanel). User presets live in the user
// settings (key "easing/user", a JSON array).
#pragma once

#include "core/Easing.h"

#include <QWidget>

class QListWidget;
class QPushButton;

namespace kk {

class EasingLibrary : public QWidget
{
    Q_OBJECT

public:
    explicit EasingLibrary(QWidget* parent = nullptr);

    /// The user's presets from the settings (malformed entries dropped).
    [[nodiscard]] static QVector<easing::Preset> userPresets();
    /// Stores a new user preset made of @p shape (Bezier) under @p name; returns it (new id).
    static easing::Preset addUserPreset(const QString& name, const easing::Preset& shape);
    /// Renames the user preset @p id; false if there is none or @p name is empty.
    static bool renameUserPreset(const QString& id, const QString& name);
    /// Deletes the user preset @p id; false if there is none.
    static bool deleteUserPreset(const QString& id);

    /// The thumbnail of @p preset, @p size in device-independent pixels, drawn with @p palette.
    [[nodiscard]] static QPixmap thumbnail(
        const easing::Preset& preset, const QSize& size, const QPalette& palette, qreal dpr = 1.0);

    /// Rebuilds the list from the built-ins and the settings.
    void reload();
    /// Enables the "Save curve" button (the panel knows if a segment is selected).
    void setCanSave(bool can);
    [[nodiscard]] QListWidget* list() const { return m_list; }

signals:
    /// A thumbnail was activated: apply it.
    void presetChosen(const kk::easing::Preset& preset);
    /// "Save curve as preset" was pressed.
    void saveRequested();
    /// A user preset was renamed or deleted (already stored).
    void changed();

private:
    void showItemMenu(const QPoint& pos);

    QListWidget* m_list = nullptr;
    QPushButton* m_save = nullptr;
};

} // namespace kk
