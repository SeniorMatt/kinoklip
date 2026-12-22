// SPDX-License-Identifier: GPL-3.0-or-later
// ParamRows implementation: the concrete row types and the factory.
#include "ui/common/UiFonts.h"
#include "ui/common/FontPicker.h"
#include "ui/common/Icons.h"
#include "ui/inspector/ParamRows.h"

#include "core/Animation.h"
#include "core/CurveParam.h"
#include "core/EffectRegistry.h"
#include "core/ShadertoyShader.h"
#include "core/ParamKeys.h"
#include "core/VideoEffectKeys.h"
#include "ui/common/SchemeColors.h"
#include "ui/inspector/CurveEditor.h"
#include "ui/inspector/InspectorGlyphs.h"
#include "ui/inspector/KeyframeButton.h"
#include "ui/inspector/ParamEditHost.h"
#include "ui/inspector/ValueField.h"

#include <QAbstractButton>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QEvent>
#include <QFileInfo>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include "core/TextExpression.h"

#include <memory>

#include <QLineEdit>
#include <QAction>
#include <QMenu>
#include <QPainter>
#include <QPlainTextEdit>
#include <functional>
#include <QSet>
#include <QMimeData>
#include <QHash>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QTextCursor>
#include <QTimer>
#include <QToolButton>

#include <algorithm>
#include <cmath>
#include <utility>

namespace kk {

namespace {

constexpr int kSliderSteps = 1000; ///< slider resolution across the parameter range
/// Ranges wider than this get a "soft" slider range (sliderRange()): a slider over the whole range would be useless.
constexpr double kMaxSliderRange = 1000.0;
constexpr int kTextEditIdleMs = 800; ///< typing pause that closes a title-text undo step
constexpr int kTextEditLines = 3;
constexpr int kCodeEditLines = 14; ///< a program text (ParamDescriptor::multiline)
constexpr int kSwatchWidth = 44;
constexpr int kSwatchHeight = 16;
constexpr int kToolButtonSize = 18;

/// Range of the slider of a number parameter (ParamDescriptor::softMin/softMax; wide ranges get
/// a "soft" one as in Resolve: degrees +-360, seeds 0..1000, sizes 0..4000, positions around
/// the default). Always inside min..max.
std::pair<double, double> sliderRange(const ParamDescriptor& d)
{
    double lo = d.min;
    double hi = d.max;
    if (d.softMax > d.softMin) {
        lo = d.softMin;
        hi = d.softMax;
    } else if (hi - lo > kMaxSliderRange) {
        if (d.unit == QStringLiteral("\u00b0")) {
            lo = -360.0;
            hi = 360.0;
        } else if (d.key.contains(QLatin1String("seed"), Qt::CaseInsensitive)) {
            lo = 0.0;
            hi = 1000.0;
        } else if (d.min >= 0.0) {
            lo = 0.0;
            hi = std::max(4000.0, d.def * 2.0);
        } else {
            lo = d.def - 2000.0;
            hi = d.def + 2000.0;
        }
    }
    lo = std::max(lo, d.min);
    hi = std::min(hi, d.max);
    if (hi <= lo) {
        lo = d.min;
        hi = d.max;
    }
    return {lo, hi};
}

/// Decimals to show for a step size (1 → 0, 0.1 → 1, 0.01 → 2).
int decimalsForStep(const ParamDescriptor& desc)
{
    if (desc.type == ParamType::Int || desc.step >= 1.0)
        return 0;
    return std::clamp(int(std::ceil(-std::log10(desc.step) - 1e-9)), 0, 4);
}

QToolButton* makeToolButton(QWidget* parent, InspectorGlyph glyph, const QString& tip)
{
    auto* button = new QToolButton(parent);
    button->setAutoRaise(true);
    button->setIcon(inspectorGlyph(glyph));
    button->setIconSize(QSize(14, 14));
    button->setFixedSize(kToolButtonSize, kToolButtonSize);
    button->setToolTip(tip);
    button->setFocusPolicy(Qt::NoFocus);
    return button;
}

/// The viewer eyedropper button of ParamDescriptor::viewerPicker parameters: while checked,
/// a click (or a drag over an area) in the timeline viewer picks the colour
/// (ColorPickOverlay); it unchecks itself after the pick.
QToolButton* makePickerButton(QWidget* parent, const QString& tip)
{
    auto* picker = new QToolButton(parent);
    picker->setObjectName(QStringLiteral("ColorPickerButton"));
    picker->setCheckable(true);
    picker->setAutoRaise(true);
    // The icon theme's eyedropper (Breeze has one); a text button otherwise.
    const QIcon dropper = themeIcon(QStringLiteral("color-picker"));
    if (!dropper.isNull())
        picker->setIcon(dropper);
    else
        picker->setText(QCoreApplication::translate("kk::ParamRow", "Pick"));
    picker->setToolTip(tip);
    return picker;
}

/// Lets a combo box shrink with the inspector instead of forcing a horizontal overflow
/// (QFontComboBox in particular asks for the width of its longest font name).
void makeCompact(QComboBox* combo)
{
    combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    combo->setMinimumContentsLength(6);
}

QIcon swatchIcon(const QColor& color)
{
    QPixmap pixmap(kSwatchWidth, kSwatchHeight);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    QColor border = QGuiApplication::palette().color(QPalette::WindowText);
    border.setAlpha(80); // a soft outline in the text colour: visible on light and dark schemes
    p.setPen(QPen(border, 1));
    p.setBrush(color);
    p.drawRoundedRect(QRectF(0.5, 0.5, kSwatchWidth - 1, kSwatchHeight - 1), 2, 2);
    return QIcon(pixmap);
}

// ---- Number (Double / Int): value field, optional slider, keyframe controls ----

class NumberRow final : public ParamRow
{
public:
    NumberRow(const ParamRef& ref, const ParamDescriptor& desc, ParamEditHost& host,
        QGridLayout* grid, int gridRow, QWidget* parentWidget)
        : ParamRow(ref, desc, host, parentWidget)
    {
        addCommonWidgets(grid, gridRow, parentWidget);
        m_field = new ValueField(parentWidget);
        m_field->setObjectName(QStringLiteral("value:") + desc.key); // stable handle for tests
        m_field->setRange(desc.min, desc.max);
        m_field->setStep(desc.step);
        m_field->setDecimals(decimalsForStep(desc));
        m_field->setSuffix(desc.unit);
        m_field->setToolTip(tr("Drag to change (Shift: fine, Ctrl: coarse), double-click to type"));
        grid->addWidget(m_field, gridRow, paramgrid::kEditor);
        m_main = m_field;
        if (host.supportsModifiers()) {
            // Compositing page: "= formula" in the field, and the right-click menu of modifiers.
            m_field->setExpressionsAllowed(true);
            connect(m_field, &ValueField::expressionEntered, this,
                [this](const QString& text) { m_host.setParamExpression(m_ref, m_desc, text); });
            for (QWidget* w : {static_cast<QWidget*>(m_field), static_cast<QWidget*>(m_label)}) {
                if (!w)
                    continue;
                w->setContextMenuPolicy(Qt::CustomContextMenu);
                connect(w, &QWidget::customContextMenuRequested, this, [this, w](const QPoint& pos) {
                    QMenu menu;
                    m_host.fillParamMenu(m_ref, m_desc, menu);
                    if (!menu.isEmpty())
                        menu.exec(w->mapToGlobal(pos));
                });
            }
        }

        connect(m_field, &ValueField::scrubStarted, this, [this] {
            m_host.setActiveParam(m_ref, m_desc);
            m_host.beginParamEdit(changeLabel());
            m_inGesture = true;
        });
        connect(m_field, &ValueField::valueScrubbed, this, [this](double v) { apply(v); });
        connect(m_field, &ValueField::scrubFinished, this, [this] { finishGesture(); });
        connect(
            m_field, &ValueField::valueCommitted, this, [this](double v) { applyScalarOnce(v); });

        if (desc.max > desc.min) {
            const auto [softLo, softHi] = sliderRange(desc);
            m_softMin = softLo;
            m_softMax = softHi;
            m_slider = new QSlider(Qt::Horizontal, parentWidget);
            m_slider->setObjectName(QStringLiteral("slider:") + desc.key); // stable handle for tests
            m_slider->setRange(0, kSliderSteps);
            m_slider->setFocusPolicy(Qt::NoFocus);
            grid->addWidget(m_slider, gridRow, paramgrid::kSlider);
            m_extra.append(m_slider);
            connect(m_slider, &QSlider::sliderPressed, this, [this] {
                m_host.setActiveParam(m_ref, m_desc);
                m_host.beginParamEdit(changeLabel());
                m_inGesture = true;
            });
            connect(m_slider, &QSlider::valueChanged, this, [this](int position) {
                const double v = fromSlider(position);
                if (m_inGesture)
                    apply(v);
                else
                    applyScalarOnce(v); // page step / keyboard: one undo step each
            });
            connect(m_slider, &QSlider::sliderReleased, this, [this] { finishGesture(); });
        }

        // Transition parameters are not keyframed (the transition has its own time base).
        if (keyable()) {
            auto* box = new QWidget(parentWidget);
            auto* layout = new QHBoxLayout(box);
            layout->setContentsMargins(0, 0, 0, 0);
            layout->setSpacing(0);
            m_prev = new KeyframeArrowButton(false, box);
            m_diamond = new KeyframeButton(box);
            m_diamond->setObjectName(QStringLiteral("keyframe:") + desc.key);
            m_next = new KeyframeArrowButton(true, box);
            layout->addWidget(m_prev);
            layout->addWidget(m_diamond);
            layout->addWidget(m_next);
            if (desc.viewerPicker && ref.scope == ParamScope::Effect) {
                // A hue parameter (HSL Key): the eyedropper picks the hue of a colour.
                m_picker = makePickerButton(box,
                    tr("Pick the hue in the timeline viewer: click a pixel or drag over an "
                       "area to average it"));
                layout->addWidget(m_picker);
                connect(m_picker, &QToolButton::toggled, this,
                    [this](bool on) { m_host.setColorPicking(m_ref, on); });
            }
            grid->addWidget(box, gridRow, paramgrid::kKeyframe);
            m_extra.append(box);
            connect(m_diamond, &QAbstractButton::clicked, this, [this] { toggleKey(); });
            // Right-click on a key: interpolation of the segment that starts there (spec 15.6).
            m_diamond->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(m_diamond, &QWidget::customContextMenuRequested, this,
                [this](const QPoint& pos) { showInterpMenu(m_diamond->mapToGlobal(pos)); });
            connect(m_prev, &QAbstractButton::clicked, this, [this] { jump(false); });
            connect(m_next, &QAbstractButton::clicked, this, [this] { jump(true); });
        }
    }

