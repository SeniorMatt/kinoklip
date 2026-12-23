// SPDX-License-Identifier: GPL-3.0-or-later
// test_fontpacking — the fonts of a single-file project (spec 360): Save copies the files of the
// used families in and follows a changed font, a computer without the font gets it from the
// project, another project saved there takes it along, Unpack and Compact keep it, and a font whose
// licence forbids storing it is left out and named.
#include "core/Project.h"
#include "pack/EmbeddedMedia.h"
#include "pack/FontFiles.h"
#include "pack/ProjectPackage.h"
#include "render/FontReload.h"
#include "render/ProjectFonts.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>

using namespace kk;
using namespace kk::pack;

namespace {

QByteArray utf16(const QByteArray& ascii)
{
    QByteArray out;
    for (const char c : ascii)
        out.append('\0').append(c);
    return out;
}

/// Open Sans under another family name of the same length, so no computer has it installed.
bool makeFont(const char* file, const QByteArray& family, const QString& target, bool restricted = false)
{
    QFile in(QStringLiteral(KK_TEST_DATA_DIR "/../../resources/fonts/") + QLatin1String(file));
    if (family.size() != 9 || !in.open(QIODevice::ReadOnly))
        return false;
    QByteArray bytes = in.readAll();
    bytes.replace(utf16("Open Sans"), utf16(family));
    bytes.replace("Open Sans", family);
    if (restricted) {
        const int tables = qFromBigEndian<quint16>(bytes.constData() + 4);
        for (int i = 0; i < tables; ++i) {
            const int record = 12 + i * 16;
            if (bytes.mid(record, 4) == "OS/2")
                qToBigEndian<quint16>(2, bytes.data() + qFromBigEndian<quint32>(bytes.constData() + record + 8) + 8);
        }
    }
    QDir().mkpath(QFileInfo(target).absolutePath());
    QFile out(target);
    return out.open(QIODevice::WriteOnly) && out.write(bytes) == bytes.size();
}

QByteArray document(const QStringList& families)
{
    QJsonArray clips;
    for (const QString& family : families)
        clips.append(QJsonObject {{QStringLiteral("params"),
            QJsonObject {{QStringLiteral("statics"),
                QJsonObject {{QStringLiteral("text"), QStringLiteral("Hello")},
                    {QStringLiteral("font"), family}}}}}});
    return QJsonDocument(QJsonObject {{QStringLiteral("mediaPool"),
                                          QJsonObject {{QStringLiteral("items"), QJsonArray {}}}},
                             {QStringLiteral("clips"), clips}})
        .toJson();
}

QJsonArray fontsOf(const QByteArray& json)
{
    return QJsonDocument::fromJson(json).object().value(QStringLiteral("fonts")).toArray();
}

QStringList filesOf(const QJsonArray& fonts, const char* family)
{
    QStringList names;
    for (const QJsonValue& v : fonts) {
        if (v.toObject().value(QStringLiteral("family")).toString() == QLatin1String(family))
            names.append(QFileInfo(v.toObject().value(QStringLiteral("path")).toString()).fileName());
    }
    names.sort();
    return names;
}

} // namespace

