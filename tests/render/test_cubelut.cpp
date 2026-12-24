// SPDX-License-Identifier: GPL-3.0-or-later
// .cube files as cameras and grading tools write them (Discord report on 1.16.1: a DJI camera LUT
// did nothing when applied as 3D LUT or on the Color page): byte order marks, CRLF and CR line
// ends, comments after the numbers, TITLE, DOMAIN_MIN / DOMAIN_MAX, 65 point tables, and a 1D
// shaper in front of a 3D table. The table must read, evaluate, and change a picture.
#include "core/FilmLooks.h"
#include "core/Grade.h"
#include "core/LutPaths.h"
#include "render/ReferenceMatch.h"
#include "render/CubeLut.h"
#include "render/GradeEval.h"
#include "ui/common/InputLutMenu.h"

#include <QFile>
#include <QImage>
#include <QJsonObject>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>

using namespace kk;
using namespace kk::render;

namespace {

/// A 3D look: red and blue swapped, green lifted (so every channel of the answer differs).
QByteArray body3d(int n, const char* eol = "\n", const char* comment = "", char format = 'f',
    const char* sep = " ")
{
    QByteArray text;
    for (int b = 0; b < n; ++b)
        for (int g = 0; g < n; ++g)
            for (int r = 0; r < n; ++r) {
                const double R = double(r) / (n - 1), G = double(g) / (n - 1), B = double(b) / (n - 1);
                text += QByteArray::number(B, format, 6) + sep + QByteArray::number(std::pow(G, 0.7), format, 6)
                    + sep + QByteArray::number(R, format, 6) + comment + eol;
            }
    return text;
}

QString writeFile(const QTemporaryDir& dir, const QString& name, const QByteArray& data)
{
    const QString path = dir.filePath(name);
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return {};
    f.write(data);
    return path;
}

} // namespace

class TestCubeLut : public QObject
{
    Q_OBJECT

    /// Largest difference between neighbouring points of a @p n point table.
    static float largestStep(const QVector<float>& data, int n)
    {
        float worst = 0;
        for (int i = 0; i < n * n * n; ++i) {
            const int at[3] = {i % n, i / n % n, i / n / n};
            const int stride[3] = {1, n, n * n};
            for (int axis = 0; axis < 3; ++axis) {
                if (at[axis] == n - 1)
                    continue;
                for (int c = 0; c < 3; ++c)
                    worst = std::max(
                        worst, std::abs(data[(i + stride[axis]) * 3 + c] - data[i * 3 + c]));
            }
        }
        return worst;
    }

    /// The look read from @p text must swap red and blue at (0.8, 0.5, 0.2).
    void expectLook(const QByteArray& text, const char* what)
    {
        CubeLut lut;
        QString error;
        QVERIFY2(lut.parse(text, &error), qPrintable(QStringLiteral("%1: %2").arg(QLatin1String(what), error)));
        QVERIFY2(lut.is3d(), what);
        float rgb[3] = {0.8f, 0.5f, 0.2f};
        lut.applyTetrahedral(rgb);
        QVERIFY2(std::abs(rgb[0] - 0.2f) < 0.02f, what);
        QVERIFY2(std::abs(rgb[1] - std::pow(0.5f, 0.7f)) < 0.03f, what);
        QVERIFY2(std::abs(rgb[2] - 0.8f) < 0.02f, what);
    }

private slots:
    void plainFile()
    {
        expectLook("TITLE \"DJI D-Log M to Rec.709\"\nLUT_3D_SIZE 17\nDOMAIN_MIN 0.0 0.0 0.0\n"
                   "DOMAIN_MAX 1.0 1.0 1.0\n"
                + body3d(17),
            "plain");
        CubeLut lut;
        QVERIFY(lut.parse("TITLE \"x y\"\nLUT_3D_SIZE 2\n" + body3d(2), nullptr));
        QCOMPARE(lut.title(), QStringLiteral("x y"));
    }