    ~NumberRow() override { finishGesture(); }

    void refresh(const ClipData& clip, int64_t localFrame, bool playheadInside) override
    {
        // Shown value (Position Y is shown +up, spec 24.16); apply() takes shown values too.
        const double v = m_desc.displayed(paramaccess::scalar(clip, m_ref, m_desc, localFrame));
        if (!m_field->isScrubbing()) {
            m_field->setValue(v);
            m_field->setMixed(m_host.isMixed(m_ref, m_desc));
        }
        if (m_host.supportsModifiers()) {
            m_field->setExpressionText(m_host.paramExpression(m_ref));
            m_field->setModifierNote(m_host.paramModifierNote(m_ref));
        }
        if (m_slider && !m_slider->isSliderDown()) {
            const int position = toSlider(v);
            if (position != m_slider->value()) {
                const QSignalBlocker block(m_slider);
                m_slider->setValue(position);
            }
        }
        if (m_diamond) {
            const AnimatedValue* anim = paramaccess::animated(clip, m_ref);
            const bool animated = anim && anim->isAnimated();
            using S = KeyframeButton::State;
            m_diamond->setState(
                !animated ? S::NotAnimated : (anim->hasKeyAt(localFrame) ? S::OnKey : S::Animated));
            m_diamond->setEnabled(playheadInside);
            m_prev->setEnabled(animated && anim->previousKeyFrame(localFrame).has_value());
            m_next->setEnabled(animated && anim->nextKeyFrame(localFrame).has_value());
        }
        if (m_picker) {
            const bool picking = m_host.isColorPicking(m_ref);
            if (m_picker->isChecked() != picking) {
                const QSignalBlocker block(m_picker);
                m_picker->setChecked(picking);
            }
        }
        refreshReset(clip, localFrame);
    }

private:
    [[nodiscard]] double fromSlider(int position) const
    {
        const double t = double(position) / kSliderSteps;
        return m_softMin + t * (m_softMax - m_softMin);
    }

    [[nodiscard]] int toSlider(double value) const
    {
        const double range = m_softMax - m_softMin;
        if (range <= 0)
            return 0;
        return std::clamp(int(std::lround((value - m_softMin) / range * kSliderSteps)), 0, kSliderSteps);
    }

    void apply(double shown)
    {
        const double value = m_desc.displayed(shown);
        const quint64 clipId = m_ref.clipId;
        m_host.modifyClip(clipId, [this, clipId, value](ClipData& clip) {
            paramaccess::setScalar(clip, m_ref, m_desc, m_host.localFrame(clipId), value);
        });
    }

    void finishGesture()
    {
        if (!m_inGesture)
            return;
        m_inGesture = false;
        m_host.endParamEdit();
    }

    void showInterpMenu(const QPoint& globalPos)
    {
        const ClipData* clip = m_host.clip(m_ref.clipId);
        if (!clip)
            return;
        const int64_t frame = m_host.localFrame(m_ref.clipId);
        const std::optional<Interp> current = paramaccess::keyInterp(*clip, m_ref, frame);
        if (!current)
            return; // only a key has an interpolation
        QMenu menu;
        const std::pair<Interp, QString> modes[] = {
            {Interp::Linear, tr("Linear")},
            {Interp::EaseIn, tr("Ease In")},
            {Interp::EaseOut, tr("Ease Out")},
            {Interp::EaseInOut, tr("Ease In and Out")},
            {Interp::Smooth, tr("Smooth (Bezier)")},
            {Interp::Hold, tr("Static (Hold)")},
        };
        for (const auto& [mode, text] : modes) {
            QAction* a = menu.addAction(text);
            a->setCheckable(true);
            a->setChecked(mode == *current);
            const Interp m = mode;
            connect(a, &QAction::triggered, this, [this, frame, m] {
                m_host.editClip(tr("Change Keyframe Interpolation"), m_ref.clipId,
                    [this, frame, m](
                        ClipData& c) { paramaccess::setKeyInterp(c, m_ref, frame, m); });
            });
        }
        menu.addSeparator();
        QAction* asDefault = menu.addAction(tr("Set as Default for New Keyframes"));
        asDefault->setEnabled(*current != Interp::Custom);
        const Interp type = *current;
        connect(asDefault, &QAction::triggered, this, [type] { setDefaultKeyInterp(type); });
        menu.exec(globalPos);
    }

