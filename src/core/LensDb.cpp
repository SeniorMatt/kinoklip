// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/LensDb.h"

#include <QFile>
#include <QRegularExpression>
#include <QXmlStreamReader>

#include <algorithm>
#include <cmath>
#include <limits>

namespace kk::lens {

namespace {

/// Lower case, letters, digits and dots only, one space between words.
QString normalized(const QString& s)
{
    static const QRegularExpression other(QStringLiteral("[^\\p{L}\\p{N}.]+"));
    return s.toLower().replace(other, QStringLiteral(" ")).trimmed();
}

QString squeezed(const QString& s)
{
    return normalized(s).remove(QLatin1Char(' '));
}

QString displayName(const QString& maker, const QString& model)
{
    return model.startsWith(maker, Qt::CaseInsensitive) ? model : maker + QLatin1Char(' ') + model;
}

double number(const QXmlStreamAttributes& a, const char* name, double fallback = 0)
{
    const auto v = a.value(QLatin1String(name));
    bool ok = false;
    const double d = v.toDouble(&ok);
    return ok ? d : fallback;
}

double aspectOf(const QString& s)
{
    const int colon = int(s.indexOf(QLatin1Char(':')));
    const double v = colon > 0 ? s.left(colon).toDouble() / std::max(1.0, s.mid(colon + 1).toDouble())
                               : s.toDouble();
    return v > 0 ? std::max(v, 1.0 / v) : 1.5;
}

Projection projectionOf(const QString& s)
{
    if (s == QLatin1String("fisheye"))
        return Projection::Equidistant;
    if (s == QLatin1String("equisolid"))
        return Projection::Equisolid;
    if (s == QLatin1String("stereographic"))
        return Projection::Stereographic;
    if (s == QLatin1String("orthographic"))
        return Projection::Orthographic;
    if (s == QLatin1String("rectilinear"))
        return Projection::Rectilinear;
    return Projection::Other;
}

void readCalibration(const QXmlStreamReader& x, CalibrationSet& set)
{
    const QXmlStreamAttributes a = x.attributes();
    const auto name = x.name();
    const auto model = a.value(QLatin1String("model"));
    if (name == QLatin1String("distortion")) {
        Distortion d;
        d.focal = number(a, "focal");
        if (model == QLatin1String("ptlens")) {
            d.model = DistModel::PtLens;
            d.k = {number(a, "a"), number(a, "b"), number(a, "c")};
        } else if (model == QLatin1String("poly3")) {
            d.model = DistModel::Poly3;
            d.k = {number(a, "k1"), 0, 0};
        } else if (model == QLatin1String("poly5")) {
            d.model = DistModel::Poly5;
            d.k = {number(a, "k1"), number(a, "k2"), 0};
        } else {
            return;
        }
        d.realFocal = number(a, "real-focal");
        if (d.realFocal <= 0) {
            d.realFocal = d.model == DistModel::PtLens ? d.focal * (1 - d.k[0] - d.k[1] - d.k[2])
                : d.model == DistModel::Poly3          ? d.focal * (1 - d.k[0])
                                                       : d.focal;
        }
        set.distortion.append(d);
    } else if (name == QLatin1String("tca")) {
        Tca t;
        t.focal = number(a, "focal");
        if (model == QLatin1String("linear"))
            t.k = {number(a, "kr", 1), number(a, "kb", 1), 0, 0, 0, 0};
        else if (model == QLatin1String("poly3"))
            t.k = {number(a, "vr", 1), number(a, "vb", 1), number(a, "cr"), number(a, "cb"),
                number(a, "br"), number(a, "bb")};
        else
            return;
        t.valid = true;
        set.tca.append(t);
    } else if (name == QLatin1String("vignetting") && model == QLatin1String("pa")) {
        Vignetting v;
        v.valid = true;
        v.focal = number(a, "focal");
        v.aperture = number(a, "aperture");
        v.distance = number(a, "distance");
        v.k = {number(a, "k1"), number(a, "k2"), number(a, "k3")};
        if (v.aperture > 0 && v.distance > 0)
            set.vignetting.append(v);
    }
}

/// Cubic Hermite between y2 and y3 with the neighbours y1 and y4 (NaN = none), as lensfun.
double hermite(double y1, double y2, double y3, double y4, double t)
{
    const double g2 = std::isnan(y1) ? y3 - y2 : (y3 - y1) * 0.5;
    const double g3 = std::isnan(y4) ? y3 - y2 : (y4 - y2) * 0.5;
    const double t2 = t * t, t3 = t2 * t;
    return (2 * t3 - 3 * t2 + 1) * y2 + (t3 - 2 * t2 + t) * g2 + (-2 * t3 + 3 * t2) * y3
        + (t3 - t2) * g3;
}

/// The calibration set measured on the sensor closest in size (not smaller than the camera's).
template<typename Has>
const CalibrationSet* chooseSet(const Lens& lens, double crop, Has has)
{
    const CalibrationSet* best = nullptr;
    double bestRatio = 1e6;
    for (const CalibrationSet& s : lens.sets) {
        const double ratio = crop / s.crop;
        if (has(s) && ratio >= 0.96 && ratio < bestRatio) {
            bestRatio = ratio;
            best = &s;
        }
    }
    return best;
}

/// The two calibrated points below and above @p focal (p0 < p1 <= focal <= p2 < p3).
template<typename T>
std::array<const T*, 4> neighbours(const QVector<T>& points, double focal)
{
    QVector<const T*> sorted;
    for (const T& p : points)
        sorted.append(&p);
    std::stable_sort(sorted.begin(), sorted.end(), [](const T* a, const T* b) { return a->focal < b->focal; });
    int hi = 0;
    while (hi < sorted.size() && sorted[hi]->focal < focal)
        ++hi;
    auto at = [&](int i) { return i >= 0 && i < sorted.size() ? sorted[i] : nullptr; };
    return {at(hi - 2), at(hi - 1), at(hi), at(hi + 1)};
}

} // namespace

QString Camera::name() const
{
    return displayName(maker, model);
}

QString Lens::name() const
{
    return displayName(maker, model);
}

double Lens::smallestCrop() const
{
    double c = 1e6;
    for (const CalibrationSet& s : sets)
        c = std::min(c, s.crop);
    return sets.isEmpty() ? 1.0 : c;
}

double Lens::widestAperture() const
{
    double a = 0;
    for (const CalibrationSet& s : sets) {
        for (const Vignetting& v : s.vignetting)
            a = a == 0 ? v.aperture : std::min(a, v.aperture);
    }
    return a;
}

const Database& Database::instance()
{
    static const Database db = [] {
        Database d;
        QFile f(QStringLiteral(":/lensfun/database.qz"));
        if (f.open(QIODevice::ReadOnly))
            d.parse(qUncompress(f.readAll()));
        return d;
    }();
    return db;
}

void Database::parse(const QByteArray& xml)
{
    QXmlStreamReader x(xml);
    Camera camera;
    Lens lens;
    CalibrationSet legacy, set;
    enum class In { Nothing, Camera, Lens, Mount } in = In::Nothing;
    bool inCalibration = false;
    QString mountName;
    // <maker> / <model>: the name without "lang" is the one stored; a translated one is unused.
    auto plainText = [&x](QString& into) {
        const bool translated = x.attributes().hasAttribute(QLatin1String("lang"));
        const QString text = x.readElementText().trimmed();
        if (!translated)
            into = text;
    };
    while (!x.atEnd()) {
        const auto token = x.readNext();
        const auto name = x.name();
        if (token == QXmlStreamReader::StartElement) {
            if (name == QLatin1String("camera")) {
                in = In::Camera;
                camera = {};
            } else if (name == QLatin1String("lens")) {
                in = In::Lens;
                lens = {};
                legacy = {};
            } else if (name == QLatin1String("mount") && in == In::Nothing) {
                in = In::Mount;
                mountName.clear();
            } else if (in == In::Mount) {
                if (name == QLatin1String("name"))
                    plainText(mountName);
                else if (name == QLatin1String("compat"))
                    m_compat[mountName].append(x.readElementText().trimmed());
            } else if (in == In::Camera) {
                if (name == QLatin1String("maker"))
                    plainText(camera.maker);
                else if (name == QLatin1String("model"))
                    plainText(camera.model);
                else if (name == QLatin1String("mount"))
                    camera.mount = x.readElementText().trimmed();
                else if (name == QLatin1String("cropfactor"))
                    camera.crop = x.readElementText().toDouble();
            } else if (in == In::Lens) {
                if (name == QLatin1String("calibration")) {
                    inCalibration = true;
                    set = {};
                    set.crop = number(x.attributes(), "cropfactor", legacy.crop);
                    set.aspect = x.attributes().hasAttribute(QLatin1String("aspect-ratio"))
                        ? aspectOf(x.attributes().value(QLatin1String("aspect-ratio")).toString())
                        : legacy.aspect;
                } else if (inCalibration) {
                    readCalibration(x, set);
                } else if (name == QLatin1String("maker"))
                    plainText(lens.maker);
                else if (name == QLatin1String("model"))
                    plainText(lens.model);
                else if (name == QLatin1String("mount"))
                    lens.mounts.append(x.readElementText().trimmed());
                else if (name == QLatin1String("type"))
                    lens.projection = projectionOf(x.readElementText().trimmed());
                else if (name == QLatin1String("cropfactor"))
                    legacy.crop = x.readElementText().toDouble();
                else if (name == QLatin1String("aspect-ratio"))
                    legacy.aspect = aspectOf(x.readElementText().trimmed());
                else if (name == QLatin1String("center")) {
                    lens.centreX = number(x.attributes(), "x");
                    lens.centreY = number(x.attributes(), "y");
                }
            }
        } else if (token == QXmlStreamReader::EndElement) {
            if (name == QLatin1String("camera") && in == In::Camera) {
                in = In::Nothing;
                if (camera.crop > 0 && !m_cameraIds.contains(camera.id())) {
                    m_cameraIds.insert(camera.id(), int(m_cameras.size()));
                    m_cameras.append(camera);
                }
            } else if (name == QLatin1String("calibration")) {
                inCalibration = false;
                if (set.crop > 0)
                    lens.sets.append(set);
            } else if (name == QLatin1String("lens") && in == In::Lens) {
                in = In::Nothing;
                if (lens.sets.isEmpty())
                    continue;
                const auto found = m_lensIds.constFind(lens.id());
                if (found == m_lensIds.cend()) {
                    m_lensIds.insert(lens.id(), int(m_lenses.size()));
                    m_lenses.append(lens);
                } else { // the same lens measured again, on another sensor or mount
                    Lens& into = m_lenses[*found];
                    into.sets += lens.sets;
                    for (const QString& m : std::as_const(lens.mounts)) {
                        if (!into.mounts.contains(m))
                            into.mounts.append(m);
                    }
                }
            } else if (name == QLatin1String("mount") && in == In::Mount) {
                in = In::Nothing;
            }
        }
    }
    for (Lens& l : m_lenses) {
        double lo = 1e9, hi = 0;
        for (const CalibrationSet& s : std::as_const(l.sets)) {
            auto seen = [&](double f) {
                if (f > 0) {
                    lo = std::min(lo, f);
                    hi = std::max(hi, f);
                }
            };
            for (const auto& d : s.distortion)
                seen(d.focal);
            for (const auto& t : s.tca)
                seen(t.focal);
            for (const auto& v : s.vignetting)
                seen(v.focal);
        }
        l.minFocal = hi > 0 ? lo : 0;
        l.maxFocal = hi;
    }
}

const Camera* Database::camera(const QString& id) const
{
    const auto it = m_cameraIds.constFind(id);
    return it == m_cameraIds.cend() ? nullptr : &m_cameras[*it];
}

const Lens* Database::lens(const QString& id) const
{
    const auto it = m_lensIds.constFind(id);
    return it == m_lensIds.cend() ? nullptr : &m_lenses[*it];
}

bool Database::fits(const Lens& lens, const Camera& camera) const
{
    if (camera.crop / lens.smallestCrop() < 0.96)
        return false;
    if (lens.mounts.contains(camera.mount))
        return true;
    const QStringList also = m_compat.value(camera.mount);
    return std::any_of(also.begin(), also.end(), [&](const QString& m) { return lens.mounts.contains(m); });
}

QVector<const Camera*> Database::searchCameras(const QString& text) const
{
    const QStringList words = normalized(text).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    QVector<const Camera*> out;
    for (const Camera& c : m_cameras) {
        const QString name = normalized(c.name());
        if (std::all_of(words.begin(), words.end(), [&](const QString& w) { return name.contains(w); }))
            out.append(&c);
    }
    std::stable_sort(out.begin(), out.end(), [](const Camera* a, const Camera* b) {
        return a->name().compare(b->name(), Qt::CaseInsensitive) < 0;
    });
    return out;
}

QVector<const Lens*> Database::searchLenses(const QString& text, const Camera* camera) const
{
    const QStringList words = normalized(text).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    QVector<const Lens*> out;
    for (const Lens& l : m_lenses) {
        if (camera && !fits(l, *camera))
            continue;
        const QString name = normalized(l.name());
        if (std::all_of(words.begin(), words.end(), [&](const QString& w) { return name.contains(w); }))
            out.append(&l);
    }
    std::stable_sort(out.begin(), out.end(), [](const Lens* a, const Lens* b) {
        return a->name().compare(b->name(), Qt::CaseInsensitive) < 0;
    });
    return out;
}

Guess Database::guess(const FileMeta& meta) const
{
    Guess g;
    const QString make = squeezed(meta.make);
    QString model = squeezed(meta.model);
    if (!model.isEmpty()) {
        int best = 0;
        for (const Camera& c : m_cameras) {
            const QString maker = squeezed(c.maker);
            // "NIKON CORPORATION" is Nikon, "GoPro" is GoPro.
            if (!make.isEmpty() && !make.startsWith(maker.left(5)) && !maker.startsWith(make.left(5)))
                continue;
            const QString name = squeezed(c.model);
            const QString bare = name.startsWith(maker) ? name.mid(maker.size()) : name;
            const QString wanted = model.startsWith(maker) ? model.mid(maker.size()) : model;
            const int score = name == model ? 3 : bare == wanted && !bare.isEmpty() ? 2 : 0;
            if (score > best) {
                best = score;
                g.camera = &c;
            }
        }
    }
    if (!meta.lensModel.isEmpty()) {
        const QStringList wanted = normalized(meta.lensModel).split(QLatin1Char(' '), Qt::SkipEmptyParts);
        int best = 0;
        for (const Lens& l : m_lenses) {
            if (g.camera && !fits(l, *g.camera))
                continue;
            const QStringList words = normalized(l.model).split(QLatin1Char(' '), Qt::SkipEmptyParts);
            if (squeezed(l.model) == squeezed(meta.lensModel)) {
                g.lens = &l;
                break;
            }
            // Every word of the shorter name is in the longer one, at least three of them.
            const QStringList& shorter = words.size() < wanted.size() ? words : wanted;
            const QStringList& longer = words.size() < wanted.size() ? wanted : words;
            const bool all = std::all_of(shorter.begin(), shorter.end(),
                [&](const QString& w) { return longer.contains(w); });
            const int score = all && shorter.size() >= 3 ? int(shorter.size()) * 100 - int(longer.size()) : 0;
            if (score > best) {
                best = score;
                g.lens = &l;
            }
        }
    } else if (g.camera) {
        // Built-in lens (action camera, drone, compact): the only lens of that mount.
        const Lens* only = nullptr;
        int count = 0;
        for (const Lens& l : m_lenses) {
            if (l.mounts.contains(g.camera->mount) && g.camera->crop / l.smallestCrop() >= 0.96) {
                only = &l;
                ++count;
            }
        }
        if (count == 1)
            g.lens = only;
    }
    return g;
}

bool interpolate(const Lens& lens, double crop, double focal, Distortion* out, const CalibrationSet** used)
{
    const CalibrationSet* set = chooseSet(lens, crop, [](const CalibrationSet& s) { return !s.distortion.isEmpty(); });
    if (!set)
        return false;
    if (used)
        *used = set;
    // Only points of the first model take part (a lens has one model).
    QVector<Distortion> points;
    for (const Distortion& d : set->distortion) {
        if (d.model == set->distortion.first().model)
            points.append(d);
    }
    const auto p = neighbours(points, focal);
    if (p[2] && p[2]->focal == focal) {
        *out = *p[2];
        return true;
    }
    if (!p[1] || !p[2]) {
        *out = *(p[1] ? p[1] : p[2]);
        return true;
    }
    const double t = (focal - p[1]->focal) / (p[2]->focal - p[1]->focal);
    constexpr double none = std::numeric_limits<double>::quiet_NaN();
    *out = *p[1];
    out->focal = focal;
    out->realFocal = hermite(p[0] ? p[0]->realFocal : none, p[1]->realFocal, p[2]->realFocal,
        p[3] ? p[3]->realFocal : none, t);
    // The terms change about as 1/focal: interpolate term · focal (lensfun does the same).
    for (size_t i = 0; i < 3; ++i) {
        out->k[i] = hermite(p[0] ? p[0]->k[i] * p[0]->focal : none, p[1]->k[i] * p[1]->focal,
                        p[2]->k[i] * p[2]->focal, p[3] ? p[3]->k[i] * p[3]->focal : none, t)
            / focal;
    }
    return true;
}

bool interpolate(const Lens& lens, double crop, double focal, Tca* out, const CalibrationSet** used)
{
    const CalibrationSet* set = chooseSet(lens, crop, [](const CalibrationSet& s) { return !s.tca.isEmpty(); });
    if (!set)
        return false;
    if (used)
        *used = set;
    const auto p = neighbours(set->tca, focal);
    if (p[2] && p[2]->focal == focal) {
        *out = *p[2];
        return true;
    }
    if (!p[1] || !p[2]) {
        *out = *(p[1] ? p[1] : p[2]);
        return true;
    }
    const double t = (focal - p[1]->focal) / (p[2]->focal - p[1]->focal);
    constexpr double none = std::numeric_limits<double>::quiet_NaN();
    *out = *p[1];
    out->focal = focal;
    for (size_t i = 0; i < 6; ++i) {
        // The two magnifications are interpolated as they are, the other terms times the focal.
        auto at = [&](const Tca* c) { return !c ? none : c->k[i] * (i < 2 ? 1.0 : c->focal); };
        out->k[i] = hermite(at(p[0]), at(p[1]), at(p[2]), at(p[3]), t) / (i < 2 ? 1.0 : focal);
    }
    return true;
}

bool interpolate(const Lens& lens, double crop, double focal, double aperture, double distance,
    Vignetting* out, const CalibrationSet** used)
{
    const CalibrationSet* set = chooseSet(lens, crop, [](const CalibrationSet& s) { return !s.vignetting.isEmpty(); });
    if (!set || aperture <= 0 || distance <= 0)
        return false;
    if (used)
        *used = set;
    // Inverse distance weighting (power 3.5) over focal (linear), 1/aperture and 1/distance.
    const double range = lens.maxFocal - lens.minFocal;
    const double scale = range != 0 ? 1.0 / range : 1.0;
    double total = 0, nearest = 1e30;
    std::array<double, 3> sum {};
    for (const Vignetting& v : set->vignetting) {
        const double df = (v.focal - focal) * scale;
        const double da = 4.0 / v.aperture - 4.0 / aperture;
        const double dd = 0.1 / v.distance - 0.1 / distance;
        const double d = std::sqrt(df * df + da * da + dd * dd);
        if (d < 0.0001) {
            *out = v;
            return true;
        }
        nearest = std::min(nearest, d);
        const double w = 1.0 / std::pow(d, 3.5);
        for (size_t i = 0; i < 3; ++i)
            sum[i] += w * v.k[i];
        total += w;
    }
    if (nearest > 1 || total <= 0)
        return false;
    *out = {true, focal, aperture, distance, {sum[0] / total, sum[1] / total, sum[2] / total}};
    return true;
}

} // namespace kk::lens