    void windowsLineEnds()
    {
        expectLook("# made on Windows\r\nTITLE \"look\"\r\nLUT_3D_SIZE 17\r\nDOMAIN_MIN 0 0 0\r\n"
                   "DOMAIN_MAX 1 1 1\r\n"
                + body3d(17, "\r\n"),
            "CRLF");
        expectLook("TITLE look\rLUT_3D_SIZE 17\r" + body3d(17, "\r"), "CR only");
    }

    void byteOrderMarks()
    {
        const QByteArray text = "TITLE \"look\"\nLUT_3D_SIZE 17\n" + body3d(17);
        expectLook("\xEF\xBB\xBF" + text, "UTF-8 BOM");
        // UTF-16 with a BOM (some Windows tools)
        QByteArray wide("\xFF\xFE", 2);
        for (const char c : text) {
            wide.append(c);
            wide.append('\0');
        }
        expectLook(wide, "UTF-16 LE");
    }

    void commentsAndKeywords()
    {
        expectLook("# DJI Osmo Pocket 4P\n# D-Log M to Rec.709\nTITLE \"look\" # name\nLUT_3D_SIZE 17 # points\n"
                   "LUT_3D_INPUT_RANGE 0.0 1.0\nLUT_IN_VIDEO_RANGE\n\n"
                + body3d(17, "\n", "   # row comment"),
            "comments");
        expectLook("lut_3d_size 17\n" + body3d(17), "lower case keyword");
        expectLook("LUT_3D_SIZE\t17\n" + body3d(17), "tab");
    }

    void table65AndDomain()
    {
        expectLook("LUT_3D_SIZE 65\n" + body3d(65), "65 points");
        // A table over another domain: DOMAIN 0..2 maps the input 1.6 / 1.0 / 0.4 to the look.
        QByteArray text = "LUT_3D_SIZE 17\nDOMAIN_MIN 0 0 0\nDOMAIN_MAX 2 2 2\n" + body3d(17);
        CubeLut lut;
        QString error;
        QVERIFY2(lut.parse(text, &error), qPrintable(error));
        float rgb[3] = {1.6f, 1.0f, 0.4f};
        lut.applyTetrahedral(rgb);
        QVERIFY(std::abs(rgb[0] - 0.2f) < 0.02f && std::abs(rgb[2] - 0.8f) < 0.02f);
        // One number for the domain of all channels.
        QVERIFY(lut.parse("LUT_3D_SIZE 2\nDOMAIN_MIN 0\nDOMAIN_MAX 1\n" + body3d(2), &error));
    }

    void moreCameraVariants()
    {
        // Scientific notation, tabs and padding spaces, signs, a TITLE without quotes or with other
        // letters, trailing blanks, a Ctrl-Z or NUL padding at the end (issue 61).
        expectLook("LUT_3D_SIZE 17\n" + body3d(17, "\n", "", 'e'), "scientific e");
        expectLook("LUT_3D_SIZE 17\n" + body3d(17, "\n", "", 'E'), "scientific E");
        expectLook("LUT_3D_SIZE 17\n" + body3d(17, "\n", "", 'f', "\t"), "tab separated rows");
        expectLook("  LUT_3D_SIZE   17  \n\n \t \n" + body3d(17, "  \n", "", 'f', "    "), "padding");
        expectLook("TITLE DJI \xD0\x9E\xD1\x81\xD0\xBC\xD0\xBE: D-Log M\nLUT_3D_SIZE 17\n" + body3d(17), "title");
        expectLook("LUT_3D_SIZE 33\n" + body3d(33), "33 points");
        expectLook("LUT_3D_SIZE 17\n" + body3d(17) + "\x1a", "Ctrl-Z at the end");
        expectLook("LUT_3D_SIZE 17\n" + body3d(17) + QByteArray(4, '\0'), "NUL padding");
        expectLook("LUT_3D_SIZE 17\n" + body3d(17).chopped(1), "no line end after the last row");
        CubeLut lut;
        QString error;
        // A table whose domain is not 0..1 (log camera files; negative start, per channel).
        QVERIFY2(lut.parse("LUT_3D_SIZE 17\nDOMAIN_MIN -0.5 0 0\nDOMAIN_MAX 1.5 2 4\n" + body3d(17), &error),
            qPrintable(error));
        QCOMPARE(lut.domainMin()[0], -0.5f);
        QCOMPARE(lut.domainMax()[2], 4.0f);
        float rgb[3] = {0.5f, 1.0f, 3.2f}; // (0.5, 0.5, 0.8) of the domain
        lut.applyTetrahedral(rgb);
        QVERIFY(std::abs(rgb[0] - 0.8f) < 0.03f && std::abs(rgb[2] - 0.5f) < 0.03f);
        // The Adobe spelling of the domain.
        QVERIFY2(lut.parse("LUT_3D_SIZE 17\nLUT_3D_INPUT_RANGE 0.0 2.0\n" + body3d(17), &error), qPrintable(error));
        QCOMPARE(lut.domainMax()[1], 2.0f);
        QVERIFY(!lut.parse("LUT_3D_SIZE 2\nLUT_3D_INPUT_RANGE 0.0\n" + body3d(2), &error));
    }