    ValueField* m_field = nullptr;
    QSlider* m_slider = nullptr;
    double m_softMin = 0.0; ///< slider range (sliderRange())
    double m_softMax = 1.0;
    KeyframeButton* m_diamond = nullptr;
    KeyframeArrowButton* m_prev = nullptr;
    KeyframeArrowButton* m_next = nullptr;
    QToolButton* m_picker = nullptr; ///< hue eyedropper (ParamDescriptor::viewerPicker)
    bool m_inGesture = false; ///< an undo group is open for a drag (field or slider)
};

// ---- Bool: checkbox ----

class BoolRow final : public ParamRow
{
public:
    BoolRow(const ParamRef& ref, const ParamDescriptor& desc, ParamEditHost& host,
        QGridLayout* grid, int gridRow, QWidget* parentWidget)
        : ParamRow(ref, desc, host, parentWidget)
    {
        addCommonWidgets(grid, gridRow, parentWidget);
        m_box = new QCheckBox(parentWidget);
        grid->addWidget(m_box, gridRow, paramgrid::kEditor, 1, 2);
        m_main = m_box;
        // clicked (not toggled): only user input creates undo steps, never refresh().
        connect(m_box, &QCheckBox::clicked, this, [this](bool on) {
            m_host.editClip(changeLabel(), m_ref.clipId,
                [this, on](ClipData& clip) { paramaccess::setStatic(clip, m_ref, on); });
        });
    }

    void refresh(const ClipData& clip, int64_t localFrame, bool) override
    {
        const bool on = paramaccess::staticValue(clip, m_ref, m_desc).toBool();
        // Mixed across the selected clips (spec 24.1): the partial check mark; a click
        // then sets every clip to the box's new state.
        const Qt::CheckState state = m_host.isMixed(m_ref, m_desc)
            ? Qt::PartiallyChecked
            : (on ? Qt::Checked : Qt::Unchecked);
        if (m_box->checkState() != state) {
            // Tristate only while mixed: a click from the partial mark goes to checked.
            m_box->setTristate(state == Qt::PartiallyChecked);
            m_box->setCheckState(state);
        }
        refreshReset(clip, localFrame);
    }

private:
    QCheckBox* m_box = nullptr;
};

// ---- Choice: combo box ----

class ChoiceRow final : public ParamRow
{
public:
    ChoiceRow(const ParamRef& ref, const ParamDescriptor& desc, ParamEditHost& host,
        QGridLayout* grid, int gridRow, QWidget* parentWidget)
        : ParamRow(ref, desc, host, parentWidget)
    {
        addCommonWidgets(grid, gridRow, parentWidget);
        m_combo = new QComboBox(parentWidget);
        m_combo->setObjectName(QStringLiteral("choice:") + desc.key); // tests, guide screenshots
        makeCompact(m_combo);
        for (int i = 0; i < desc.choices.size(); ++i) {
            const QString label
                = i < desc.choiceLabels.size() ? desc.choiceLabels[i] : desc.choices[i];
            m_combo->addItem(label, desc.choices[i]);
        }
        grid->addWidget(m_combo, gridRow, paramgrid::kEditor, 1, 2);
        m_main = m_combo;
        connect(m_combo, &QComboBox::activated, this, [this](int index) {
            const QString value = m_combo->itemData(index).toString();
            m_host.editClip(changeLabel(), m_ref.clipId,
                [this, value](ClipData& clip) { paramaccess::setStatic(clip, m_ref, value); });
        });
    }

    void refresh(const ClipData& clip, int64_t localFrame, bool) override
    {
        // Mixed across the selected clips (spec 24.1): no current entry.
        const int index = m_host.isMixed(m_ref, m_desc)
            ? -1
            : m_desc.choices.indexOf(paramaccess::staticValue(clip, m_ref, m_desc).toString());
        if (index != m_combo->currentIndex())
            m_combo->setCurrentIndex(index);
        refreshReset(clip, localFrame);
    }

private:
    QComboBox* m_combo = nullptr;
};

// ---- Color: swatch button opening a colour dialog ----

class ColorRow final : public ParamRow
{
public:
    ColorRow(const ParamRef& ref, const ParamDescriptor& desc, ParamEditHost& host,
        QGridLayout* grid, int gridRow, QWidget* parentWidget)
        : ParamRow(ref, desc, host, parentWidget)
    {
        addCommonWidgets(grid, gridRow, parentWidget);
        m_swatch = new QToolButton(parentWidget);
        m_swatch->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        m_swatch->setIconSize(QSize(kSwatchWidth, kSwatchHeight));
        m_swatch->setAutoRaise(true);
        m_swatch->setToolTip(tr("Click to choose a color"));
        grid->addWidget(m_swatch, gridRow, paramgrid::kEditor, 1, 2, Qt::AlignLeft);
        m_main = m_swatch;
        if (desc.viewerPicker && ref.scope == ParamScope::Effect) {
            // Eyedropper: while checked, a click (or a drag over an area) in the timeline
            // viewer picks the colour (ColorPickOverlay); it unchecks itself after the pick.
            m_picker = makePickerButton(parentWidget,
                tr("Pick the color in the timeline viewer: click a pixel or drag over an area "
                   "to average it"));
            grid->addWidget(m_picker, gridRow, paramgrid::kKeyframe, Qt::AlignLeft);
            m_extra.append(m_picker);
            connect(m_picker, &QToolButton::toggled, this,
                [this](bool on) { m_host.setColorPicking(m_ref, on); });
        }
        connect(m_swatch, &QToolButton::clicked, this, [this] {
            const QColor picked = m_host.pickColor(m_color, m_desc.label);
            if (!picked.isValid() || picked == m_color)
                return;
            m_host.editClip(changeLabel(), m_ref.clipId,
                [this, picked](ClipData& clip) { paramaccess::setStatic(clip, m_ref, picked); });
        });
    }

    void refresh(const ClipData& clip, int64_t localFrame, bool) override
    {
        const QColor color = paramaccess::staticValue(clip, m_ref, m_desc).value<QColor>();
        if (color != m_color || m_swatch->icon().isNull()) {
            m_color = color;
            m_swatch->setIcon(swatchIcon(color));
            m_swatch->setText(color.name(QColor::HexRgb).toUpper());
        }
        if (m_picker) {
            const bool picking = m_host.isColorPicking(m_ref);
            if (m_picker->isChecked() != picking) {
                const QSignalBlocker block(m_picker);
                m_picker->setChecked(picking);
            }
        }
        refreshReset(clip, localFrame);
    }

private:
    QToolButton* m_swatch = nullptr;
    QToolButton* m_picker = nullptr; ///< viewer eyedropper (ParamDescriptor::viewerPicker)
    QColor m_color;
};

// ---- String: single-line edit ----

class LineRow final : public ParamRow
{
public:
    LineRow(const ParamRef& ref, const ParamDescriptor& desc, ParamEditHost& host,
        QGridLayout* grid, int gridRow, QWidget* parentWidget)
        : ParamRow(ref, desc, host, parentWidget)
    {
        addCommonWidgets(grid, gridRow, parentWidget);
        m_edit = new QLineEdit(parentWidget);
        m_edit->setObjectName(QStringLiteral("text:") + desc.key); // tests, guide screenshots
        grid->addWidget(m_edit, gridRow, paramgrid::kEditor, 1, 2);
        m_main = m_edit;
        installTextExpressionMenu(m_edit);
        connect(m_edit, &QLineEdit::editingFinished, this, [this] {
            const QString text = m_edit->text();
            const ClipData* clip = m_host.clip(m_ref.clipId);
            if (!clip)
                return;
            const QString formula = m_host.supportsModifiers() ? m_host.paramExpression(m_ref) : QString();
            if (text.startsWith(QLatin1Char('='))) {
                // "= formula": the text becomes an expression (an empty formula removes it)
                if (text.mid(1).trimmed() != formula)
                    m_host.setParamExpression(m_ref, m_desc, text.mid(1));
                return;
            }
            if (formula.isEmpty() && paramaccess::staticValue(*clip, m_ref, m_desc).toString() == text)
                return;
            m_host.editClip(changeLabel(), m_ref.clipId, [this, text](ClipData& c) {
                paramaccess::setStatic(c, m_ref, text);
                clearTextExpression(c);
            });
        });
    }

