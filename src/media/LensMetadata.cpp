// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/LensMetadata.h"

#include "media/MediaMetadataDump.h"

#include <QFile>
#include <QtEndian>

namespace kk::media {

namespace {

/// A TIFF structure (what EXIF is) starting at data[base].
struct Tiff
{
    const QByteArray& data;
    qsizetype base;
    bool big = false;

    bool has(qsizetype at, qsizetype n) const { return at >= 0 && base + at + n <= data.size(); }
    quint16 u16(qsizetype at) const
    {
        if (!has(at, 2))
            return 0;
        const char* p = data.constData() + base + at;
        return big ? qFromBigEndian<quint16>(p) : qFromLittleEndian<quint16>(p);
    }
    quint32 u32(qsizetype at) const
    {
        if (!has(at, 4))
            return 0;
        const char* p = data.constData() + base + at;
        return big ? qFromBigEndian<quint32>(p) : qFromLittleEndian<quint32>(p);
    }
    QString ascii(qsizetype at, quint32 count) const
    {
        if (count > 512 || !has(at, qsizetype(count)))
            return {};
        QByteArray s = data.mid(base + at, qsizetype(count));
        const qsizetype end = s.indexOf('\0');
        if (end >= 0)
            s.truncate(end);
        return QString::fromUtf8(s).trimmed();
    }
    double rational(qsizetype at) const
    {
        const quint32 den = u32(at + 4);
        return den ? double(u32(at)) / den : 0.0;
    }

    void directory(quint32 offset, lens::FileMeta& out, int depth) const
    {
        const int count = u16(offset);
        for (int i = 0; i < count && i < 1000; ++i) {
            const qsizetype e = qsizetype(offset) + 2 + i * 12;
            if (!has(e, 12))
                return;
            const quint16 tag = u16(e);
            const quint32 n = u32(e + 4);
            const qsizetype value = n <= 4 ? e + 8 : qsizetype(u32(e + 8)); // text
            const qsizetype ratio = qsizetype(u32(e + 8));
            switch (tag) {
            case 0x010f: out.make = ascii(value, n); break;
            case 0x0110: out.model = ascii(value, n); break;
            case 0xa434: out.lensModel = ascii(value, n); break;
            case 0x829d: out.aperture = rational(ratio); break;
            case 0x920a: out.focal = rational(ratio); break;
            case 0x9206: out.distance = rational(ratio); break;
            case 0x8769:
                if (depth == 0)
                    directory(u32(e + 8), out, 1);
                break;
            default: break;
            }
        }
    }
};

} // namespace

lens::FileMeta parseExif(const QByteArray& data)
{
    lens::FileMeta out;
    qsizetype base = 0;
    if (data.startsWith("\xff\xd8")) {
        const qsizetype mark = data.indexOf(QByteArray("Exif\0\0", 6));
        if (mark < 0)
            return out;
        base = mark + 6;
    }
    Tiff t {data, base};
    const QByteArray order = data.mid(base, 2);
    if (order != "II" && order != "MM")
        return out;
    t.big = order == "MM";
    if (t.u16(2) != 42)
        return out;
    t.directory(t.u32(4), out, 0);
    // A distance of 0xffffffff means "infinity".
    if (out.distance > 10000)
        out.distance = 0;
    return out;
}

lens::FileMeta readLensMetadata(const QString& path)
{
    QFile f(path);
    if (f.open(QIODevice::ReadOnly)) {
        const QByteArray head = f.read(256 * 1024);
        const lens::FileMeta exif = parseExif(head);
        if (!exif.model.isEmpty() || !exif.lensModel.isEmpty())
            return exif;
    }
    lens::FileMeta out;
    QString firmware;
    bool goPro = false;
    for (const MetadataEntry& e : readAllMetadata(path)) {
        const QString key = e.key.toLower();
        if (key == QLatin1String("make") || key == QLatin1String("com.apple.quicktime.make")
            || key == QLatin1String("com.android.manufacturer"))
            out.make = e.value;
        else if (key == QLatin1String("model") || key == QLatin1String("com.apple.quicktime.model")
            || key == QLatin1String("com.android.model"))
            out.model = e.value;
        else if (key == QLatin1String("firmware"))
            firmware = e.value;
        else if (key == QLatin1String("handler_name") && e.value.contains(QLatin1String("GoPro")))
            goPro = true;
        else if (key == QLatin1String("encoder") && e.value.startsWith(QLatin1String("DJI"))
            && out.make.isEmpty())
            out.make = QStringLiteral("DJI");
    }
    // GoPro cameras name themselves in the firmware version: "H22.01.01.00" is a HERO11.
    if (out.model.isEmpty() && (goPro || firmware.startsWith(QLatin1Char('H')))) {
        static const std::pair<const char*, const char*> kGoPro[]
            = {{"H22.", "Hero11 Black"}, {"H21.", "Hero10 black"}, {"HD5.", "HERO5 Black"},
                {"HD4.01", "HERO4 Silver"}, {"HD4.02", "HERO4 Black"}, {"HD3.11", "Hero3+ black"},
                {"HD2.", "HD2"}};
        for (const auto& [prefix, model] : kGoPro) {
            if (firmware.startsWith(QLatin1String(prefix))) {
                out.make = QStringLiteral("GoPro");
                out.model = QLatin1String(model);
                break;
            }
        }
    }
    return out;
}

} // namespace kk::media