    void oneDimensionalAndBoth()
    {
        QByteArray one = "LUT_1D_SIZE 4\n0 0 0\n0.2 0.2 0.2\n0.6 0.6 0.6\n1 1 1\n";
        CubeLut lut;
        QString error;
        QVERIFY2(lut.parse(one, &error), qPrintable(error));
        QVERIFY(!lut.is3d());
        float rgb[3] = {0.5f, 0.5f, 0.5f};
        lut.apply(rgb);
        QVERIFY(std::abs(rgb[0] - 0.4f) < 0.01f);
        // A 1D shaper (here: squares the input) in front of a 3D table that swaps red and blue.
        QByteArray both = "LUT_1D_SIZE 5\nLUT_3D_SIZE 17\n";
        for (int i = 0; i < 5; ++i) {
            const double v = double(i) / 4;
            const QByteArray s = QByteArray::number(v * v, 'f', 6);
            both += s + ' ' + s + ' ' + s + '\n';
        }
        both += body3d(17);
        QVERIFY2(lut.parse(both, &error), qPrintable(error));
        QVERIFY(lut.is3d());
        float c[3] = {0.8f, 0.8f, 0.4f};
        lut.applyTetrahedral(c);
        // shaped input (0.64, 0.64, 0.16) through the swap: red <- blue, blue <- red
        QVERIFY2(std::abs(c[0] - 0.16f) < 0.03f, qPrintable(QString::number(c[0])));
        QVERIFY2(std::abs(c[2] - 0.64f) < 0.03f, qPrintable(QString::number(c[2])));
    }

    void brokenFilesAreRefusedWithAReason()
    {
        CubeLut lut;
        QString error;
        QVERIFY(!lut.parse("LUT_3D_SIZE 2\n0 0 0\n", &error));
        QVERIFY(error.contains(QStringLiteral("rows")));
        QVERIFY(!lut.parse("0 0 0\n", &error));
        QVERIFY(!lut.parse("LUT_3D_SIZE 2\n" + body3d(2) + "0 0 0\n", &error));
        QVERIFY(!lut.parse("LUT_3D_SIZE 2\nabc def ghi\n", &error));
        QVERIFY(!lut.parse("", &error));
    }

    void anUnreadableLutIsReportedNotSkippedSilently()
    {
        // The menus ask inputlut::check() before they apply a LUT (with a null parent it only answers).
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString good = writeFile(dir, QStringLiteral("good.cube"), "LUT_3D_SIZE 2\n" + body3d(2));
        const QString broken = writeFile(dir, QStringLiteral("broken.cube"), "LUT_3D_SIZE 3\n0 0 0\n");
        QVERIFY(inputlut::check(QString(), nullptr));
        QVERIFY(inputlut::check(good, nullptr));
        QVERIFY(!inputlut::check(broken, nullptr));
        QVERIFY(!inputlut::check(dir.filePath(QStringLiteral("missing.cube")), nullptr));
    }

