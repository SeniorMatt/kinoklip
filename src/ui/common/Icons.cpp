// SPDX-License-Identifier: GPL-3.0-or-later
// Icon lookup: Breeze theme icons for standard actions, tinted own SVGs for editor glyphs.
#include "ui/common/Icons.h"

#include "ui/common/StyleTokens.h"

#include <QFile>
#include <QGuiApplication>
#include <QIconEngine>
#include <QLoggingCategory>
#include <QPainter>
#include <QPalette>
#include <QPixmapCache>
#include <QSet>
#include <QSvgRenderer>

namespace kk {

namespace {

Q_LOGGING_CATEGORY(lcIcons, "kk.ui.icons", QtInfoMsg)

QString iconPath(const QString& name)
{
    return QStringLiteral(":/icons/%1.svg").arg(name);
}

/// The Kinoklip icon set (drawn from scratch to match the look of the Kinoklip theme) lives in
/// resources/icons/kinoklip/. <name>-active.svg is a multicoloured variant of the checked state
/// (the current page); it is drawn untinted.
QString kinoklipPath(const QString& name, bool active = false)
{
    return QStringLiteral(":/icons/kinoklip/%1%2.svg").arg(name, active ? QStringLiteral("-active") : QString());
}

/// The Kinoklip set is part of the Resolve look: off, the theme icons and our older SVGs stay.
bool kinoklipOn()
{
    return style::resolveLook() && style::kinoklipActive();
}

/// Our icon name -> freedesktop / Breeze icon name. Names not listed here (blade, trim,
/// insert/overwrite, mark in/out, edit points, snapping, single viewer, the page and some panel
/// glyphs) have no fitting Breeze icon and keep our own SVG, tinted from the palette.
/// tests/app/test_theme.cpp checks that every target exists in the Breeze theme.
struct ThemeIcon
{
    const char* ours;
    const char* theme;
};
// clang-format off
constexpr ThemeIcon kThemeIcons[] = {
    {"add",              "list-add"},
    {"audio",            "audio-volume-high"},
    {"audio_file",       "audio-x-generic"},
    {"dynamic_trim",     "chronometer-start"}, // Breeze only: no own SVG (tool bar, spec 8.23)
    {"edit",             "document-edit"},
    {"export",           "document-export"},
    {"film",             "video-x-generic"},
    {"folder",           "folder"},
    {"smart_bin",        "folder-calculate"},
    {"power_bin",        "folder-favorites"},
    {"flag",             "flag"},
    {"fullscreen",       "view-fullscreen"},
    {"go_end",           "media-skip-forward"},
    {"go_start",         "media-skip-backward"},
    {"go_up",            "go-up"},
    {"grid_view",        "view-list-icons"},
    {"hidden",           "view-hidden"},
    {"image",            "image-x-generic"},
    {"import",           "document-import"},
    {"keyframe_next",    "keyframe-next"},
    {"keyframe_on",      "keyframe-add"},
    {"keyframe_prev",    "keyframe-previous"},
    {"link",             "link"},
    {"list_view",        "view-list-details"},
    {"lock",             "object-locked"},
    {"loop",             "media-playlist-repeat"},
    {"marker",           "bookmark-new"},
    {"mute",             "audio-volume-muted"},
    {"next_frame",       "media-seek-forward"},
    {"panel_edit_index", "view-list-text"},
    {"panel_inspector",  "document-properties"},
    {"panel_lightbox",   "view-preview"},
    {"panel_luts",       "color-management"},
    {"panel_metadata",   "documentinfo"},
    {"panel_online",     "internet-web-browser"},
    {"panel_mixer",      "view-media-equalizer"},
    {"panel_transcript", "draw-text"},
    {"pause",            "media-playback-pause"},
    {"play",             "media-playback-start"},
    {"prev_frame",       "media-seek-backward"},
    {"remove",           "list-remove"},
    {"search",           "edit-find"},
    {"select",           "tool-pointer"},
    {"solo",             "audio-headphones"},
    {"split",            "edit-cut"},
    {"stop",             "media-playback-stop"},
    {"title_clip",       "draw-text"},
    {"unlock",           "object-unlocked"},
    {"visible",          "view-visible"},
    {"warning",          "dialog-warning"},
    {"zoom_fit",         "zoom-fit-best"},
    {"zoom_in",          "zoom-in"},
    {"zoom_out",         "zoom-out"},
};
// clang-format on

/// Panel-button glyphs that only the Kinoklip set draws: under every other look they show the
/// older icon of this name (so the Breeze look keeps what it had).
constexpr ThemeIcon kOlderLook[] = {
    {"panel_clips",    "strip_view"},
    {"panel_gallery",  "image"},
    {"panel_scopes",   "grid_view"},
    {"panel_spline",   "curve_editor"},
    {"panel_timeline", "timeline"},
};

/// Draws the SVG (designed in a single colour) and replaces its colour with the tint.
class TintedSvgIconEngine : public QIconEngine
{
public:
    /// @p fallback is what the other themes show for a name that the Kinoklip set also draws
    /// (a Breeze theme icon, or null for our own resources/icons/<name>.svg).
    TintedSvgIconEngine(const QString& name, const QColor& fixedColor, const QIcon& fallback = {})
        : m_name(name)
        , m_fixedColor(fixedColor)
        , m_fallback(fallback)
    { }

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State state) override
    {
        const qreal dpr = painter->device() ? painter->device()->devicePixelRatioF() : 1.0;
        QPixmap pm = pixmap(rect.size() * dpr, mode, state);
        pm.setDevicePixelRatio(dpr);
        painter->drawPixmap(rect, pm);
    }

    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override
    {
        // The set is chosen at paint time, so a theme switch needs no new icon objects.
        const bool inSet = QFile::exists(kinoklipPath(m_name));
        // A name that only the Kinoklip set draws (no theme icon, no older SVG) is drawn from
        // it in every look: there is nothing else to show.
        const bool onlyInSet = inSet && m_fallback.isNull() && !QFile::exists(iconPath(m_name));
        const bool kk = inSet && (kinoklipOn() || onlyInSet);
        if (!kk && !m_fallback.isNull())
            return m_fallback.pixmap(size, mode, state);
        const bool coloured = kk && state == QIcon::On && QFile::exists(kinoklipPath(m_name, true));
        const QColor tint = tintFor(mode, state);
        const QString key = QStringLiteral("kkicon:%1:%2:%3x%4:%5")
                                .arg(kk ? (coloured ? 'c' : 'k') : 'o')
                                .arg(m_name)
                                .arg(size.width())
                                .arg(size.height())
                                .arg(coloured ? 0 : tint.rgba(), 0, 16);
        QPixmap cached;
        if (QPixmapCache::find(key, &cached))
            return cached;

        QImage image(size, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QSvgRenderer renderer(kk ? kinoklipPath(m_name, coloured) : iconPath(m_name));
        if (renderer.isValid()) {
            QPainter p(&image);
            renderer.render(&p, QRectF(QPointF(0, 0), QSizeF(size)));
            if (!coloured) {
                p.setCompositionMode(QPainter::CompositionMode_SourceIn);
                p.fillRect(image.rect(), tint);
            } else if (mode == QIcon::Disabled) {
                p.setCompositionMode(QPainter::CompositionMode_DestinationIn);
                p.fillRect(image.rect(), QColor(0, 0, 0, 90));
            }
        }
        QPixmap result = QPixmap::fromImage(image);
        QPixmapCache::insert(key, result);
        return result;
    }

    QSize actualSize(const QSize& size, QIcon::Mode, QIcon::State) override { return size; }
    QIconEngine* clone() const override
    {
        return new TintedSvgIconEngine(m_name, m_fixedColor, m_fallback);
    }
    QString key() const override { return QStringLiteral("kk.tintedsvg"); }

private:
    /// Same colours Breeze icons get from KIconEngine: text colour normally, highlighted text
    /// on selections, faded when disabled. Checked/hovered states are shown by the widget
    /// style's button background (Breeze convention), not by recolouring the glyph.
    QColor tintFor(QIcon::Mode mode, QIcon::State state) const
    {
        Q_UNUSED(state);
        const QPalette pal = QGuiApplication::palette();
        QColor c = m_fixedColor.isValid() ? m_fixedColor
            : mode == QIcon::Selected     ? pal.color(QPalette::HighlightedText)
                                          : pal.color(QPalette::WindowText);
        if (mode == QIcon::Disabled)
            c.setAlphaF(0.35f);
        return c;
    }

    QString m_name;
    QColor m_fixedColor;
    QIcon m_fallback;
};

/// A theme icon (Breeze, or whatever the icon theme is) whose single-colour glyphs follow the
/// palette. KIconEngine does that itself where it works; where it does not (the glyph stays the
/// theme's dark grey on a dark colour scheme: seen in the Debian-built AppImage) or the theme is a
/// plain one, this makes sure a symbolic icon is drawn in the text colour. Multi-colour icons
/// (folders, application icons) are left as they are.
class ThemeIconEngine : public QIconEngine
{
public:
    explicit ThemeIconEngine(const QIcon& inner)
        : m_inner(inner)
    { }

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State state) override
    {
        const qreal dpr = painter->device() ? painter->device()->devicePixelRatioF() : 1.0;
        QPixmap pm = pixmap(rect.size() * dpr, mode, state);
        pm.setDevicePixelRatio(dpr);
        painter->drawPixmap(rect, pm);
    }

    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override
    {
        const QPalette pal = QGuiApplication::palette();
        QColor tint = mode == QIcon::Selected ? pal.color(QPalette::HighlightedText)
                                              : pal.color(QPalette::WindowText);
        if (mode == QIcon::Disabled)
            tint.setAlphaF(0.35f);
        const QString key = QStringLiteral("kkthm:%1:%2x%3:%4:%5:%6")
                                .arg(m_inner.cacheKey())
                                .arg(size.width())
                                .arg(size.height())
                                .arg(int(mode))
                                .arg(int(state))
                                .arg(tint.rgba(), 0, 16);
        QPixmap cached;
        if (QPixmapCache::find(key, &cached))
            return cached;
        // The glyph itself, not yet faded: the fade of a disabled icon is the tint's alpha.
        QPixmap raw = m_inner.pixmap(size, mode == QIcon::Disabled ? QIcon::Normal : mode, state);
        if (raw.isNull())
            return raw;
        QImage image = raw.toImage().convertToFormat(QImage::Format_ARGB32);
        if (isSingleColour(image)) {
            QImage out(image.size(), QImage::Format_ARGB32_Premultiplied);
            out.setDevicePixelRatio(image.devicePixelRatio());
            out.fill(Qt::transparent);
            QPainter p(&out);
            p.drawImage(0, 0, image);
            p.setCompositionMode(QPainter::CompositionMode_SourceIn);
            p.fillRect(out.rect(), tint);
            p.end();
            raw = QPixmap::fromImage(out);
        } else if (mode == QIcon::Disabled) {
            raw = m_inner.pixmap(size, mode, state);
        }
        QPixmapCache::insert(key, raw);
        return raw;
    }

