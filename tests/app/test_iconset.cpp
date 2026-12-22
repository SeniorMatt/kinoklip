// SPDX-License-Identifier: GPL-3.0-or-later
// The Kinoklip icon set (resources/icons/kinoklip/) is used while the Kinoklip style is active;
// every other style keeps the older icons. The current page shows its multicoloured variant.
#include "ui/common/Icons.h"
#include "ui/common/Resources.h"
#include "ui/common/StyleTokens.h"

#include <QApplication>
#include <QDirIterator>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QSvgRenderer>
#include <QTest>

using namespace kk;

namespace {

QImage render(const QString& path, int size, const QColor* tint)
{
    QImage image(size, size, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QSvgRenderer renderer(path);
    QPainter p(&image);
    renderer.render(&p, QRectF(0, 0, size, size));
    if (tint) {
        p.setCompositionMode(QPainter::CompositionMode_SourceIn);
        p.fillRect(image.rect(), *tint);
    }
    return image;
}

void setKinoklip(bool on)
{
    qApp->setProperty("kkKinoklipStyle", on);
}

} // namespace

class IconSetTest : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { initResources(); }
    void cleanup() { setKinoklip(false); }

    void everyKinoklipFileLoads()
    {
        QDirIterator it(QStringLiteral(":/icons/kinoklip"), {QStringLiteral("*.svg")});
        int count = 0;
        while (it.hasNext()) {
            QSvgRenderer r(it.next());
            QVERIFY2(r.isValid(), qPrintable(it.filePath()));
            ++count;
        }
        QVERIFY(count > 40);
        for (const char* page : {"page_media", "page_cut", "page_edit", "page_compositing",
                 "page_color", "page_audio", "page_deliver", "project_home", "project_settings"}) {
            QVERIFY2(hasKinoklipIcon(QLatin1String(page)), page);
            QVERIFY(QFile::exists(QStringLiteral(":/icons/kinoklip/%1-active.svg").arg(page)));
        }
    }

    void kinoklipStyleUsesTheNewSet()
    {
        const QColor tint = QGuiApplication::palette().color(QPalette::WindowText);
        const QSize size(32, 32);
        // "blade" has no theme icon: the old set is :/icons/blade.svg.
        setKinoklip(false);
        QVERIFY(!style::kinoklipActive());
        const QImage old = icon(QStringLiteral("blade")).pixmap(size).toImage();
        setKinoklip(true);
        QVERIFY(style::kinoklipActive());
        const QImage fresh = icon(QStringLiteral("blade")).pixmap(size).toImage();
        QVERIFY(old != fresh);
        QCOMPARE(fresh.convertToFormat(QImage::Format_ARGB32_Premultiplied),
            render(QStringLiteral(":/icons/kinoklip/blade.svg"), 32, &tint));
        QCOMPARE(old.convertToFormat(QImage::Format_ARGB32_Premultiplied),
            render(QStringLiteral(":/icons/blade.svg"), 32, &tint));
    }

    void everyPanelTabHasAKinoklipIconThatBreezeDoesNotShow()
    {
        const QStringList names = {"panel_media_pool", "panel_effects", "panel_edit_index",
            "panel_keyframes", "panel_inspector", "panel_metadata", "panel_mixer", "panel_gallery",
            "panel_luts", "panel_clips", "panel_timeline", "panel_nodes", "panel_spline",
            "panel_lightbox", "panel_scopes", "panel_transcript"};
        for (const QString& name : names) {
            QVERIFY2(hasKinoklipIcon(name), qPrintable(name));
            style::setResolveLookOverride(1);
            const QIcon ic = icon(name);
            for (qreal dpr : {1.0, 2.0}) {
                QPixmap pm = ic.pixmap(QSize(18, 18), dpr);
                QCOMPARE(pm.size(), QSize(int(18 * dpr), int(18 * dpr)));
                QVERIFY2(!pm.isNull(), qPrintable(name));
            }
            setKinoklip(true);
            const QImage fresh = ic.pixmap(QSize(32, 32)).toImage();
            const QColor tint = QGuiApplication::palette().color(QPalette::WindowText);
            QCOMPARE(fresh.convertToFormat(QImage::Format_ARGB32_Premultiplied),
                render(QStringLiteral(":/icons/kinoklip/%1.svg").arg(name), 32, &tint));
            // Disabled is faded, hovered keeps the text colour.
            QVERIFY(ic.pixmap(QSize(32, 32), QIcon::Disabled).toImage() != fresh);
            // Resolve look off: the older icon (or a theme icon), never the Kinoklip drawing.
            style::setResolveLookOverride(0);
            setKinoklip(false);
            const QIcon older = icon(name);
            QVERIFY2(older.isNull() || older.pixmap(QSize(32, 32)).toImage() != fresh,
                qPrintable(name));
        }
        style::setResolveLookOverride(-1);
    }

    void oneIconObjectFollowsTheStyle()
    {
        // The set is chosen at paint time: an icon made under one style follows a switch.
        setKinoklip(false);
        const QIcon ic = icon(QStringLiteral("blade"));
        const QImage before = ic.pixmap(QSize(32, 32)).toImage();
        setKinoklip(true);
        QVERIFY(ic.pixmap(QSize(32, 32)).toImage() != before);
        setKinoklip(false);
        QCOMPARE(ic.pixmap(QSize(32, 32)).toImage(), before);
    }

    void checkedPageShowsTheColouredVariant()
    {
        setKinoklip(true);
        const QIcon ic = icon(QStringLiteral("page_color"));
        const QImage off = ic.pixmap(QSize(32, 32), QIcon::Normal, QIcon::Off).toImage();
        const QImage on = ic.pixmap(QSize(32, 32), QIcon::Normal, QIcon::On).toImage();
        auto colourful = [](const QImage& img) {
            for (int y = 0; y < img.height(); ++y) {
                for (int x = 0; x < img.width(); ++x) {
                    const QColor c = img.pixelColor(x, y);
                    if (c.alpha() > 200 && qAbs(c.red() - c.blue()) > 60)
                        return true;
                }
            }
            return false;
        };
        QVERIFY(!colourful(off)); // tinted in one colour
        QVERIFY(colourful(on));
        setKinoklip(false);
        QVERIFY(!colourful(ic.pixmap(QSize(32, 32), QIcon::Normal, QIcon::On).toImage()));
    }
};

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    IconSetTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_iconset.moc"
