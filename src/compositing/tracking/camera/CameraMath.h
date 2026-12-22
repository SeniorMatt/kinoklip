// SPDX-License-Identifier: GPL-3.0-or-later
// CameraMath — the small linear algebra the camera solver needs (3-vectors, 3x3 matrices, a
// symmetric eigen solver, rotations, a dense Cholesky solve). Textbook methods: cyclic Jacobi
// rotations, Rodrigues' formula, Cholesky factorisation.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace kk::camtrack {

struct V3
{
    double x = 0, y = 0, z = 0;
    double operator[](int i) const { return i == 0 ? x : i == 1 ? y : z; }
    double& operator[](int i) { return i == 0 ? x : i == 1 ? y : z; }
    friend V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
    friend V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
    friend V3 operator-(V3 a) { return {-a.x, -a.y, -a.z}; }
    friend V3 operator*(double s, V3 a) { return {s * a.x, s * a.y, s * a.z}; }
    friend V3 operator*(V3 a, double s) { return s * a; }
    friend bool operator==(const V3&, const V3&) = default;
};

inline double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline double norm(V3 a) { return std::sqrt(dot(a, a)); }
inline V3 normalised(V3 a)
{
    const double n = norm(a);
    return n > 1e-300 ? (1.0 / n) * a : V3 {0, 0, 1};
}

/// Row-major 3x3.
struct M3
{
    std::array<double, 9> m {1, 0, 0, 0, 1, 0, 0, 0, 1};
    double operator()(int r, int c) const { return m[size_t(3 * r + c)]; }
    double& operator()(int r, int c) { return m[size_t(3 * r + c)]; }
    [[nodiscard]] V3 row(int r) const { return {(*this)(r, 0), (*this)(r, 1), (*this)(r, 2)}; }
    [[nodiscard]] V3 col(int c) const { return {(*this)(0, c), (*this)(1, c), (*this)(2, c)}; }
    [[nodiscard]] M3 t() const
    {
        M3 o;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                o(r, c) = (*this)(c, r);
        return o;
    }
    static M3 rows(V3 a, V3 b, V3 c) { return M3 {{a.x, a.y, a.z, b.x, b.y, b.z, c.x, c.y, c.z}}; }
    static M3 cols(V3 a, V3 b, V3 c) { return rows(a, b, c).t(); }
    friend V3 operator*(const M3& a, V3 v) { return {dot(a.row(0), v), dot(a.row(1), v), dot(a.row(2), v)}; }
    friend M3 operator*(const M3& a, const M3& b)
    {
        M3 o;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                o(r, c) = dot(a.row(r), b.col(c));
        return o;
    }
    friend bool operator==(const M3&, const M3&) = default;
};

inline double det(const M3& a) { return dot(a.row(0), cross(a.row(1), a.row(2))); }

/// Eigenvalues and eigenvectors of the symmetric n x n matrix @p a (row-major), by cyclic Jacobi
/// rotations. @p values is ascending; vectors[i] belongs to values[i].
inline void symmetricEigen(std::vector<double> a, int n, std::vector<double>& values,
    std::vector<std::vector<double>>& vectors)
{
    std::vector<double> v(size_t(n) * n, 0.0);
    for (int i = 0; i < n; ++i)
        v[size_t(i) * n + i] = 1;
    const auto at = [n](std::vector<double>& s, int r, int c) -> double& { return s[size_t(r) * n + c]; };
    for (int sweep = 0; sweep < 60; ++sweep) {
        double off = 0, diag = 0;
        for (int r = 0; r < n; ++r) {
            diag += at(a, r, r) * at(a, r, r);
            for (int c = r + 1; c < n; ++c)
                off += at(a, r, c) * at(a, r, c);
        }
        if (off <= 1e-30 * (diag + off) || off == 0)
            break;
        for (int p = 0; p < n; ++p) {
            for (int q = p + 1; q < n; ++q) {
                const double apq = at(a, p, q);
                if (std::abs(apq) < 1e-300)
                    continue;
                const double theta = (at(a, q, q) - at(a, p, p)) / (2 * apq);
                const double t = (theta >= 0 ? 1.0 : -1.0) / (std::abs(theta) + std::sqrt(theta * theta + 1));
                const double c = 1 / std::sqrt(t * t + 1), s = t * c;
                for (int k = 0; k < n; ++k) {
                    const double akp = at(a, k, p), akq = at(a, k, q);
                    at(a, k, p) = c * akp - s * akq;
                    at(a, k, q) = s * akp + c * akq;
                }
                for (int k = 0; k < n; ++k) {
                    const double apk = at(a, p, k), aqk = at(a, q, k);
                    at(a, p, k) = c * apk - s * aqk;
                    at(a, q, k) = s * apk + c * aqk;
                    const double vkp = at(v, k, p), vkq = at(v, k, q);
                    at(v, k, p) = c * vkp - s * vkq;
                    at(v, k, q) = s * vkp + c * vkq;
                }
            }
        }
    }
    std::vector<int> order(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i)
        order[size_t(i)] = i;
    std::sort(order.begin(), order.end(), [&](int i, int j) { return at(a, i, i) < at(a, j, j); });
    values.clear();
    vectors.clear();
    for (int i : order) {
        values.push_back(at(a, i, i));
        std::vector<double> e(static_cast<size_t>(n));
        for (int r = 0; r < n; ++r)
            e[size_t(r)] = at(v, r, i);
        vectors.push_back(std::move(e));
    }
}

