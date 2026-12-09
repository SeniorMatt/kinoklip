// SPDX-License-Identifier: GPL-3.0-or-later
// SVG files as resolution-independent stills (roadmap: SVG import in the Media Pool): drawn large
// enough to stay sharp full-frame, same size in the header, and through the shared still cache.
#include "media/ImageLoader.h"

#include <QFile>
#include <QTemporaryDir>
#include <QTest>

using namespace kk::media;

namespace {

QString writeFile(QTemporaryDir& dir, const QString& name, const QByteArray& data)
{
    const QString path = dir.filePath(name);
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return {};
    f.write(data);
    return path;
}

} // namespace

class TestSvgImport : public QObject
{
    Q_OBJECT
private slots:
    void smallVectorIsDrawnLargeAndSharp()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // 100 x 50: the left half red, the right half empty.
        const QString path = writeFile(dir, QStringLiteral("logo.svg"),
            "<svg xmlns='http://www.w3.org/2000/svg' width='100' height='50'>"
            "<rect x='0' y='0' width='50' height='50' fill='#ff0000'/></svg>");
        QVERIFY(!path.isEmpty());
        QVERIFY(ImageLoader::handlesExtension(path));
        const ImageHeader header = ImageLoader::readHeader(path);
        QVERIFY(header.valid);
        QCOMPARE(header.size, QSize(3840, 1920));
        QVERIFY(header.hasAlpha);
        const LoadedImage loaded = ImageLoader::load(path);
        QVERIFY2(!loaded.image.isNull(), qPrintable(loaded.error));
        QCOMPARE(loaded.image.size(), header.size);
        QCOMPARE(loaded.image.format(), QImage::Format_ARGB32_Premultiplied);
        // Sharp edge: solid red up to the middle, nothing after it (a 100 px raster scaled up would
        // blend over dozens of pixels).
        QCOMPARE(qRed(loaded.image.pixel(1900, 900)), 255);
        QCOMPARE(qAlpha(loaded.image.pixel(1900, 900)), 255);
        QCOMPARE(qAlpha(loaded.image.pixel(1950, 900)), 0);
        // The cache serves it again.
        ImageLoader::clearCache();
        const LoadedImage first = ImageLoader::loadCached(path);
        const LoadedImage second = ImageLoader::loadCached(path);
        QCOMPARE(first.image.cacheKey(), second.image.cacheKey());
    }

    void viewBoxOnlyAndOversizedFiles()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString box = writeFile(dir, QStringLiteral("box.svg"),
            "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 200 100'>"
            "<circle cx='100' cy='50' r='40' fill='blue'/></svg>");
        const ImageHeader h = ImageLoader::readHeader(box);
        QVERIFY(h.valid);
        QCOMPARE(h.size.width(), 3840); // the aspect of the viewBox is kept
        QCOMPARE(h.size.height(), 1920);
        // Bigger than the cap: drawn smaller, same aspect.
        const QString huge = writeFile(dir, QStringLiteral("huge.svg"),
            "<svg xmlns='http://www.w3.org/2000/svg' width='16000' height='8000'>"
            "<rect width='16000' height='8000' fill='green'/></svg>");
        QCOMPARE(ImageLoader::readHeader(huge).size, QSize(8192, 4096));
        // Already large enough: kept as it is.
        const QString big = writeFile(dir, QStringLiteral("big.svg"),
            "<svg xmlns='http://www.w3.org/2000/svg' width='5000' height='2000'>"
            "<rect width='5000' height='2000' fill='green'/></svg>");
        QCOMPARE(ImageLoader::readHeader(big).size, QSize(5000, 2000));
    }

    void brokenSvgIsRefused()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = writeFile(dir, QStringLiteral("broken.svg"), "<svg><not closed");
        QVERIFY(ImageLoader::load(path).image.isNull());
    }
};

QTEST_MAIN(TestSvgImport)
#include "test_svgimport.moc"