    void refresh(const ClipData& clip, int64_t localFrame, bool) override
    {
        const QString formula = m_host.supportsModifiers() ? m_host.paramExpression(m_ref) : QString();
        const QString text = formula.isEmpty() ? paramaccess::staticValue(clip, m_ref, m_desc).toString()
                                               : QStringLiteral("= ") + formula;
        if (!m_edit->hasFocus() && m_edit->text() != text)
            m_edit->setText(text);
        m_edit->setToolTip(formula.isEmpty() ? m_desc.tooltip : m_host.paramModifierNote(m_ref));
        m_edit->setProperty("expression", !formula.isEmpty());
        refreshReset(clip, localFrame);
    }

private:
    QLineEdit* m_edit = nullptr;
};

// ---- Font family: font combo box (String parameter with key keys::Font) ----

class FontRow final : public ParamRow
{
public:
    FontRow(const ParamRef& ref, const ParamDescriptor& desc, ParamEditHost& host,
        QGridLayout* grid, int gridRow, QWidget* parentWidget)
        : ParamRow(ref, desc, host, parentWidget)
    {
        addCommonWidgets(grid, gridRow, parentWidget);
        // A searchable list with every name in its own face (issue 25).
        m_picker = new FontPicker(parentWidget);
        grid->addWidget(m_picker, gridRow, paramgrid::kEditor, 1, 2);
        m_main = m_picker;
        connect(m_picker, &FontPicker::activated, this, [this](const QString& family) {
            m_family = family;
            m_host.editClip(changeLabel(), m_ref.clipId,
                [this, family](ClipData& clip) { paramaccess::setStatic(clip, m_ref, family); });
        });
    }

    void refresh(const ClipData& clip, int64_t localFrame, bool) override
    {
        const QString family = paramaccess::staticValue(clip, m_ref, m_desc).toString();
        if (family != m_family || m_picker->family() != family) {
            m_family = family;
            m_picker->setFamily(family);
        }
        refreshReset(clip, localFrame);
    }

private:
    FontPicker* m_picker = nullptr;
    QString m_family;
};

// ---- Title text: multi-line edit, one undo step per typing burst ----

class TextRow final : public ParamRow
{
public:
    TextRow(const ParamRef& ref, const ParamDescriptor& desc, ParamEditHost& host,
        QGridLayout* grid, int gridRow, QWidget* parentWidget)
        : ParamRow(ref, desc, host, parentWidget)
    {
        addCommonWidgets(grid, gridRow, parentWidget);
        m_edit = new QPlainTextEdit(parentWidget);
        m_edit->setObjectName(QStringLiteral("text:") + desc.key); // tests, guide screenshots
        m_edit->setTabChangesFocus(true);
        const int lineHeight = m_edit->fontMetrics().lineSpacing();
        if (desc.multiline) {
            m_edit->setFont(uifonts::font(uifonts::Role::Mono));
            m_edit->setLineWrapMode(QPlainTextEdit::NoWrap);
            m_edit->setTabChangesFocus(false);
            m_edit->setFixedHeight(m_edit->fontMetrics().lineSpacing() * kCodeEditLines + 12);
        } else {
            m_edit->setFixedHeight(lineHeight * kTextEditLines + 12);
        }
        m_edit->installEventFilter(this);
        grid->addWidget(m_edit, gridRow, paramgrid::kEditor, 1, 3);
        m_main = m_edit;
        m_idle.setSingleShot(true);
        m_idle.setInterval(kTextEditIdleMs);
        connect(&m_idle, &QTimer::timeout, this, [this] { finishTyping(); });
        installTextExpressionMenu(m_edit);
        connect(m_edit, &QPlainTextEdit::textChanged, this, [this] {
            if (m_refreshing)
                return;
            const QString text = m_edit->toPlainText();
            if (m_host.supportsModifiers() && text.startsWith(QLatin1Char('='))) {
                // "= formula" is applied when the typing pauses (not at every key)
                m_formulaPending = true;
                m_idle.start();
                return;
            }
            if (!m_typing) {
                m_host.beginParamEdit(changeLabel());
                m_typing = true;
            }
            m_host.modifyClip(m_ref.clipId, [this, text](ClipData& clip) {
                paramaccess::setStatic(clip, m_ref, text);
                clearTextExpression(clip);
            });
            m_idle.start();
        });
    }

    ~TextRow() override { finishTyping(); }

    void finishPendingEdit() override { finishTyping(); }

    void refresh(const ClipData& clip, int64_t localFrame, bool) override
    {
        const QString formula = m_host.supportsModifiers() ? m_host.paramExpression(m_ref) : QString();
        m_edit->setToolTip(formula.isEmpty() ? m_desc.tooltip : m_host.paramModifierNote(m_ref));
        m_edit->setProperty("expression", !formula.isEmpty());
        if (!m_typing && !m_formulaPending) {
            const QString text = formula.isEmpty() ? paramaccess::staticValue(clip, m_ref, m_desc).toString()
                                                   : QStringLiteral("= ") + formula;
            if (m_edit->toPlainText() != text) {
                m_refreshing = true;
                m_edit->setPlainText(text);
                m_refreshing = false;
            }
        }
        refreshReset(clip, localFrame);
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == m_edit && event->type() == QEvent::FocusOut)
            finishTyping();
        return ParamRow::eventFilter(watched, event);
    }

private:
    void finishTyping()
    {
        m_idle.stop();
        if (m_formulaPending) {
            m_formulaPending = false;
            const QString text = m_edit->toPlainText();
            if (text.startsWith(QLatin1Char('=')))
                m_host.setParamExpression(m_ref, m_desc, text.mid(1));
        }
        if (!m_typing)
            return;
        m_typing = false;
        m_host.endParamEdit();
    }

    QPlainTextEdit* m_edit = nullptr;
    QTimer m_idle;
    bool m_typing = false; ///< an undo group is open for the current typing burst
    bool m_refreshing = false;
    bool m_formulaPending = false; ///< the text starts with "=" and was not applied yet
};

// ---- Shadertoy: the tabs Image, Common and Buffer A to D with the sources of their channels ----

/// Text of the Shadertoy row, in the context of the base class (a row type has no tr() of its own).
QString st(const char* text)
{
    return QCoreApplication::translate("kk::ParamRow", text);
}

/// The code editor of a tab: tells when a paste replaces everything that was in it with a shader.
class ShaderTextEdit final : public QPlainTextEdit
{
public:
    using QPlainTextEdit::QPlainTextEdit;
    std::function<void()> shaderReplaced;

protected:
    void insertFromMimeData(const QMimeData* source) override
    {
        const QString before = toPlainText();
        const QTextCursor cursor = textCursor();
        const bool all = before.isEmpty() || cursor.selectionEnd() - cursor.selectionStart() >= before.size();
        const bool shader = source && source->text().contains(QLatin1String("mainImage"));
        QPlainTextEdit::insertFromMimeData(source);
        if (all && shader && toPlainText() != before && shaderReplaced)
            shaderReplaced();
    }
};

/// Tabs typed into since a whole shader was last pasted over the Image tab, per clip (this
/// session): they belong to the shader being put together and stay.
QHash<quint64, QSet<QString>>& freshShadertoyTabs()
{
    static QHash<quint64, QSet<QString>> tabs;
    return tabs;
}

class ShadertoyRow final : public ParamRow
{
public:
    ShadertoyRow(const ParamRef& ref, const ParamDescriptor& desc, ParamEditHost& host,
        QGridLayout* grid, int gridRow, QWidget* parentWidget)
        : ParamRow(ref, desc, host, parentWidget)
    {
        m_effect = EffectRegistry::instance().find(QLatin1String(fxid::Shadertoy));
        auto* box = new QWidget(parentWidget);
        box->setObjectName(QStringLiteral("ShadertoyEditor"));
        auto* layout = new QVBoxLayout(box);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(4);
        m_tabs = new QTabWidget(box);
        m_tabs->setObjectName(QStringLiteral("ShadertoyTabs"));
        m_tabs->setDocumentMode(true);
        layout->addWidget(m_tabs);
        // The tab pasted into most often leads.
        addTab(4, st("Image"));
        addTab(-1, st("Common"));
        for (int i = 0; i < 4; ++i)
            addTab(i, st("Buffer %1").arg(QChar(u'A' + i)));
        auto* hint = new QLabel(
            st("Paste a tab's code into the tab of the same name, or a whole Shadertoy JSON "
               "export into Image to fill every tab. A new shader pasted over the whole Image "
               "empties the tabs left from the old one."),
            box);
        hint->setObjectName(QStringLiteral("ShadertoyHint"));
        hint->setWordWrap(true);
        hint->setEnabled(false);
        layout->addWidget(hint);
        // Starting another shader: the Common and Buffer tabs of the last one (and what the
        // Image reads on iChannel0) would still be there, and show up in the new picture.
        auto* clear = new QPushButton(st("New Shader"), box);
        clear->setObjectName(QStringLiteral("ShadertoyNew"));
        clear->setToolTip(st("Empty every tab and set every channel back to Default, ready for "
                             "another shader."));
        connect(clear, &QPushButton::clicked, this, [this] {
            finishTyping();
            m_host.editClip(st("New Shadertoy"), m_ref.clipId, [this](ClipData& clip) {
                const auto set = [&](const QString& key, const QString& value) {
                    paramaccess::setStatic(clip, refFor(key), value);
                };
                set(fxkeys::ShadertoyCode, shadertoy::defaultSource());
                set(fxkeys::ShadertoyCommon, QString());
                for (int p = 0; p < 4; ++p)
                    set(fxkeys::shadertoyBuffer(p), QString());
                for (int p = 0; p < 5; ++p)
                    for (int ch = 0; ch < 4; ++ch)
                        set(fxkeys::shadertoyBinding(p, ch), QStringLiteral("default"));
            });
        });
        layout->addWidget(clear, 0, Qt::AlignLeft);
        grid->addWidget(box, gridRow, 0, 1, paramgrid::kColumnCount);
        m_main = m_tabs;
        m_idle.setSingleShot(true);
        m_idle.setInterval(kTextEditIdleMs);
        connect(&m_idle, &QTimer::timeout, this, [this] { finishTyping(); });
    }