class TestFontPacking : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    QString path(const QString& name) const { return m_dir.filePath(name); }
    static void useFolder(const QString& folder) { qputenv("KK_FONT_DIRS", folder.toLocal8Bit()); }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        QVERIFY(makeFont("OpenSans-Regular.ttf", "Kino Test", path("fonts/a/KinoTest-Regular.ttf")));
        QVERIFY(makeFont("OpenSans-Bold.ttf", "Kino Test", path("fonts/a/KinoTest-Bold.ttf")));
        QVERIFY(makeFont("OpenSans-Italic.ttf", "Kino Test", path("fonts/a/KinoTest-Italic.ttf")));
        QVERIFY(makeFont("OpenSans-Medium.ttf", "Kino Test", path("fonts/a/KinoTest-Medium.ttf")));
        QVERIFY(makeFont("OpenSans-Regular.ttf", "Kino More", path("fonts/b/KinoMore.ttf")));
        QVERIFY(makeFont("OpenSans-Regular.ttf", "Kino Lock", path("fonts/b/KinoLock.ttf"), true));
        QDir().mkpath(path("empty"));
        useFolder(path("fonts"));
    }
    void cleanup() { useFolder(path("fonts")); }

    void findsTheFacesOfAFamily()
    {
        const fontfiles::Found found = fontfiles::find(QStringLiteral("kino test"));
        QStringList names;
        for (const QString& f : found.files)
            names.append(QFileInfo(f).fileName());
        names.sort();
        QCOMPARE(names,
            (QStringList {"KinoTest-Bold.ttf", "KinoTest-Italic.ttf", "KinoTest-Regular.ttf"}));
        QVERIFY(!found.restricted);
        const fontfiles::Found locked = fontfiles::find(QStringLiteral("Kino Lock"));
        QVERIFY(locked.files.isEmpty() && locked.restricted);
        QVERIFY(fontfiles::find(QStringLiteral("No Such Font")).files.isEmpty());
        // Broken files are no fonts.
        QFile broken(path("fonts/b/broken.ttf"));
        QVERIFY(broken.open(QIODevice::WriteOnly));
        broken.write("ttcf\0\1\0\0\xff\xff\xff\xff", 12);
        broken.close();
        QVERIFY(fontfiles::readFaces(broken.fileName()).isEmpty());
    }

    void saveFollowsTheUsedFonts()
    {
        const QString container = path("follow.kinoklip");
        QString error;
        auto package = ProjectPackage::create(container, &error);
        QVERIFY2(package, qPrintable(error));
        QVERIFY(package->saveDocument(document({"Kino Test", "Kino Lock"}), &error));
        QCOMPARE(package->restrictedFonts(), QStringList {"Kino Lock"});
        const QJsonArray stored = fontsOf(package->storedDocument());
        QCOMPARE(stored.size(), 3);
        for (const QJsonValue& v : stored) {
            QVERIFY(package->container().find(v.toObject().value("embedded").toString()));
            QVERIFY(!v.toObject().value("path").toString().contains(m_dir.path()));
        }
        QVERIFY(package->unusedMedia().isEmpty());
        // The same again adds nothing.
        const qsizetype entries = package->container().entries().size();
        QVERIFY(package->saveDocument(document({"Kino Test"}), &error));
        QCOMPARE(package->container().entries().size(), entries);
        // Another font: it is stored, the old one is no longer listed.
        QVERIFY(package->saveDocument(document({"Kino More"}), &error));
        const QJsonArray changed = fontsOf(package->storedDocument());
        QCOMPARE(filesOf(changed, "Kino More"), QStringList {"KinoMore.ttf"});
        QCOMPARE(filesOf(changed, "Kino Test"), QStringList());
        QCOMPARE(package->unusedMedia().size(), 3);
        // And back, without a second copy.
        QVERIFY(package->saveDocument(document({"Kino Test"}), &error));
        QCOMPARE(package->container().entries().size(), entries + 1);
        package.reset();
        QCOMPARE(compactProject(container).status, Status::Ok);
        package = ProjectPackage::open(container, false, &error);
        QVERIFY(package);
        QCOMPARE(filesOf(fontsOf(package->document()), "Kino Test").size(), 3);
        QVERIFY(package->unusedMedia().isEmpty());
        QVERIFY(verifyContainer(container, true).ok);
    }

    void aComputerWithoutTheFontGetsIt()
    {
        QVERIFY(!QFontDatabase::families().contains(QStringLiteral("Kino Test")));
        const QString container = path("travel.kinoklip");
        QString error;
        auto package = ProjectPackage::create(container, &error);
        QVERIFY(package);
        QVERIFY(package->saveDocument(document({"Kino Test", "Sans Serif"}), &error));
        useFolder(path("empty")); // the other computer
        const int generation = render::fonts::fontGeneration();
        const QJsonArray records = fontsOf(package->document());
        QVERIFY(render::fonts::useProjectFonts(records, container));
        QVERIFY(QFontDatabase::families().contains(QStringLiteral("Kino Test")));
        QVERIFY(QFontDatabase::styles(QStringLiteral("Kino Test")).size() >= 3);
        QVERIFY(render::fonts::fontGeneration() > generation);
        QVERIFY(!render::fonts::useProjectFonts(records, container)); // nothing new
        // A clip of it in another project: that one stores the font as well.
        auto other = ProjectPackage::create(path("other.kinoklip"), &error);
        QVERIFY(other);
        QVERIFY(other->saveDocument(document({"Kino Test"}), &error));
        QCOMPARE(filesOf(fontsOf(other->storedDocument()), "Kino Test").size(), 3);
        // Saved there again, the project keeps its fonts.
        QVERIFY(package->saveDocument(package->document(), &error));
        QCOMPARE(filesOf(fontsOf(package->storedDocument()), "Kino Test").size(), 3);
    }

    void genericNamesMeanTheProjectsFont()
    {
        const QJsonArray records {QJsonObject {{QStringLiteral("family"), QStringLiteral("Sans Serif")},
            {QStringLiteral("as"), QStringLiteral("Kino More")},
            {QStringLiteral("path"), path("fonts/b/KinoMore.ttf")}}};
        QCOMPARE(render::fonts::projectFamily(QStringLiteral("Sans Serif")), QStringLiteral("Sans Serif"));
        QVERIFY(render::fonts::useProjectFonts(records, path("x.kinoklip")));
        QCOMPARE(render::fonts::projectFamily(QStringLiteral("Sans Serif")), QStringLiteral("Kino More"));
        QCOMPARE(render::fonts::projectFamily(QStringLiteral("Serif")), QStringLiteral("Serif"));
        QVERIFY(render::fonts::useProjectFonts({}, path("y.kkproj"))); // another project
        QCOMPARE(render::fonts::projectFamily(QStringLiteral("Sans Serif")), QStringLiteral("Sans Serif"));
    }

    void packAndUnpackCarryTheFonts()
    {
        const QString linked = path("p/film.kkproj");
        QDir().mkpath(path("p"));
        QFile file(linked);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(document({"Kino Test", "Kino Lock"}));
        file.close();
        const QString container = path("film.kinoklip");
        const PackResult packed = packProject(linked, container);
        QVERIFY2(packed.status == Status::Ok, qPrintable(packed.error));
        QCOMPARE(packed.embedded, 0); // counts media only
        QCOMPARE(packed.skipped.size(), 1);
        QVERIFY(packed.skipped.first().contains(QStringLiteral("Kino Lock")));
        const UnpackResult out = unpackProject(container, path("unpacked"));
        QVERIFY2(out.status == Status::Ok, qPrintable(out.error));
        QFile unpacked(out.projectFile);
        QVERIFY(unpacked.open(QIODevice::ReadOnly));
        const QJsonArray fonts = fontsOf(unpacked.readAll());
        QCOMPARE(fonts.size(), 3);
        for (const QJsonValue& v : fonts)
            QVERIFY(QFileInfo(v.toObject().value("path").toString()).isFile());
    }

    void theProjectKeepsTheList()
    {
        Project project;
        const QJsonArray fonts {QJsonObject {{QStringLiteral("family"), QStringLiteral("Kino Test")},
            {QStringLiteral("path"), QStringLiteral("/x/KinoTest.ttf")}}};
        QJsonObject root = QJsonDocument::fromJson(project.documentJson(path("k.kkproj"))).object();
        QVERIFY(!root.contains(QStringLiteral("fonts")));
        root[QStringLiteral("fonts")] = fonts;
        QString error;
        QVERIFY2(project.loadDocument(QJsonDocument(root).toJson(), path("k.kkproj"), &error), qPrintable(error));
        QCOMPARE(project.fontRecords(), fonts);
        QCOMPARE(fontsOf(project.documentJson(path("k.kkproj"))), fonts);
        project.newProject();
        QVERIFY(project.fontRecords().isEmpty());
    }
};

QTEST_MAIN(TestFontPacking)
#include "test_fontpacking.moc"
