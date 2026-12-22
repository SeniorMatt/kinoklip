// SPDX-License-Identifier: GPL-3.0-or-later
// ColorWidgets — the Primaries and Curves palettes of the Color page: colour wheels (balance
// puck + master strip), primary bars, the Primaries palette (wheels or bars, the numeric
// fields and the adjustment rows) and the curve editor with its Curves palette. They edit the
// grade only through ColorSession (docs/color-page.md).
#pragma once

#include "core/Grade.h"

#include <QPointer>
#include <QString>
#include <QVector>
#include <QWidget>

#include <array>

class QButtonGroup;
class QLabel;
class QStackedWidget;
class QToolButton;

namespace kk {

class ColorSession;
class ValueField;

/// A flat panel row with a hairline at its top and / or bottom, a shade lighter than the panel
/// (Resolve's adjustment rows of the Primaries and the Qualifier).
class HairlineBar : public QWidget
{
public:
    HairlineBar(bool top, bool bottom, QWidget* parent = nullptr);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    bool m_top, m_bottom;
};

/// One colour wheel: a hue disc with a balance puck (drag to tint) and a master strip below
/// it (drag left / right). Values are the deltas of the wheel's R, G, B and Y parameters from
/// neutral: the puck adds a luma-neutral colour offset (moving towards a hue adds that hue and
/// takes its opposite away, luma unchanged), the strip moves the master. The reset arrow at the
/// top right (Resolve's) or a double-click resets the wheel (a double-click on the strip: only
/// the master). Shift while dragging: fine control.
class ColorWheel : public QWidget
{
    Q_OBJECT
public:
    ColorWheel(gradekeys::Wheel wheel, QWidget* parent = nullptr);

    [[nodiscard]] gradekeys::Wheel wheel() const { return m_wheel; }
    /// Shows @p rgbDelta (R, G, B deltas from neutral) and @p masterDelta.
    void setValues(const std::array<double, 3>& rgbDelta, double masterDelta);
    /// The puck position for @p rgbDelta (unit disc, x = Cb, y = Cr up) and back; exposed for
    /// tests. The disc's edge is a delta of range() in the strongest channel direction.
    [[nodiscard]] QPointF puckFor(const std::array<double, 3>& rgbDelta) const;
    [[nodiscard]] std::array<double, 3> deltaFor(QPointF puck) const;
    /// Delta of a full puck throw / of the strip's full width.
    [[nodiscard]] double range() const;
    /// Delta of half the master strip's width: range(), but the HDR wheels' master is an exposure
    /// in stops (1) and the Black Offset's a small light level (0.25).
    [[nodiscard]] double masterRange() const;
    /// The disc and the master strip (widget pixels; tests).
    [[nodiscard]] QRectF discRect() const;
    [[nodiscard]] QRectF stripRect() const;
    /// The reset button at the top right (a click resets the wheel, as in Resolve).
    [[nodiscard]] QRectF resetRect() const;
    /// Mouse travel (pixels) of a full puck throw and of the master strip's -range() ..
    /// +range(): the drag sensitivity, at least a fixed distance on small wheels.
    [[nodiscard]] double puckThrowPx() const;
    [[nodiscard]] double masterThrowPx() const;
    /// Resolve's Primaries layout: a 36 px title row, a disc of at most 95 px, a gap for the
    /// channel fields (the panel places them there, see fieldsTop()) and a ridged master strip.
    void setPanelLayout(bool on);
    /// Top of the channel fields (widget pixels) in the panel layout.
    [[nodiscard]] double fieldsTop() const;
    /// Width of the master strip and of the field row above it in the panel layout.
    [[nodiscard]] double stripWidth() const;

    [[nodiscard]] QSize sizeHint() const override { return {120, 140}; }
    [[nodiscard]] QSize minimumSizeHint() const override { return {70, 90}; }

Q_SIGNALS:
    /// A drag started / ended (one undo step in between).
    void dragStarted();
    void dragFinished();
    /// The puck moved: new R, G, B deltas.
    void balanceChanged(const std::array<double, 3>& rgbDelta);
    /// The master strip moved: new master delta.
    void masterChanged(double masterDelta);
    /// The reset arrow or a double-click on the disc: back to neutral.
    void resetRequested();
    /// Double-click on the strip: master back to neutral.
    void masterResetRequested();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    gradekeys::Wheel m_wheel;
    std::array<double, 3> m_rgb {};
    double m_master = 0.0;
    enum class Drag {
        None,
        Puck,
        Strip
    } m_drag = Drag::None;
    QPointF m_pressPos;
    QPointF m_pressPuck;
    std::array<double, 3> m_pressRgb {};
    double m_pressMaster = 0.0;
    bool m_panel = false;
};

/// The bars view of one wheel: Y, R, G and B as vertical bars (Primaries > Bars). Drag a bar up
/// or down; double-click resets it.
class PrimaryBars : public QWidget
{
    Q_OBJECT
public:
    PrimaryBars(gradekeys::Wheel wheel, QWidget* parent = nullptr);