    QSize actualSize(const QSize& size, QIcon::Mode mode, QIcon::State state) override
    {
        return m_inner.actualSize(size, mode, state);
    }
    QIconEngine* clone() const override { return new ThemeIconEngine(m_inner); }
    QString iconName() override { return m_inner.name(); }
    QString key() const override { return QStringLiteral("kk.themeicon"); }

private:
    /// True if every clearly visible pixel is a grey (or one colour of little variety): a
    /// symbolic glyph.
    static bool isSingleColour(const QImage& image)
    {
        int seen = 0;
        int lumMin = 255;
        int lumMax = 0;
        for (int y = 0; y < image.height(); ++y) {
            const auto* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
            for (int x = 0; x < image.width(); ++x) {
                const QRgb c = line[x];
                if (qAlpha(c) < 160)
                    continue;
                const int hi = qMax(qRed(c), qMax(qGreen(c), qBlue(c)));
                const int lo = qMin(qRed(c), qMin(qGreen(c), qBlue(c)));
                if (hi - lo > 40)
                    return false; // coloured
                lumMin = qMin(lumMin, hi);
                lumMax = qMax(lumMax, hi);
                ++seen;
            }
        }
        return seen > 0 && lumMax - lumMin <= 48;
    }

    QIcon m_inner;
};

QIcon makeIcon(const QString& name, const QColor& color, const QIcon& fallback = {})
{
    if (!hasIcon(name)) {
        static QSet<QString> warned;
        if (!warned.contains(name)) {
            warned.insert(name);
            qCWarning(lcIcons) << "unknown icon" << name;
        }
        return {};
    }
    return QIcon(new TintedSvgIconEngine(name, color, fallback));
}

/// Engine of paletteIcon(): looks the colour up at paint time.
class PaletteIconEngine final : public QIconEngine
{
public:
    PaletteIconEngine(QString key, GlyphPainter draw, qreal normalOpacity)
        : m_key(std::move(key))
        , m_draw(std::move(draw))
        , m_normalOpacity(normalOpacity)
    { }

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State state) override
    {
        const qreal dpr = painter->device() ? painter->device()->devicePixelRatioF() : 1.0;
        painter->drawPixmap(rect, scaledPixmap(rect.size(), mode, state, dpr));
    }

    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override
    {
        return scaledPixmap(size, mode, state, 1.0);
    }

