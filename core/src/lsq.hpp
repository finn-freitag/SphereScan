// Sparse linear least squares: minimizes sum_k w_k (J_k x - r_k)^2 with
// Jacobi preconditioned conjugate gradients, without building the normal matrix.
#pragma once

#include <vector>

namespace spherescan {

struct LeastSquares {
    explicit LeastSquares(int unknowns) : n(unknowns) { ptr.push_back(0); }
    int n;
    std::vector<int> ptr, col;
    std::vector<float> val;
    std::vector<double> rhs;

    void entry(int c, double v) {
        if (v != 0) {
            col.push_back(c);
            val.push_back((float)v);
        }
    }
    void finishRow(double r) {
        rhs.push_back(r);
        ptr.push_back((int)col.size());
    }
    int rows() const { return (int)rhs.size(); }

    // weights per row (empty = 1); x is the start value and the result
    void solve(const std::vector<double>& w, std::vector<double>& x, int maxIt = 600, double tol = 1e-12) const {
        const int m = rows();
        std::vector<double> diag(n, 1e-12), res(n, 0.0), z(n), p(n), Ap(n), t(m);
        auto weight = [&](int k) { return k < (int)w.size() ? w[k] : 1.0; };
        for (int k = 0; k < m; ++k) {
            double e = rhs[k], wk = weight(k);
            for (int q = ptr[k]; q < ptr[k + 1]; ++q) e -= val[q] * x[col[q]];
            for (int q = ptr[k]; q < ptr[k + 1]; ++q) {
                res[col[q]] += wk * val[q] * e;
                diag[col[q]] += wk * val[q] * val[q];
            }
        }
        double rz = 0, r0 = 0;
        for (int i = 0; i < n; ++i) {
            z[i] = res[i] / diag[i];
            rz += res[i] * z[i];
        }
        p = z;
        r0 = rz;
        for (int it = 0; it < maxIt && rz > tol * r0 && rz > 0; ++it) {
            std::fill(Ap.begin(), Ap.end(), 0.0);
            double pAp = 0;
            for (int k = 0; k < m; ++k) {
                double wk = weight(k);
                if (wk == 0) continue;
                double s = 0;
                for (int q = ptr[k]; q < ptr[k + 1]; ++q) s += val[q] * p[col[q]];
                pAp += wk * s * s;
                s *= wk;
                for (int q = ptr[k]; q < ptr[k + 1]; ++q) Ap[col[q]] += val[q] * s;
            }
            if (pAp <= 0) break;
            double a = rz / pAp, rz2 = 0;
            for (int i = 0; i < n; ++i) {
                x[i] += a * p[i];
                res[i] -= a * Ap[i];
                z[i] = res[i] / diag[i];
                rz2 += res[i] * z[i];
            }
            double b = rz2 / rz;
            rz = rz2;
            for (int i = 0; i < n; ++i) p[i] = z[i] + b * p[i];
        }
    }
};

}  // namespace spherescan