    void everyVariantChangesAPicture()
    {
        // The whole way a file takes: loadCubeLut() of a file, a Color node LUT and the input LUT
        // of a clip, on the pixels (the GPU twin is in test_graderender).
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray text = "TITLE \"look\"\nLUT_3D_SIZE 17\nDOMAIN_MIN 0.0 0.0 0.0\nDOMAIN_MAX 1.0 1.0 1.0\n" + body3d(17);
        const QHash<QString, QByteArray> files {{"plain.cube", text},
            {"bom.cube", "\xEF\xBB\xBF" + text}, {"crlf.cube", QByteArray(text).replace("\n", "\r\n")},
            {"scientific.cube", "LUT_3D_SIZE 17\n" + body3d(17, "\n", "", 'e')},
            {"tabs.cube", "LUT_3D_SIZE 17\n" + body3d(17, "\n", "", 'f', "\t")},
            {"size33.cube", "LUT_3D_SIZE 33\n" + body3d(33)},
            {"padded.cube", text + QByteArray(2, '\0')}};
        for (auto it = files.cbegin(); it != files.cend(); ++it) {
            const QString path = writeFile(dir, it.key(), it.value());
            QString error;
            QVERIFY2(loadCubeLut(path, &error), qPrintable(it.key() + ": " + error));
            QImage image(8, 8, QImage::Format_ARGB32_Premultiplied);
            image.fill(QColor(204, 128, 51)); // the colour of the look test above
            ClipAttributes attributes;
            attributes.inputLut = path;
            QImage viaInput = image;
            applyInputLut(attributes, viaInput);
            QVERIFY2(viaInput.pixelColor(3, 3).red() < 90, qPrintable(it.key() + " input LUT"));
            QVERIFY2(viaInput.pixelColor(3, 3).blue() > 180, qPrintable(it.key() + " input LUT"));
            ClipGrade grade;
            const quint64 node = gradeops::initialize(grade);
            grade.node(node)->lutPath = path;
            QImage viaNode = image;
            applyGrade(grade, 0, viaNode);
            QVERIFY2(viaNode.pixelColor(3, 3).red() < 90, qPrintable(it.key() + " node LUT"));
        }
    }

    // ---- Film looks (core/FilmLooks.h) ----

    /// Every look builds, stays in range, is smooth (no step between neighbouring points above a
    /// limit) and the black and white ones are grey.
    void filmLooks()
    {
        const QStringList ids = filmlooks::ids();
        QVERIFY(ids.size() >= 12 && ids.size() <= 20);
        QSet<QString> names;
        for (const QString& id : ids) {
            names.insert(filmlooks::name(id));
            const auto lut = loadCubeLut(filmlooks::path(id));
            QVERIFY2(lut && lut->is3d(), qPrintable(id));
            QCOMPARE(lut->size(), filmlooks::kSize);
            QCOMPARE(filmlooks::idOfPath(filmlooks::path(id)), id);
            QCOMPARE(filmlooks::lutName(filmlooks::path(id)), filmlooks::name(id));
            const float step = largestStep(lut->data(), filmlooks::kSize);
            QVERIFY2(step < 0.2f, qPrintable(QStringLiteral("%1: %2").arg(id).arg(step)));
            for (const float v : lut->data())
                QVERIFY(v >= 0.0f && v <= 1.0f);
            float rgb[3] = {0.8f, 0.4f, 0.2f};
            lut->apply(rgb);
            QVERIFY2(std::abs(rgb[0] - 0.8f) + std::abs(rgb[1] - 0.4f) + std::abs(rgb[2] - 0.2f)
                    > 0.02f,
                qPrintable(id));
            if (id.endsWith(QStringLiteral("-mono"))) {
                QVERIFY(std::abs(rgb[0] - rgb[1]) < 0.04f && std::abs(rgb[1] - rgb[2]) < 0.04f);
            }
        }
        QCOMPARE(names.size(), ids.size());
        QString error;
        QVERIFY(!loadCubeLut(filmlooks::path(QStringLiteral("no-such-look")), &error));
        QVERIFY(!error.isEmpty());
    }