    /// Shows the channel deltas (0 R, 1 G, 2 B, 3 Y).
    void setValues(const std::array<double, 4>& deltas);
    /// Bar rectangle of @p channel (tests).
    [[nodiscard]] QRectF barRect(int channel) const;
    [[nodiscard]] double range() const;

    [[nodiscard]] QSize sizeHint() const override { return {120, 140}; }
    [[nodiscard]] QSize minimumSizeHint() const override { return {70, 90}; }

Q_SIGNALS:
    void dragStarted();
    void dragFinished();
    void channelChanged(int channel, double delta);
    void channelResetRequested(int channel);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    [[nodiscard]] int channelAt(QPointF pos) const;

    gradekeys::Wheel m_wheel;
    std::array<double, 4> m_values {};
    int m_drag = -1;
    double m_pressY = 0.0;
    double m_pressValue = 0.0;
};

/// One upright bar for one value, drawn like PrimaryBars (Blur, Sharpen, Mist and RGB Mixer palettes).
/// It fills from the neutral value; a drag moves it from where it is (Shift: finely), a double-click
/// asks for a reset.
class LevelBar : public QWidget
{
    Q_OBJECT
public:
    LevelBar(const QColor& colour, double lo, double hi, double neutral, QWidget* parent = nullptr);

    [[nodiscard]] double value() const { return m_value; }
    void setValue(double value); ///< does not emit
    [[nodiscard]] bool isDragging() const { return m_dragging; }

    [[nodiscard]] QSize sizeHint() const override { return {30, 120}; }
    [[nodiscard]] QSize minimumSizeHint() const override { return {22, 36}; }

Q_SIGNALS:
    void dragStarted();
    void valueDragged(double value);
    void dragFinished();
    void resetRequested();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    [[nodiscard]] QRectF groove() const;
    [[nodiscard]] double yOf(double value) const;

    QColor m_colour;
    double m_lo, m_hi, m_neutral, m_value;
    bool m_dragging = false;
    double m_pressY = 0.0;
    double m_pressValue = 0.0;
};

/// The Primaries palette: Lift, Gamma, Gain and Offset as wheels or bars, each with its Y R G
/// B fields, and the adjustment rows (Temp, Tint, Contrast, Pivot, MD above; Boost, Shad, Hi,
/// Sat, Hue, Lum Mix, Mix below), bound to the session's selected node at the playhead. The
/// Log kind is the Log palette: Shadow, Midtone, Highlight and Offset wheels with the Low and
/// High Range fields; it shares the adjustment fields with the Primaries kind.
class PrimariesPanel : public QWidget
{
    Q_OBJECT
public:
    enum class Kind {
        Primaries,
        Log
    };
    explicit PrimariesPanel(
        ColorSession* session, QWidget* parent = nullptr, Kind kind = Kind::Primaries);
    [[nodiscard]] Kind kind() const { return m_kind; }
    /// The Wheels / Bars mode buttons (the page puts them in the palette's header line).
    [[nodiscard]] QToolButton* wheelsButton() const { return m_wheelsButton; }
    [[nodiscard]] QToolButton* barsButton() const { return m_barsButton; }
    /// The Auto Color button (Primaries kind only; nullptr for Log).
    [[nodiscard]] QToolButton* autoButton() const { return m_autoButton; }

