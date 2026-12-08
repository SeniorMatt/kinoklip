// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/LayoutPresetFile.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include <cmath>

namespace kk::layoutpreset {

namespace {

constexpr qint64 kMaxBytesValue = 1024 * 1024;
constexpr int kMaxTextLength = 4096;
constexpr int kMaxListLength = 512;

QString tr(const char* text)
{
    return QCoreApplication::translate("kk::layoutpreset", text);
}

/// Letters, digits and "_ - . % /" in non-empty segments that are not "." or "..".
bool keyOk(const QString& key)
{
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9_.%-]+(/[A-Za-z0-9_.%-]+)*$"));
    if (key.size() > 200 || !pattern.match(key).hasMatch())
        return false;
    for (const QString& part : key.split(QLatin1Char('/'))) {
        if (part == QLatin1String(".") || part == QLatin1String(".."))
            return false;
    }
    return true;
}

QJsonValue toJson(const QVariant& v)
{
    switch (v.typeId()) {
    case QMetaType::Bool:
        return v.toBool();
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::LongLong:
    case QMetaType::ULongLong:
        return double(v.toLongLong());
    case QMetaType::Double:
    case QMetaType::Float:
        return std::isfinite(v.toDouble()) ? QJsonValue(v.toDouble()) : QJsonValue::Undefined;
    case QMetaType::QString:
        return v.toString();
    case QMetaType::QByteArray:
        return QJsonObject {{QStringLiteral("bytes"), QString::fromLatin1(v.toByteArray().toBase64())}};
    case QMetaType::QStringList:
    case QMetaType::QVariantList: {
        QJsonArray array;
        for (const QVariant& item : v.toList()) {
            const QJsonValue j = toJson(item);
            if (j.isUndefined())
                return QJsonValue::Undefined;
            array.append(j);
        }
        return array;
    }
    default:
        return QJsonValue::Undefined; // sizes, rectangles, ...: not part of a layout
    }
}

/// An invalid QVariant when @p j is not a value a layout holds.
QVariant fromJson(const QJsonValue& j, int depth = 0)
{
    switch (j.type()) {
    case QJsonValue::Bool:
        return j.toBool();
    case QJsonValue::Double: {
        const double d = j.toDouble();
        if (!std::isfinite(d))
            return {};
        if (d == std::floor(d) && std::abs(d) < 2147483647.0)
            return int(d);
        return d;
    }
    case QJsonValue::String:
        return j.toString().size() <= kMaxTextLength ? QVariant(j.toString()) : QVariant();
    case QJsonValue::Object: {
        const QJsonObject o = j.toObject();
        if (o.size() != 1 || !o.contains(QLatin1String("bytes")))
            return {};
        const QByteArray b = QByteArray::fromBase64(o.value(QLatin1String("bytes")).toString().toLatin1());
        return b.size() <= kMaxBytesValue ? QVariant(b) : QVariant();
    }
    case QJsonValue::Array: {
        if (depth > 2 || j.toArray().size() > kMaxListLength)
            return {};
        QVariantList list;
        for (const QJsonValue& item : j.toArray()) {
            const QVariant v = fromJson(item, depth + 1);
            if (!v.isValid())
                return {};
            list.append(v);
        }
        return list;
    }
    default:
        return {};
    }
}

} // namespace

QByteArray toFile(const Preset& preset)
{
    QJsonObject values;
    for (auto it = preset.values.cbegin(); it != preset.values.cend(); ++it) {
        const QJsonValue j = toJson(it.value());
        if (keyOk(it.key()) && !j.isUndefined())
            values.insert(it.key(), j);
    }
    const QJsonObject root {{QStringLiteral("format"), QStringLiteral("kinoklip-layout")},
        {QStringLiteral("version"), kFormatNumber}, {QStringLiteral("name"), preset.name},
        {QStringLiteral("values"), values}};
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

std::optional<Preset> fromFile(const QByteArray& data, QString* error)
{
    auto fail = [error](const QString& why) -> std::optional<Preset> {
        if (error)
            *error = why;
        return std::nullopt;
    };
    if (data.size() > kMaxFileBytes)
        return fail(tr("The file is too large for a layout preset."));
    QJsonParseError parse;
    const QJsonDocument doc = QJsonDocument::fromJson(data, &parse);
    if (parse.error != QJsonParseError::NoError || !doc.isObject())
        return fail(tr("This is not a layout preset file."));
    const QJsonObject root = doc.object();
    if (root.value(QLatin1String("format")).toString() != QLatin1String("kinoklip-layout"))
        return fail(tr("This is not a layout preset file."));
    if (root.value(QLatin1String("version")).toInt() > kFormatNumber)
        return fail(tr("This layout preset was saved by a newer version of Kinoklip."));
    Preset preset;
    preset.name = root.value(QLatin1String("name")).toString().trimmed();
    if (preset.name.isEmpty() || preset.name.size() > 200)
        return fail(tr("The layout preset has no usable name."));
    const QJsonObject values = root.value(QLatin1String("values")).toObject();
    if (values.size() > kMaxKeys)
        return fail(tr("The layout preset holds too many values."));
    for (auto it = values.begin(); it != values.end(); ++it) {
        if (!keyOk(it.key()))
            return fail(tr("The layout preset holds a value this version does not know."));
        const QVariant v = fromJson(it.value());
        if (!v.isValid())
            return fail(tr("The layout preset holds a value this version does not know."));
        preset.values.insert(it.key(), v);
    }
    return preset;
}

} // namespace kk::layoutpreset