/// Singular value decomposition a = u * diag(s) * v^T of a 3x3, s descending, u and v
/// orthonormal (their determinants may be -1).
inline void svd3(const M3& a, M3& u, V3& s, M3& v)
{
    const M3 ata = a.t() * a;
    std::vector<double> values;
    std::vector<std::vector<double>> vectors;
    symmetricEigen(std::vector<double>(ata.m.begin(), ata.m.end()), 3, values, vectors);
    V3 vc[3], uc[3];
    for (int i = 0; i < 3; ++i) {
        const auto& e = vectors[size_t(2 - i)];
        vc[i] = {e[0], e[1], e[2]};
        s[i] = std::sqrt(std::max(0.0, values[size_t(2 - i)]));
    }
    uc[0] = normalised(a * vc[0]);
    V3 second = a * vc[1];
    second = second - dot(second, uc[0]) * uc[0];
    if (norm(second) < 1e-12 * std::max(1.0, s[0]))
        second = cross(uc[0], std::abs(uc[0].x) < 0.9 ? V3 {1, 0, 0} : V3 {0, 1, 0});
    uc[1] = normalised(second);
    uc[2] = cross(uc[0], uc[1]);
    if (dot(uc[2], a * vc[2]) < 0)
        uc[2] = -uc[2];
    u = M3::cols(uc[0], uc[1], uc[2]);
    v = M3::cols(vc[0], vc[1], vc[2]);
}

/// The rotation closest to the sum of b a^T (Kabsch): h = sum w * b * a^T gives R with b ~ R a.
inline M3 rotationFrom(const M3& h)
{
    M3 u, v;
    V3 s;
    svd3(h, u, s, v);
    M3 d;
    d(2, 2) = det(u * v.t()) < 0 ? -1 : 1;
    return u * d * v.t();
}

/// Rodrigues: the rotation by |w| radians about w.
inline M3 rodrigues(V3 w)
{
    const double angle = norm(w);
    M3 o;
    if (angle < 1e-12) {
        o.m = {1, -w.z, w.y, w.z, 1, -w.x, -w.y, w.x, 1};
        return o;
    }
    const V3 k = (1 / angle) * w;
    const double c = std::cos(angle), s = std::sin(angle), v = 1 - c;
    o.m = {c + k.x * k.x * v, k.x * k.y * v - k.z * s, k.x * k.z * v + k.y * s,
        k.y * k.x * v + k.z * s, c + k.y * k.y * v, k.y * k.z * v - k.x * s,
        k.z * k.x * v - k.y * s, k.z * k.y * v + k.x * s, c + k.z * k.z * v};
    return o;
}

/// Angle of a rotation matrix, radians.
inline double rotationAngle(const M3& r)
{
    return std::acos(std::clamp((r(0, 0) + r(1, 1) + r(2, 2) - 1) / 2, -1.0, 1.0));
}

/// Solves the symmetric positive definite system a x = b (a row-major n x n, lower half used).
/// False if a is not positive definite.
inline bool choleskySolve(std::vector<double>& a, std::vector<double>& b)
{
    const size_t n = b.size();
    for (size_t j = 0; j < n; ++j) {
        double d = a[j * n + j];
        for (size_t k = 0; k < j; ++k)
            d -= a[j * n + k] * a[j * n + k];
        if (!(d > 1e-30))
            return false;
        d = std::sqrt(d);
        a[j * n + j] = d;
        for (size_t i = j + 1; i < n; ++i) {
            double s = a[i * n + j];
            const double* ri = &a[i * n];
            const double* rj = &a[j * n];
            for (size_t k = 0; k < j; ++k)
                s -= ri[k] * rj[k];
            a[i * n + j] = s / d;
        }
    }
    for (size_t i = 0; i < n; ++i) {
        double s = b[i];
        for (size_t k = 0; k < i; ++k)
            s -= a[i * n + k] * b[k];
        b[i] = s / a[i * n + i];
    }
    for (size_t i = n; i-- > 0;) {
        double s = b[i];
        for (size_t k = i + 1; k < n; ++k)
            s -= a[k * n + i] * b[k];
        b[i] = s / a[i * n + i];
    }
    return true;
}

} // namespace kk::camtrack