    [[nodiscard]] ColorWheel* wheel(gradekeys::Wheel w) const { return m_wheels[size_t(w)]; }
    [[nodiscard]] PrimaryBars* bars(gradekeys::Wheel w) const { return m_bars[size_t(w)]; }
    /// The field of an adjustment key (Contrast, Pivot, ...) or of a wheel channel key
    /// (liftR, gainY, ...), or nullptr.
    [[nodiscard]] ValueField* field(const QString& key) const;
    /// Wheels (false) or bars (true).
    void setBarsMode(bool bars);
    [[nodiscard]] bool barsMode() const;
    /// Resets every primary of the selected node (the palette's reset button).
    void resetAll();

Q_SIGNALS:
    /// Wheels / Bars changed (the palette header names the mode).
    void modeChanged();
    /// The Auto Color button was pressed; the page analyses the node's input picture.
    void autoColorRequested();

protected:
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    bool event(QEvent* event) override;

private:
    void refresh();
    /// Puts the Y R G B field rows into the gap under the wheels (they float over the page).
    void placeFields();
    /// Binds @p field to @p key: drags are one undo step, typed values one each.
    void bindField(ValueField* field, const QString& key);
    void resetWheel(gradekeys::Wheel w);
    /// Sizes the fields from the real font metrics and, while the rows are wider than the panel,
    /// takes one step down a ladder (shorter Auto text, then a smaller font) until they fit, so
    /// text never overlaps on a font with wider glyphs (Windows hinting) or a larger font size.
    void fitToWidth();
    void applyFit(int level);
    void chooseLabelNames(int level);
    [[nodiscard]] bool fitsWidth() const;
    struct TopField
    {
        ValueField* field;
        double min, max;
        int decimals;
    };
    QVector<TopField> m_topFields;          ///< classic top row: width from the widest text
    QVector<ValueField*> m_wheelFields;     ///< classic Y R G B fields under the wheels
    /// A well of the Resolve look: its widget (well + gradient bar) and the field in it.
    struct Cell
    {
        QWidget* cell;
        ValueField* field;
        int natural; ///< width at the normal sizes
    };
    QVector<Cell> m_cells;                  ///< the label + well rows above and below the wheels
    std::array<QVector<Cell>, gradekeys::kWheelCount> m_stripCells; ///< the Y R G B wells under a wheel
    static void setCellWidth(const Cell& c, int width);
    int m_fitLevel = 0;
    int m_fitWidth = -1;
    int m_giveUpWidth = -1; ///< a width the whole ladder could not fit
    bool m_fitting = false;
    struct NamedLabel
    {
        QLabel* label;
        QString full, shortText;
        bool bottom = false; ///< in the bottom row (short names when it is too narrow)
    };
    QVector<NamedLabel> m_labels;
    std::array<QWidget*, gradekeys::kWheelCount> m_fieldRows {};
    bool m_panelLayout = false; ///< the Resolve look's Primaries layout (see the constructor)

    QPointer<ColorSession> m_session;
    Kind m_kind = Kind::Primaries;
    QToolButton* m_autoButton = nullptr;
    std::array<ColorWheel*, gradekeys::kWheelCount> m_wheels {};
    std::array<PrimaryBars*, gradekeys::kWheelCount> m_bars {};
    QStackedWidget* m_modes = nullptr;
    QToolButton* m_wheelsButton = nullptr;
    QToolButton* m_barsButton = nullptr;
    QVector<std::pair<QString, ValueField*>> m_fields;
    bool m_refreshing = false;

public:
    /// The step of the fit ladder in use (0 = the normal sizes); for tests.
    [[nodiscard]] int fitLevel() const { return m_fitLevel; }
};

/// The HDR palette: the Black Offset, Global, Shadow, Light, Highlight and Specular wheels (the
/// puck tints the zone, the strip under it is its exposure in stops), each with Y R G B fields,
/// a saturation per zone and the Range / Falloff of the Shadow, Light and Highlight zones.
/// Wheel drags are one undo step; every value is keyframeable like the Primaries.
class HdrPanel : public QWidget
{
    Q_OBJECT
public:
    explicit HdrPanel(ColorSession* session, QWidget* parent = nullptr);

    [[nodiscard]] ColorWheel* wheel(gradekeys::Wheel w) const { return m_wheels[size_t(w)]; }
    /// The field of an HDR key (hdrGlobalY, hdrShadowSat, hdrLightRange, ...), or nullptr.
    [[nodiscard]] ValueField* field(const QString& key) const;
    /// Sets every HDR value of the selected node back to its default (the palette's Reset).
    void resetAll();

private:
    void refresh();
    void bindField(ValueField* field, const QString& key);
    void resetWheel(gradekeys::Wheel w);