    QPixmap scaledPixmap(const QSize& size, QIcon::Mode mode, QIcon::State, qreal scale) override
    {
        const QPalette pal = QGuiApplication::palette();
        QColor c;
        switch (mode) {
        case QIcon::Disabled:
            c = pal.color(QPalette::Disabled, QPalette::WindowText);
            break;
        case QIcon::Selected:
            c = pal.color(QPalette::Active, QPalette::HighlightedText);
            break;
        case QIcon::Active:
            c = pal.color(QPalette::Active, QPalette::WindowText);
            break;
        case QIcon::Normal:
            c = pal.color(QPalette::Active, QPalette::WindowText);
            c.setAlphaF(float(c.alphaF() * m_normalOpacity));
            break;
        }
        const QSize device = (QSizeF(size) * scale).toSize();
        const QString key = QStringLiteral("kkpal:%1%2:%3x%4:%5")
                                .arg(m_key, kinoklipOn() ? QStringLiteral("+kk") : QString())
                                .arg(device.width())
                                .arg(device.height())
                                .arg(c.rgba(), 0, 16);
        QPixmap cached;
        if (QPixmapCache::find(key, &cached))
            return cached;
        QPixmap pm(device);
        pm.setDevicePixelRatio(scale);
        pm.fill(Qt::transparent);
        {
            QPainter p(&pm);
            p.setRenderHint(QPainter::Antialiasing);
            m_draw(p, QSizeF(size), c);
        }
        QPixmapCache::insert(key, pm);
        return pm;
    }