    ~ShadertoyRow() override { finishTyping(); }

    void finishPendingEdit() override { finishTyping(); }

    void refresh(const ClipData& clip, int64_t, bool) override
    {
        for (Tab& t : m_pages) {
            const ParamRef ref = refFor(t.key);
            const ParamDescriptor* d = m_effect ? m_effect->param(t.key) : nullptr;
            if (!d)
                continue;
            const QString text = paramaccess::staticValue(clip, ref, *d).toString();
            if (!m_typing && t.edit->toPlainText() != text) {
                m_refreshing = true;
                t.edit->setPlainText(text);
                m_refreshing = false;
            }
            const QString name = t.title + (text.trimmed().isEmpty() ? QString() : QStringLiteral(" •"));
            if (m_tabs->tabText(t.index) != name)
                m_tabs->setTabText(t.index, name);
            for (int ch = 0; ch < 4 && t.pass >= 0; ++ch) {
                const QString bkey = fxkeys::shadertoyBinding(t.pass, ch);
                const ParamDescriptor* bd = m_effect->param(bkey);
                if (!bd)
                    continue;
                const int at = bd->choices.indexOf(paramaccess::staticValue(clip, refFor(bkey), *bd).toString());
                if (t.combo[ch]->currentIndex() != at)
                    t.combo[ch]->setCurrentIndex(at);
            }
        }
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::FocusOut && qobject_cast<QPlainTextEdit*>(watched))
            finishTyping();
        return ParamRow::eventFilter(watched, event);
    }

private:
    struct Tab
    {
        int pass = 0; ///< 0 to 3 = Buffer A to D, 4 = Image, -1 = Common
        int index = 0;
        QString key;
        QString title;
        QPlainTextEdit* edit = nullptr;
        QComboBox* combo[4] = {};
    };

    [[nodiscard]] ParamRef refFor(const QString& key) const
    {
        ParamRef r = m_ref;
        r.key = key;
        return r;
    }

    void addTab(int pass, const QString& title)
    {
        Tab t;
        t.pass = pass;
        t.title = title;
        t.key = pass < 0 ? fxkeys::ShadertoyCommon : pass == 4 ? fxkeys::ShadertoyCode : fxkeys::shadertoyBuffer(pass);
        auto* page = new QWidget;
        auto* v = new QVBoxLayout(page);
        v->setContentsMargins(0, 4, 0, 0);
        v->setSpacing(4);
        auto* edit = new ShaderTextEdit(page);
        t.edit = edit;
        if (pass == 4)
            edit->shaderReplaced = [this] { dropStaleTabs(); };
        t.edit->setObjectName(QStringLiteral("text:") + t.key);
        t.edit->setFont(uifonts::font(uifonts::Role::Mono));
        t.edit->setLineWrapMode(QPlainTextEdit::NoWrap);
        t.edit->setTabChangesFocus(false);
        t.edit->setFixedHeight(t.edit->fontMetrics().lineSpacing() * kCodeEditLines + 12);
        t.edit->installEventFilter(this);
        v->addWidget(t.edit);
        const QString key = t.key;
        connect(t.edit, &QPlainTextEdit::textChanged, this, [this, key, edit = t.edit] {
            if (m_refreshing)
                return;
            const QString text = edit->toPlainText();
            if (!m_typing) {
                m_host.beginParamEdit(st("Change Shadertoy Code"));
                m_typing = true;
            }
            const ParamRef ref = refFor(key);
            m_host.modifyClip(m_ref.clipId, [ref, text](ClipData& clip) { paramaccess::setStatic(clip, ref, text); });
            freshShadertoyTabs()[m_ref.clipId].insert(key);
            m_idle.start();
        });
        if (pass >= 0) {
            auto* channels = new QGridLayout;
            channels->setContentsMargins(0, 0, 0, 0);
            channels->setHorizontalSpacing(6);
            channels->setVerticalSpacing(3);
            for (int ch = 0; ch < 4; ++ch) {
                const QString bkey = fxkeys::shadertoyBinding(pass, ch);
                const ParamDescriptor* bd = m_effect ? m_effect->param(bkey) : nullptr;
                auto* label = new QLabel(st("iChannel%1").arg(ch), page);
                auto* combo = new QComboBox(page);
                combo->setObjectName(QStringLiteral("choice:") + bkey);
                makeCompact(combo);
                if (bd) {
                    for (int i = 0; i < bd->choices.size(); ++i)
                        combo->addItem(i < bd->choiceLabels.size() ? bd->choiceLabels[i] : bd->choices[i], bd->choices[i]);
                    combo->setToolTip(bd->tooltip);
                    label->setToolTip(bd->tooltip);
                }
                channels->addWidget(label, ch / 2, (ch % 2) * 2, Qt::AlignRight | Qt::AlignVCenter);
                channels->addWidget(combo, ch / 2, (ch % 2) * 2 + 1);
                connect(combo, &QComboBox::activated, this, [this, bkey, combo](int index) {
                    const QString value = combo->itemData(index).toString();
                    const ParamRef ref = refFor(bkey);
                    m_host.editClip(st("Change Shadertoy Channel"), m_ref.clipId,
                        [ref, value](ClipData& clip) { paramaccess::setStatic(clip, ref, value); });
                });
                t.combo[ch] = combo;
            }
            channels->setColumnStretch(1, 1);
            channels->setColumnStretch(3, 1);
            v->addLayout(channels);
        }
        t.index = m_tabs->addTab(page, title);
        m_pages.append(t);
    }