    QPointer<ColorSession> m_session;
    std::array<ColorWheel*, gradekeys::kWheelCount> m_wheels {};
    QVector<std::pair<QString, ValueField*>> m_fields;
    bool m_refreshing = false;
};

/// Curve editor for the selected node: one curve (custom Y, R, G, B or one of the HSL curves)
/// in a plot. Click adds a point, drag moves it, right-click or double-click removes it (one
/// undo step per gesture). The custom curves show the other channels faintly; with linked
/// editing a change of R, G or B applies to all three.
class GradeCurveEditor : public QWidget
{
    Q_OBJECT
public:
    explicit GradeCurveEditor(ColorSession* session, QWidget* parent = nullptr);

    [[nodiscard]] GradeCurve curve() const { return m_curve; }
    void setCurve(GradeCurve curve);
    /// Linked R, G, B editing (Custom curves).
    void setLinked(bool linked) { m_linked = linked; }
    [[nodiscard]] bool isLinked() const { return m_linked; }
    /// The plot rectangle (widget pixels; x 0..1 left to right, y 0..1 bottom to top).
    [[nodiscard]] QRectF plotRect() const;

    [[nodiscard]] QSize sizeHint() const override { return {260, 220}; }
    [[nodiscard]] QSize minimumSizeHint() const override { return {120, 90}; }

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    [[nodiscard]] CurvePoints points() const;
    [[nodiscard]] QPointF toPlot(QPointF value) const;
    [[nodiscard]] QPointF fromPlot(QPointF widget) const;
    [[nodiscard]] int pointAt(QPointF widget) const;
    void store(const CurvePoints& points);

    QPointer<ColorSession> m_session;
    GradeCurve m_curve = GradeCurve::Luma;
    bool m_linked = true;
    int m_dragIndex = -1;
};

/// The Curves palette: mode buttons (Custom, Hue vs Hue, Hue vs Sat, Hue vs Lum, Lum vs Sat,
/// Sat vs Sat, Sat vs Lum), for Custom the Y / R / G / B channel buttons, the link toggle and
/// the Soft Clip fields, the eyedropper (Pick: a click in the viewer adds the picked colour's
/// points to the shown curve) and the editor; resetCurve() is the palette bar's Reset.
class ColorCurvesPanel : public QWidget
{
    Q_OBJECT
public:
    explicit ColorCurvesPanel(ColorSession* session, QWidget* parent = nullptr);

    [[nodiscard]] GradeCurveEditor* editor() const { return m_editor; }
    /// The curve-mode tabs and Pick, a bar for the palette's header line (the page moves it).
    [[nodiscard]] QWidget* modeBar() const { return m_modeBar; }
    /// Shows curve @p curve (selects the matching mode and channel button).
    void showCurve(GradeCurve curve);
    /// Resets the shown curve (Custom with link: R, G and B together) and, in Custom mode, the
    /// Soft Clip values.
    void resetCurve();
    /// The eyedropper button (checkable) and whether it is on.
    [[nodiscard]] QToolButton* pickButton() const { return m_pick; }
    [[nodiscard]] bool pickActive() const;
    /// Adds the points of picked colour @p rgb (straight, 0..1) to the shown curve in one undo
    /// step (grademath::addCurvePickPoints()).
    void pickColor(const float rgb[3]);
    /// The Soft Clip field of @p key (gradekeys::SoftClipLow ...), or nullptr.
    [[nodiscard]] ValueField* softClipField(const QString& key) const;

    /// The shown mode's name (Custom, Hue vs Hue, ...).
    [[nodiscard]] QString modeName() const;

Q_SIGNALS:
    void pickModeChanged();
    /// The shown curve mode changed (the palette header names it).
    void modeChanged();

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void updateButtons();
    void refreshSoftClip();

public:
    /// Resolve look: the mode names turn into short ones (H-H, H-S, ...) when the header line
    /// the bar sits in is too narrow for the full names (the full name stays in the tooltip).
    void fitModeNames();

private:

    QStringList m_modeNames; ///< full names, in button order
    QStringList m_modeShort;
    QList<int> m_modeIds;
    bool m_shortModeNames = false;
    QPointer<ColorSession> m_session;
    GradeCurveEditor* m_editor = nullptr;
    QButtonGroup* m_modes = nullptr;
    QButtonGroup* m_channels = nullptr;
    QWidget* m_channelRow = nullptr;
    QWidget* m_modeBar = nullptr;
    QWidget* m_side = nullptr;
    QWidget* m_divider = nullptr;
    QToolButton* m_link = nullptr;
    QToolButton* m_pick = nullptr;
    QWidget* m_softRow = nullptr;
    QVector<std::pair<QString, ValueField*>> m_softFields;
    bool m_refreshing = false;
};

} // namespace kk