    /// Node Mix 0 leaves the picture bit for bit; the look's path survives saving a project.
    void filmLookOnANode()
    {
        QImage image(64, 16, QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                image.setPixelColor(x, y, QColor(x * 4, y * 16, 255 - x * 4));
        ClipGrade grade;
        const quint64 node = gradeops::initialize(grade);
        grade.node(node)->lutPath = filmlooks::path(QStringLiteral("teal-amber"));
        grade.node(node)->params.setBase(gradekeys::Mix, 0.0);
        QImage none = image;
        applyGrade(grade, 0, none);
        QCOMPARE(none, image);
        grade.node(node)->params.setBase(gradekeys::Mix, 1.0);
        QImage full = image;
        applyGrade(grade, 0, full);
        QVERIFY(full != image);

        const QJsonObject project {{QStringLiteral("lut"), grade.node(node)->lutPath}};
        const QDir dir(QDir::tempPath());
        const QJsonObject saved = lutpaths::addRelative(project, dir);
        QVERIFY(!saved.contains(QStringLiteral("lutRelative")));
        QCOMPARE(lutpaths::resolve(saved, dir).value(QStringLiteral("lut")).toString(),
            grade.node(node)->lutPath);
    }

    // ---- Match Reference (render/ReferenceMatch.h) ----

    void referenceMatch()
    {
        std::vector<colormatch::Rgb> source, reference;
        for (int i = 0; i < 4000; ++i) {
            const float a = float(i % 41) / 40, b = float(i % 17) / 16, c = float(i % 29) / 28;
            source.push_back({0.2f + 0.5f * a, 0.2f + 0.5f * b, 0.2f + 0.5f * c});
            // Warmer, brighter, flatter.
            reference.push_back({0.42f + 0.45f * a, 0.33f + 0.4f * b, 0.2f + 0.35f * c});
        }
        const QVector<float> table = refmatch::build(source, reference);
        QCOMPARE(table.size(), qsizetype(refmatch::kSize) * refmatch::kSize * refmatch::kSize * 3);
        const float step = largestStep(table, refmatch::kSize);
        QVERIFY2(step < 0.2f, qPrintable(QString::number(step)));
        CubeLut lut;
        lut.set3d(refmatch::kSize, table, QStringLiteral("t"));
        const auto mean = [](const std::vector<colormatch::Rgb>& s) {
            colormatch::Rgb m {0, 0, 0};
            for (const auto& v : s) {
                const colormatch::Rgb lab = refmatch::oklab(v);
                for (size_t c = 0; c < 3; ++c)
                    m[c] += lab[c] / float(s.size());
            }
            return m;
        };
        const auto distance = [](const colormatch::Rgb& a, const colormatch::Rgb& b) {
            return std::hypot(std::hypot(a[0] - b[0], a[1] - b[1]), a[2] - b[2]);
        };
        std::vector<colormatch::Rgb> moved = source;
        for (auto& v : moved)
            lut.apply(v.data());
        const float before = distance(mean(source), mean(reference));
        const float after = distance(mean(moved), mean(reference));
        qInfo("mean distance %.4f -> %.4f", double(before), double(after));
        QVERIFY(after < 0.3f * before);

        // A picture matched to itself stays as it is.
        const QVector<float> same = refmatch::build(source, source);
        CubeLut identity;
        identity.set3d(refmatch::kSize, same, QString());
        for (const auto& v : {source[3], source[500], source[1234]}) {
            float rgb[3] = {v[0], v[1], v[2]};
            identity.apply(rgb);
            for (int c = 0; c < 3; ++c)
                QVERIFY(std::abs(rgb[c] - v[size_t(c)]) < 0.02f);
        }

        // The written file reads back; at strength 0 it is the identity.
        QString error;
        CubeLut read;
        QVERIFY2(read.parse(refmatch::toCube(table, 1.0, QStringLiteral("a \"b\"")), &error),
            qPrintable(error));
        for (qsizetype i = 0; i < table.size(); ++i)
            QVERIFY(std::abs(read.data()[i] - table[i]) < 2e-6f);
        QVERIFY(read.parse(refmatch::toCube(table, 0.0, QString()), &error));
        float rgb[3] = {0.25f, 0.5f, 0.75f};
        read.apply(rgb);
        QVERIFY(std::abs(rgb[0] - 0.25f) < 1e-5f && std::abs(rgb[2] - 0.75f) < 1e-5f);

        QVERIFY(refmatch::build(source, {}).isEmpty());
    }
};

QTEST_MAIN(TestCubeLut)
#include "test_cubelut.moc"