    /// A new shader was pasted over the whole Image: Common and Buffer code from before it, and
    /// the channel choices made for it, would show in (or break) the new picture.
    void dropStaleTabs()
    {
        const QSet<QString> fresh = std::exchange(freshShadertoyTabs()[m_ref.clipId], {});
        QStringList stale;
        for (const Tab& t : std::as_const(m_pages)) {
            if (t.pass != 4 && !fresh.contains(t.key) && !t.edit->toPlainText().isEmpty())
                stale << t.key;
        }
        m_host.modifyClip(m_ref.clipId, [this, stale](ClipData& clip) {
            for (const QString& key : stale)
                paramaccess::setStatic(clip, refFor(key), QString());
            for (int ch = 0; ch < 4; ++ch)
                paramaccess::setStatic(clip, refFor(fxkeys::shadertoyBinding(4, ch)), QStringLiteral("default"));
        });
        for (const Tab& t : std::as_const(m_pages)) {
            if (stale.contains(t.key)) {
                m_refreshing = true;
                t.edit->clear();
                m_refreshing = false;
            }
        }
    }

    void finishTyping()
    {
        m_idle.stop();
        if (!m_typing)
            return;
        m_typing = false;
        m_host.endParamEdit();
        // A whole Shadertoy export in the Image tab: split it into the tabs.
        shadertoy::Tabs tabs;
        const QString image = m_pages.isEmpty() ? QString() : m_pages.first().edit->toPlainText();
        if (!image.trimmed().startsWith(QLatin1Char('{')) || !shadertoy::importExport(image, &tabs))
            return;
        m_host.editClip(st("Import Shadertoy"), m_ref.clipId, [this, tabs](ClipData& clip) {
            const auto set = [&](const QString& key, const QString& value) {
                paramaccess::setStatic(clip, refFor(key), value);
            };
            set(fxkeys::ShadertoyCode, tabs.image);
            set(fxkeys::ShadertoyCommon, tabs.common);
            for (int p = 0; p < 4; ++p)
                set(fxkeys::shadertoyBuffer(p), tabs.buffers[p]);
            for (int p = 0; p < 5; ++p)
                for (int ch = 0; ch < 4; ++ch)
                    set(fxkeys::shadertoyBinding(p, ch), tabs.binding[p][ch]);
        });
    }

    const EffectDescriptor* m_effect = nullptr;
    QTabWidget* m_tabs = nullptr;
    QList<Tab> m_pages;
    QTimer m_idle;
    bool m_typing = false;
    bool m_refreshing = false;
};

// ---- Curve: the tone-curve graph (Curves effect) ----

class CurveRow final : public ParamRow
{
public:
    CurveRow(const ParamRef& ref, const ParamDescriptor& desc, ParamEditHost& host,
        QGridLayout* grid, int gridRow, QWidget* parentWidget)
        : ParamRow(ref, desc, host, parentWidget)
    {
        addCommonWidgets(grid, gridRow, parentWidget);
        m_label->setAlignment(Qt::AlignRight | Qt::AlignTop);
        m_editor = new CurveEditor(parentWidget);
        m_editor->setObjectName(QStringLiteral("curve:") + desc.key);
        // The channel curves in their channel's colour (the scheme's red / green / blue).
        const SchemeColors& sc = schemeColors();
        if (desc.key == fxkeys::RedCurve)
            m_editor->setCurveColor(sc.negative);
        else if (desc.key == fxkeys::GreenCurve)
            m_editor->setCurveColor(sc.positive);
        else if (desc.key == fxkeys::BlueCurve)
            m_editor->setCurveColor(sc.link);
        grid->addWidget(m_editor, gridRow, paramgrid::kEditor, 1, 3);
        m_main = m_editor;
        connect(m_editor, &CurveEditor::editStarted, this, [this] {
            m_host.beginParamEdit(changeLabel());
            m_inGesture = true;
        });
        connect(m_editor, &CurveEditor::pointsEdited, this, [this](const curve::Points& points) {
            const QString text = curve::format(points);
            m_host.modifyClip(m_ref.clipId,
                [this, text](ClipData& clip) { paramaccess::setStatic(clip, m_ref, text); });
        });
        connect(m_editor, &CurveEditor::editFinished, this, [this] { finishGesture(); });
        connect(m_editor, &CurveEditor::pointsCommitted, this, [this](const curve::Points& points) {
            const QString text = curve::format(points);
            m_host.editClip(changeLabel(), m_ref.clipId,
                [this, text](ClipData& clip) { paramaccess::setStatic(clip, m_ref, text); });
        });
    }

    ~CurveRow() override { finishGesture(); }

    void refresh(const ClipData& clip, int64_t localFrame, bool) override
    {
        if (!m_inGesture) {
            const QString text = paramaccess::staticValue(clip, m_ref, m_desc).toString();
            if (text != m_text) {
                m_text = text;
                m_editor->setPoints(curve::parse(text));
            }
        }
        refreshReset(clip, localFrame);
    }

private:
    void finishGesture()
    {
        if (!m_inGesture)
            return;
        m_inGesture = false;
        m_host.endParamEdit();
    }

    CurveEditor* m_editor = nullptr;
    QString m_text;
    bool m_inGesture = false;
};

// ---- File: file name + Browse button ----

class FileRow final : public ParamRow
{
public:
    FileRow(const ParamRef& ref, const ParamDescriptor& desc, ParamEditHost& host,
        QGridLayout* grid, int gridRow, QWidget* parentWidget)
        : ParamRow(ref, desc, host, parentWidget)
    {
        addCommonWidgets(grid, gridRow, parentWidget);
        auto* box = new QWidget(parentWidget);
        auto* layout = new QHBoxLayout(box);
        layout->setContentsMargins(0, 0, 0, 0);
        m_name = new QLineEdit(box);
        m_name->setObjectName(QStringLiteral("file:") + desc.key);
        m_name->setReadOnly(true);
        m_name->setPlaceholderText(tr("No file"));
        m_browse = new QToolButton(box);
        m_browse->setObjectName(QStringLiteral("browse:") + desc.key);
        m_browse->setText(tr("Browse…"));
        m_browse->setToolTip(tr("Choose the file"));
        layout->addWidget(m_name, 1);
        if (desc.mediaPoolPicker) {
            m_pool = new QToolButton(box);
            m_pool->setObjectName(QStringLiteral("mediaPool:") + desc.key);
            m_pool->setText(tr("Media Pool"));
            m_pool->setToolTip(tr("Use a still picture of the media pool"));
            m_pool->setPopupMode(QToolButton::InstantPopup);
            auto* menu = new QMenu(m_pool);
            m_pool->setMenu(menu);
            connect(menu, &QMenu::aboutToShow, this, [this, menu] {
                menu->clear();
                const auto pictures = m_host.mediaPoolPictures();
                for (const auto& [name, path] : pictures) {
                    QAction* a = menu->addAction(name);
                    connect(a, &QAction::triggered, this, [this, path = path] {
                        m_host.editClip(changeLabel(), m_ref.clipId, [this, path](ClipData& clip) {
                            paramaccess::setStatic(clip, m_ref, path);
                        });
                    });
                }
                if (pictures.isEmpty())
                    menu->addAction(tr("No still pictures in the media pool"))->setEnabled(false);
                menu->addSeparator();
                QAction* none = menu->addAction(tr("None"));
                connect(none, &QAction::triggered, this, [this] {
                    m_host.editClip(changeLabel(), m_ref.clipId, [this](ClipData& clip) {
                        paramaccess::setStatic(clip, m_ref, QString());
                    });
                });
            });
            layout->addWidget(m_pool);
        }
        layout->addWidget(m_browse);
        grid->addWidget(box, gridRow, paramgrid::kEditor, 1, 3);
        m_main = m_browse;
        m_extra.append(box);
        connect(m_browse, &QToolButton::clicked, this, [this] {
            const QString picked = m_host.pickFile(m_path, m_desc.label, m_desc.fileFilter);
            if (picked.isEmpty() || picked == m_path)
                return;
            const QString absolute = QFileInfo(picked).absoluteFilePath();
            m_host.editClip(changeLabel(), m_ref.clipId, [this, absolute](ClipData& clip) {
                paramaccess::setStatic(clip, m_ref, absolute);
            });
        });
    }

