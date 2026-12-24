// SPDX-License-Identifier: GPL-3.0-or-later
// LensDb — the lens profiles of the Lens Correction effect: the lensfun database
// (https://github.com/lensfun/lensfun, CC BY-SA 3.0), compiled in as resources/lensfun/database.qz
// (scripts/update_lensfun.py). The XML format, the choice of a calibration set and the
// interpolation between calibrated focal lengths, apertures and distances follow lensfun's
// documented behaviour; the reader and the code are our own.
#pragma once

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

#include <array>

namespace kk::lens {

enum class Projection { Rectilinear, Equidistant, Equisolid, Stereographic, Orthographic, Other };

enum class DistModel { None, Poly3, Poly5, PtLens };

/// One calibrated point of the distortion at a focal length.
struct Distortion
{
    DistModel model = DistModel::None;
    double focal = 0;
    double realFocal = 0;
    std::array<double, 3> k {}; ///< poly3: k1; poly5: k1 k2; ptlens: a b c
};

/// Transverse chromatic aberration: red and blue against green. Terms as in lensfun:
/// vr vb cr cb br bb (linear model: vr vb only).
struct Tca
{
    bool valid = false;
    double focal = 0;
    std::array<double, 6> k {1, 1, 0, 0, 0, 0};
};

/// The "pa" vignetting model: 1 + k1 r² + k2 r⁴ + k3 r⁶.
struct Vignetting
{
    bool valid = false;
    double focal = 0, aperture = 0, distance = 0;
    std::array<double, 3> k {};
};

/// Everything measured on one sensor size.
struct CalibrationSet
{
    double crop = 1;
    double aspect = 1.5;
    QVector<Distortion> distortion;
    QVector<Tca> tca;
    QVector<Vignetting> vignetting;
};

struct Camera
{
    QString maker, model;
    QString mount;
    double crop = 1;
    /// "Maker|Model", what projects store.
    [[nodiscard]] QString id() const { return maker + QLatin1Char('|') + model; }
    [[nodiscard]] QString name() const;
};

struct Lens
{
    QString maker, model;
    QStringList mounts;
    Projection projection = Projection::Rectilinear;
    double centreX = 0, centreY = 0; ///< optical centre, in halves of the shorter side
    double minFocal = 0, maxFocal = 0;
    QVector<CalibrationSet> sets;
    [[nodiscard]] QString id() const { return maker + QLatin1Char('|') + model; }
    [[nodiscard]] QString name() const;
    [[nodiscard]] double smallestCrop() const;
    /// Widest aperture (smallest f-number) with a vignetting measurement, 0 without.
    [[nodiscard]] double widestAperture() const;
};

/// What the file says about the picture; 0 and empty = not known.
struct FileMeta
{
    QString make, model, lensModel;
    double focal = 0, aperture = 0, distance = 0;
};

struct Guess
{
    const Camera* camera = nullptr;
    const Lens* lens = nullptr;
};

class Database
{
public:
    /// The compiled-in database, read at first use (thread safe).
    static const Database& instance();
    /// Reads lensfun XML (tests use their own).
    void parse(const QByteArray& xml);

    [[nodiscard]] const QVector<Camera>& cameras() const { return m_cameras; }
    [[nodiscard]] const QVector<Lens>& lenses() const { return m_lenses; }
    [[nodiscard]] const Camera* camera(const QString& id) const;
    [[nodiscard]] const Lens* lens(const QString& id) const;
    /// True if @p lens can sit on @p camera (same or compatible mount, sensor not too big).
    [[nodiscard]] bool fits(const Lens& lens, const Camera& camera) const;
    /// Entries whose name holds every word of @p text (all of them for an empty text).
    [[nodiscard]] QVector<const Camera*> searchCameras(const QString& text) const;
    /// @p camera (may be null) limits the list to the lenses that fit it.
    [[nodiscard]] QVector<const Lens*> searchLenses(const QString& text, const Camera* camera) const;
    /// The camera and lens named by a file's metadata.
    [[nodiscard]] Guess guess(const FileMeta& meta) const;

private:
    QVector<Camera> m_cameras;
    QVector<Lens> m_lenses;
    QHash<QString, int> m_cameraIds, m_lensIds;
    QHash<QString, QStringList> m_compat; ///< mount -> mounts whose lenses also fit
};

/// The distortion at @p focal on a sensor of crop factor @p crop; false without data.
bool interpolate(const Lens& lens, double crop, double focal, Distortion* out, const CalibrationSet** set);
bool interpolate(const Lens& lens, double crop, double focal, Tca* out, const CalibrationSet** set);
bool interpolate(const Lens& lens, double crop, double focal, double aperture, double distance,
    Vignetting* out, const CalibrationSet** set);

} // namespace kk::lens