    QSize actualSize(const QSize& size, QIcon::Mode, QIcon::State) override { return size; }
    QIconEngine* clone() const override
    {
        return new PaletteIconEngine(m_key, m_draw, m_normalOpacity);
    }
    QString key() const override { return QStringLiteral("kk.paletteicon"); }

private:
    QString m_key;
    GlyphPainter m_draw;
    qreal m_normalOpacity;
};

} // namespace

QIcon paletteIcon(const QString& cacheKey, GlyphPainter draw, qreal normalOpacity)
{
    return QIcon(new PaletteIconEngine(cacheKey, std::move(draw), normalOpacity));
}

QString themeIconName(const QString& name)
{
    for (const ThemeIcon& entry : kThemeIcons) {
        if (name == QLatin1String(entry.ours))
            return QLatin1String(entry.theme);
    }
    return {};
}

QIcon themeIcon(const QString& themeName)
{
    const QIcon inner = QIcon::fromTheme(themeName);
    return inner.isNull() ? inner : QIcon(new ThemeIconEngine(inner));
}

QIcon icon(const QString& name)
{
    // Theme icons follow theme and palette changes by themselves (QIconLoaderEngine reloads
    // on a theme switch, KIconEngine recolours per paint), so they can be cached by callers.
    const QString themeName = themeIconName(name);
    const bool themed = !themeName.isEmpty() && QIcon::hasThemeIcon(themeName);
    // With the Resolve look a name the Kinoklip set draws is resolved at paint time: that set
    // under the Kinoklip style, the theme icon or our older SVG under any other style. Without
    // it the Kinoklip set is not used at all.
    QIcon older = themed ? themeIcon(themeName) : QIcon();
    for (const ThemeIcon& entry : kOlderLook) {
        if (name == QLatin1String(entry.ours))
            older = icon(QLatin1String(entry.theme));
    }
    if (style::resolveLook() && hasKinoklipIcon(name))
        return makeIcon(name, QColor(), older);
    if (!older.isNull() && !themed)
        return older; // the older look of a panel glyph (Resolve look off)
    if (themed)
        return themeIcon(themeName);
    // Only the Kinoklip set draws these two: without the Resolve look and without the theme icon
    // they stay empty rather than show Kinoklip art under another look.
    if (name == QLatin1String("panel_luts") || name == QLatin1String("panel_lightbox"))
        return {};
    return makeIcon(name, QColor());
}

QIcon icon(const QString& name, const QColor& color)
{
    return makeIcon(name, color);
}

bool hasKinoklipIcon(const QString& name)
{
    return !name.isEmpty() && QFile::exists(kinoklipPath(name));
}

bool hasIcon(const QString& name)
{
    return !name.isEmpty() && (QFile::exists(iconPath(name)) || QFile::exists(kinoklipPath(name)));
}

QStringList iconNames()
{
    QStringList names;
    for (const ThemeIcon& entry : kThemeIcons)
        names.append(QLatin1String(entry.ours));
    return names;
}

} // namespace kk