    void refresh(const ClipData& clip, int64_t localFrame, bool) override
    {
        const QString path = paramaccess::staticValue(clip, m_ref, m_desc).toString();
        if (path != m_path || m_name->text().isEmpty() != path.isEmpty()) {
            m_path = path;
            const QFileInfo info(path);
            m_name->setText(path.isEmpty() ? QString() : info.fileName());
            const bool missing = !path.isEmpty() && !info.exists();
            m_name->setToolTip(missing ? tr("Missing: %1").arg(path) : path);
            QFont font = m_name->font();
            font.setItalic(missing);
            m_name->setFont(font);
        }
        refreshReset(clip, localFrame);
    }

private:
    QLineEdit* m_name = nullptr;
    QToolButton* m_browse = nullptr;
    QToolButton* m_pool = nullptr;
    QString m_path;
};

} // namespace

// ---- ParamRow base ----

ParamRow::ParamRow(
    const ParamRef& ref, const ParamDescriptor& desc, ParamEditHost& host, QObject* parent)
    : QObject(parent)
    , m_ref(ref)
    , m_desc(desc)
    , m_host(host)
{ }

void ParamRow::addCommonWidgets(QGridLayout* grid, int gridRow, QWidget* parentWidget)
{
    m_label = new QLabel(m_desc.label, parentWidget);
    m_label->setObjectName(QStringLiteral("InspectorParamLabel"));
    m_label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_label->setProperty(VimRowOps::kRowProperty, QVariant::fromValue<QObject*>(this));
    grid->addWidget(m_label, gridRow, paramgrid::kLabel,
        m_desc.type == ParamType::String && (m_desc.key == keys::Text || m_desc.multiline)
            ? Qt::AlignRight | Qt::AlignTop
            : Qt::AlignRight | Qt::AlignVCenter);

    if (m_host.supportsPresets(m_ref)) {
        // Quiet, the size of the reset button, just left of it (GitHub issue 74).
        m_preset = makeToolButton(parentWidget, InspectorGlyph::Preset,
            tr("Presets for %1: save the value and keys, or apply a saved one").arg(m_desc.label));
        m_preset->setObjectName(QStringLiteral("PresetButton"));
        m_preset->setProperty("presetKey", m_desc.key);
        grid->addWidget(m_preset, gridRow, paramgrid::kPreset);
        connect(m_preset, &QToolButton::clicked, this,
            [this] { m_host.showPresetMenu(m_ref, m_desc, m_preset); });
    }
    m_reset = makeToolButton(parentWidget, InspectorGlyph::Reset, tr("Reset to default"));
    grid->addWidget(m_reset, gridRow, paramgrid::kReset);
    connect(m_reset, &QToolButton::clicked, this, [this] {
        m_host.setActiveParam(m_ref, m_desc);
        m_host.editClip(tr("Reset %1").arg(m_desc.label), m_ref.clipId,
            [this](ClipData& clip) { paramaccess::reset(clip, m_ref, m_desc); });
    });
}

void ParamRow::installTextExpressionMenu(QWidget* editor)
{
    if (!m_host.supportsModifiers() || m_desc.type != ParamType::String)
        return;
    for (QWidget* w : {editor, static_cast<QWidget*>(m_label)}) {
        if (!w)
            continue;
        w->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(w, &QWidget::customContextMenuRequested, this, [this, w, editor](const QPoint& pos) {
            std::unique_ptr<QMenu> menu;
            if (w == editor) {
                if (auto* line = qobject_cast<QLineEdit*>(editor))
                    menu.reset(line->createStandardContextMenu());
                else if (auto* text = qobject_cast<QPlainTextEdit*>(editor))
                    menu.reset(text->createStandardContextMenu());
            }
            if (!menu)
                menu = std::make_unique<QMenu>();
            const int before = int(menu->actions().size());
            if (before > 0)
                menu->addSeparator();
            m_host.fillParamMenu(m_ref, m_desc, *menu);
            if (menu->actions().size() > before + 1)
                menu->exec(w->mapToGlobal(pos));
        });
    }
}

void ParamRow::clearTextExpression(ClipData& clip) const
{
    ParamRef r = m_ref;
    r.key = textexpr::expressionKey(m_ref.key);
    if (!paramaccess::staticValue(clip, r, ParamDescriptor {}).toString().isEmpty())
        paramaccess::setStatic(clip, r, QString());
}

void ParamRow::refreshReset(const ClipData& clip, int64_t localFrame)
{
    const bool modified = paramaccess::isModified(clip, m_ref, m_desc, localFrame);
    if (modified != m_resetEnabled) {
        m_resetEnabled = modified;
        m_reset->setEnabled(modified);
    }
}

QString ParamRow::changeLabel() const
{
    return tr("Change %1").arg(m_desc.label);
}

// ---- Keyboard access (VimRowOps) ----

bool ParamRow::keyable() const
{
    return m_desc.animatable && m_desc.isScalar() && m_ref.scope != ParamScope::TransitionIn
        && m_ref.scope != ParamScope::TransitionOut;
}

void ParamRow::applyScalarOnce(double shown)
{
    const double value = m_desc.displayed(shown);
    m_host.setActiveParam(m_ref, m_desc);
    const quint64 clipId = m_ref.clipId;
    m_host.editClip(changeLabel(), clipId, [this, clipId, value](ClipData& clip) {
        paramaccess::setScalar(clip, m_ref, m_desc, m_host.localFrame(clipId), value);
    });
}

void ParamRow::toggleKey()
{
    const ClipData* clip = m_host.clip(m_ref.clipId);
    if (!clip)
        return;
    m_host.setActiveParam(m_ref, m_desc);
    const int64_t frame = m_host.localFrame(m_ref.clipId);
    const AnimatedValue* anim = paramaccess::animated(*clip, m_ref);
    const QString label
        = anim && anim->hasKeyAt(frame) ? tr("Remove Keyframe") : tr("Add Keyframe");
    m_host.editClip(label, m_ref.clipId,
        [this, frame](ClipData& c) { paramaccess::toggleKey(c, m_ref, m_desc, frame); });
}

void ParamRow::jump(bool forward)
{
    const ClipData* clip = m_host.clip(m_ref.clipId);
    const AnimatedValue* anim = clip ? paramaccess::animated(*clip, m_ref) : nullptr;
    if (!anim)
        return;
    const int64_t frame = m_host.localFrame(m_ref.clipId);
    const auto target = forward ? anim->nextKeyFrame(frame) : anim->previousKeyFrame(frame);
    if (target)
        m_host.seekLocalFrame(m_ref.clipId, *target);
}

QList<QWidget*> ParamRow::vimWidgets() const
{
    QList<QWidget*> widgets {m_label, m_reset};
    if (m_preset)
        widgets.append(m_preset);
    if (m_main)
        widgets.append(m_main);
    widgets.append(m_extra);
    return widgets;
}

bool ParamRow::vimStep(int steps, double scale)
{
    const ClipData* clip = m_host.clip(m_ref.clipId);
    if (!clip || steps == 0)
        return false;
    if (m_desc.isScalar()) {
        const int64_t frame = m_host.localFrame(m_ref.clipId);
        double shown = m_desc.displayed(paramaccess::scalar(*clip, m_ref, m_desc, frame));
        double step = m_desc.step * scale;
        if (m_desc.type == ParamType::Int)
            step = std::max(1.0, std::round(step));
        // Rounded to the decimals the field shows (one more for the fine step), so 0.1 added
        // ten times is 1.0, not 0.99999.
        const int decimals = decimalsForStep(m_desc) + (scale < 1.0 ? 1 : 0);
        const double unit = std::pow(10.0, decimals);
        shown = std::clamp(shown + steps * step, m_desc.min, m_desc.max);
        shown = std::round(shown * unit) / unit;
        applyScalarOnce(shown);
        return true;
    }
    if (m_desc.type == ParamType::Bool) {
        const bool on = !paramaccess::staticValue(*clip, m_ref, m_desc).toBool();
        m_host.editClip(changeLabel(), m_ref.clipId,
            [this, on](ClipData& c) { paramaccess::setStatic(c, m_ref, on); });
        return true;
    }
    if (m_desc.type == ParamType::Choice && !m_desc.choices.isEmpty()) {
        const int n = int(m_desc.choices.size());
        const int at = std::max<qsizetype>(
            0, m_desc.choices.indexOf(paramaccess::staticValue(*clip, m_ref, m_desc).toString()));
        const QString value = m_desc.choices[((at + steps) % n + n) % n];
        m_host.editClip(changeLabel(), m_ref.clipId,
            [this, value](ClipData& c) { paramaccess::setStatic(c, m_ref, value); });
        return true;
    }
    return false;
}

bool ParamRow::vimReset()
{
    if (!m_reset || !m_reset->isEnabled())
        return false;
    m_reset->click();
    return true;
}

bool ParamRow::vimEdit()
{
    if (!m_main)
        return false;
    if (auto* field = qobject_cast<ValueField*>(m_main)) {
        field->setFocus(Qt::OtherFocusReason);
        field->startTextEdit();
        return true;
    }
    if (auto* line = qobject_cast<QLineEdit*>(m_main)) {
        if (line->isReadOnly())
            return false;
        line->setFocus(Qt::OtherFocusReason);
        line->end(false);
        return true;
    }
    if (auto* text = qobject_cast<QPlainTextEdit*>(m_main)) {
        text->setFocus(Qt::OtherFocusReason);
        text->moveCursor(QTextCursor::End);
        return true;
    }
    return vimActivate();
}

bool ParamRow::vimActivate()
{
    if (!m_main)
        return false;
    if (qobject_cast<ValueField*>(m_main) || qobject_cast<QLineEdit*>(m_main)
        || qobject_cast<QPlainTextEdit*>(m_main))
        return vimEdit();
    if (auto* button = qobject_cast<QAbstractButton*>(m_main)) {
        if (!button->isEnabled())
            return false;
        button->click();
        return true;
    }
    if (auto* combo = qobject_cast<QComboBox*>(m_main)) {
        combo->setFocus(Qt::OtherFocusReason);
        combo->showPopup();
        return true;
    }
    return false;
}

QVariant ParamRow::vimValue() const
{
    const ClipData* clip = m_host.clip(m_ref.clipId);
    if (!clip || m_desc.type == ParamType::Curve)
        return {};
    QVariant value;
    if (m_desc.isScalar()) {
        const int64_t frame = m_host.localFrame(m_ref.clipId);
        value = m_desc.displayed(paramaccess::scalar(*clip, m_ref, m_desc, frame));
    } else {
        value = paramaccess::staticValue(*clip, m_ref, m_desc);
    }
    return QVariantList {int(m_desc.type), value};
}

bool ParamRow::vimSetValue(const QVariant& packed)
{
    const QVariantList list = packed.toList();
    if (list.size() != 2 || list[0].toInt() != int(m_desc.type) || m_desc.type == ParamType::Curve)
        return false;
    if (m_desc.isScalar()) {
        applyScalarOnce(std::clamp(list[1].toDouble(), m_desc.min, m_desc.max));
        return true;
    }
    const QVariant value = list[1];
    m_host.editClip(changeLabel(), m_ref.clipId,
        [this, value](ClipData& c) { paramaccess::setStatic(c, m_ref, value); });
    return true;
}

bool ParamRow::vimToggleKeyframe()
{
    if (!keyable())
        return false;
    toggleKey();
    return true;
}

bool ParamRow::vimJumpKeyframe(bool forward)
{
    if (!keyable())
        return false;
    jump(forward);
    return true;
}

bool ParamRow::vimDeleteKeyframe()
{
    const ClipData* clip = m_host.clip(m_ref.clipId);
    if (!keyable() || !clip)
        return false;
    const AnimatedValue* anim = paramaccess::animated(*clip, m_ref);
    if (!anim || !anim->hasKeyAt(m_host.localFrame(m_ref.clipId)))
        return false;
    toggleKey();
    return true;
}

bool ParamRow::vimSetInterp(Ease ease)
{
    const ClipData* clip = m_host.clip(m_ref.clipId);
    if (!keyable() || !clip)
        return false;
    const int64_t frame = m_host.localFrame(m_ref.clipId);
    if (!paramaccess::keyInterp(*clip, m_ref, frame))
        return false;
    kk::Interp mode = kk::Interp::Linear;
    switch (ease) {
    case Ease::Linear:
        mode = kk::Interp::Linear;
        break;
    case Ease::EaseIn:
        mode = kk::Interp::EaseIn;
        break;
    case Ease::EaseOut:
        mode = kk::Interp::EaseOut;
        break;
    case Ease::EaseInOut:
        mode = kk::Interp::EaseInOut;
        break;
    case Ease::Smooth:
        mode = kk::Interp::Smooth;
        break;
    case Ease::Hold:
        mode = kk::Interp::Hold;
        break;
    }
    m_host.editClip(tr("Change Keyframe Interpolation"), m_ref.clipId,
        [this, frame, mode](ClipData& c) { paramaccess::setKeyInterp(c, m_ref, frame, mode); });
    return true;
}

static ParamRow* createRow(const ParamRef& ref, const ParamDescriptor& desc, ParamEditHost& host,
    QGridLayout* grid, int gridRow, QWidget* parentWidget)
{
    switch (desc.type) {
    case ParamType::Double:
    case ParamType::Int:
        return new NumberRow(ref, desc, host, grid, gridRow, parentWidget);
    case ParamType::Bool:
        return new BoolRow(ref, desc, host, grid, gridRow, parentWidget);
    case ParamType::Color:
        return new ColorRow(ref, desc, host, grid, gridRow, parentWidget);
    case ParamType::Choice:
        return new ChoiceRow(ref, desc, host, grid, gridRow, parentWidget);
    case ParamType::String:
        // Well-known string keys get specialised editors; everything else a line edit.
        if (desc.key == fxkeys::ShadertoyCode)
            return new ShadertoyRow(ref, desc, host, grid, gridRow, parentWidget);
        if (desc.key == keys::Text || desc.multiline)
            return new TextRow(ref, desc, host, grid, gridRow, parentWidget);
        if (desc.key == keys::Font)
            return new FontRow(ref, desc, host, grid, gridRow, parentWidget);
        return new LineRow(ref, desc, host, grid, gridRow, parentWidget);
    case ParamType::Curve:
        return new CurveRow(ref, desc, host, grid, gridRow, parentWidget);
    case ParamType::File:
        return new FileRow(ref, desc, host, grid, gridRow, parentWidget);
    }
    return nullptr;
}

ParamRow* ParamRow::create(const ParamRef& ref, const ParamDescriptor& desc, ParamEditHost& host,
    QGridLayout* grid, int gridRow, QWidget* parentWidget)
{
    ParamRow* row = createRow(ref, desc, host, grid, gridRow, parentWidget);
    if (row && !desc.tooltip.isEmpty()) {
        // The descriptor's own sentence on the label and the editor (before the editor's hint).
        if (row->m_label)
            row->m_label->setToolTip(desc.tooltip);
        if (row->m_main) {
            const QString hint = row->m_main->toolTip();
            row->m_main->setToolTip(hint.isEmpty() ? desc.tooltip : desc.tooltip + QStringLiteral("\n") + hint);
        }
    }
    return row;
}

} // namespace kk
