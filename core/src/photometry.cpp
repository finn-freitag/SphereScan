// Brightness and colour. Phones expose every photo differently; the true scene
// brightness is recovered from the overlaps (gain, vignetting and a smooth
// falloff per photo). The panorama is then shown with a smoothly varying
// exposure, so windows and dark corners both keep their detail.
#include <opencv2/imgproc.hpp>

#include <cstdio>

#include "model.hpp"

namespace spherescan {

void solvePhotometry(Alignment& A, const std::vector<WorkImage>& w, const AnalyzeOptions& o) {
    const int n = (int)A.images.size();
    std::vector<int> idx(n, -1);
    int m = 0;
    for (int i = 0; i < n; ++i)
        if (A.images[i].used) idx[i] = m++;
    if (!m) return;
    // small blurred copies in linear light; saturated pixels are marked
    std::vector<cv::Mat> lin(n), bad(n);
    const float* lut = lutToLinear();
    cv::parallel_for_(cv::Range(0, n), [&](const cv::Range& rg) {
        for (int i = rg.start; i < rg.end; ++i) {
            if (idx[i] < 0) continue;
            const cv::Mat& c = w[i].color;
            cv::Mat f(c.size(), CV_32FC3), s(c.size(), CV_32F);
            for (int y = 0; y < c.rows; ++y)
                for (int x = 0; x < c.cols; ++x) {
                    cv::Vec3b v = c.at<cv::Vec3b>(y, x);
                    f.at<cv::Vec3f>(y, x) = {lut[v[0]], lut[v[1]], lut[v[2]]};
                    s.at<float>(y, x) = std::max({v[0], v[1], v[2]}) >= 250 ? 1.f : 0.f;
                }
            double k = 160.0 / std::max(c.cols, c.rows);
            cv::resize(f, lin[i], cv::Size(), k, k, cv::INTER_AREA);
            cv::GaussianBlur(lin[i], lin[i], {3, 3}, 0.8);
            cv::resize(s, bad[i], lin[i].size(), 0, 0, cv::INTER_AREA);
        }
    });
    if (o.exposure) {
        struct Ob { int i; double x, y, r2; cv::Vec3d logv; double w; };
        const int N = 24000;
        std::vector<std::vector<Ob>> dirs(N);
        cv::parallel_for_(cv::Range(0, N), [&](const cv::Range& rg) {
            for (int k = rg.start; k < rg.end; ++k) {
                double z = 1 - 2 * (k + 0.5) / N, lon = std::fmod(k * 2.399963229728653, 2 * kPi);   // Fibonacci sphere
                cv::Vec3d d = sphereDir(lon, std::asin(z));
                for (int i = 0; i < n; ++i) {
                    if (idx[i] < 0) continue;
                    const ImageModel& im = A.images[i];
                    cv::Point2d p;
                    if (!worldToImage(A, i, d, p) || !inside(p, im.width, im.height, 0.015 * im.width)) continue;
                    double sx = (p.x + 0.5) * lin[i].cols / im.width - 0.5, sy = (p.y + 0.5) * lin[i].rows / im.height - 0.5;
                    int x = std::min(std::max((int)std::lround(sx), 1), lin[i].cols - 2), y = std::min(std::max((int)std::lround(sy), 1), lin[i].rows - 2);
                    if (bad[i].at<float>(y, x) > 0.03f) continue;
                    cv::Vec3f v = lin[i].at<cv::Vec3f>(y, x);
                    if (std::min({v[0], v[1], v[2]}) < 0.0015f) continue;
                    // edges are unreliable: a small misalignment changes the value
                    float lo = 1e9f, hi = 0;
                    for (int q = 0; q < 4; ++q) {
                        float g = lin[i].at<cv::Vec3f>(y + (q == 0) - (q == 1), x + (q == 2) - (q == 3))[1];
                        lo = std::min(lo, g);
                        hi = std::max(hi, g);
                    }
                    double e = std::log((hi + 0.002) / (lo + 0.002));
                    Ob ob;
                    ob.i = i;
                    ob.x = 2 * p.x / (im.width - 1) - 1;
                    ob.y = 2 * p.y / (im.height - 1) - 1;
                    double hw = 0.5 * im.width, hh = 0.5 * im.height;
                    ob.r2 = (ob.x * ob.x * hw * hw + ob.y * ob.y * hh * hh) / (hw * hw + hh * hh);
                    ob.logv = {std::log(v[0]), std::log(v[1]), std::log(v[2])};
                    ob.w = 1 / (1 + 25 * e * e);
                    dirs[k].push_back(ob);
                }
            }
        });
        // luminance: gain + smooth terms per photo, vignetting per camera
        const int T = 1 + kGainTerms, G = (int)A.groups.size(), P = T * m + 2 * G;
        cv::Mat sol = cv::Mat::zeros(P, 1, CV_64F);
        auto lum = [](const cv::Vec3d& l) { return 0.2 * l[0] + 0.5 * l[1] + 0.3 * l[2]; };
        auto terms = [&](const Ob& ob, int* id, double* J, double sg) {
            int b = T * idx[ob.i], g = T * m + 2 * A.images[ob.i].group;
            double v[T + 2] = {1, ob.x, ob.y, ob.x * ob.x, ob.x * ob.y, ob.y * ob.y, ob.r2, ob.r2 * ob.r2};
            for (int k = 0; k < T; ++k) {
                id[k] = b + k;
                J[k] = sg * v[k];
            }
            id[T] = g;
            id[T + 1] = g + 1;
            J[T] = sg * v[T];
            J[T + 1] = sg * v[T + 1];
        };
        double scale = 0.3;
        std::vector<double> err;
        size_t used = 0;
        for (int it = 0; it < 8; ++it) {
            cv::Mat H = cv::Mat::zeros(P, P, CV_64F), b = cv::Mat::zeros(P, 1, CV_64F);
            err.clear();
            used = 0;
            for (auto& ds : dirs)
                for (size_t p = 0; p < ds.size(); ++p)
                    for (size_t q = p + 1; q < ds.size(); ++q) {
                        int id[2 * (T + 2)];
                        double J[2 * (T + 2)];
                        terms(ds[p], id, J, 1);
                        terms(ds[q], id + T + 2, J + T + 2, -1);
                        double d = lum(ds[p].logv) - lum(ds[q].logv), e = d;
                        for (int k = 0; k < 2 * (T + 2); ++k) e -= J[k] * sol.at<double>(id[k]);
                        err.push_back(std::abs(e));
                        double wt = std::min(ds[p].w, ds[q].w) / (ds.size() - 1.0) / (1 + e * e / (scale * scale));
                        ++used;
                        for (int k = 0; k < 2 * (T + 2); ++k) {
                            b.at<double>(id[k]) += wt * J[k] * d;
                            for (int l = 0; l < 2 * (T + 2); ++l) H.at<double>(id[k], id[l]) += wt * J[k] * J[l];
                        }
                    }
            // keep the smooth terms small unless many overlaps ask for them
            const double unitW = 0.02 * std::max<size_t>(used, 1000) / m / 10;
            for (int i = 0; i < m; ++i) {
                H.at<double>(T * i, T * i) += 0.002 * unitW;
                for (int k = 1; k < T; ++k) H.at<double>(T * i + k, T * i + k) += (k < 3 ? 8 : 16) * unitW;
            }
            for (int g = 0; g < 2 * G; ++g) H.at<double>(T * m + g, T * m + g) += 4 * unitW;
            if (!cv::solve(H, b, sol, cv::DECOMP_CHOLESKY)) {
                sol = 0;
                break;
            }
            if (!err.empty()) {
                std::nth_element(err.begin(), err.begin() + err.size() / 2, err.end());
                scale = std::min(scale, std::max(0.03, 2.5 * err[err.size() / 2]));
            }
        }
        // colour cast: constant per photo and channel
        cv::Mat chroma[3];
        for (int c = 0; c < 3; ++c) {
            cv::Mat H = cv::Mat::zeros(m, m, CV_64F), b = cv::Mat::zeros(m, 1, CV_64F), x = cv::Mat::zeros(m, 1, CV_64F);
            for (int it = 0; it < 4; ++it) {
                H = 0;
                b = 0;
                for (auto& ds : dirs)
                    for (size_t p = 0; p < ds.size(); ++p)
                        for (size_t q = p + 1; q < ds.size(); ++q) {
                            int i = idx[ds[p].i], j = idx[ds[q].i];
                            double d = (ds[p].logv[c] - lum(ds[p].logv)) - (ds[q].logv[c] - lum(ds[q].logv));
                            double e = d - x.at<double>(i) + x.at<double>(j);
                            double wt = std::min(ds[p].w, ds[q].w) / (ds.size() - 1.0) / (1 + e * e / (0.05 * 0.05));
                            H.at<double>(i, i) += wt;
                            H.at<double>(j, j) += wt;
                            H.at<double>(i, j) -= wt;
                            H.at<double>(j, i) -= wt;
                            b.at<double>(i) += wt * d;
                            b.at<double>(j) -= wt * d;
                        }
                for (int i = 0; i < m; ++i) H.at<double>(i, i) += 1.0;
                if (!cv::solve(H, b, x, cv::DECOMP_CHOLESKY)) x = cv::Mat::zeros(m, 1, CV_64F);
            }
            chroma[c] = x;
        }
        for (int i = 0; i < n; ++i) {
            if (idx[i] < 0) continue;
            ImageModel& im = A.images[i];
            double g = sol.at<double>(T * idx[i]);
            for (int c = 0; c < 3; ++c) im.gain[c] = g + chroma[c].at<double>(idx[i]);
            for (int k = 0; k < kGainTerms; ++k) im.gainXY[k] = sol.at<double>(T * idx[i] + 1 + k);
        }
        for (int g = 0; g < G; ++g) {
            A.groups[g].vig1 = sol.at<double>(T * m + 2 * g);
            A.groups[g].vig2 = sol.at<double>(T * m + 2 * g + 1);
        }
        if (debugEnabled()) std::fprintf(stderr, "photometry: %zu pairs, robust scale %.3f, vignetting %.3f %.3f\n", used, scale, A.groups[0].vig1, A.groups[0].vig2);
    }
    // smooth map of the exposure the phone chose in each direction
    const int MW = 128, MH = 64;
    std::vector<double> val(MW * MH, 0), wgt(MW * MH, 0);
    std::vector<cv::Vec3d> dir(MW * MH);
    double sum = 0, sw = 0;
    for (int y = 0; y < MH; ++y)
        for (int x = 0; x < MW; ++x) {
            double lat = kPi / 2 - (y + 0.5) / MH * kPi;
            cv::Vec3d d = sphereDir((x + 0.5) / MW * 2 * kPi - kPi, lat);
            int k = y * MW + x;
            dir[k] = d;
            for (int i = 0; i < n; ++i) {
                if (idx[i] < 0) continue;
                const ImageModel& im = A.images[i];
                cv::Point2d p;
                if (!worldToImage(A, i, d, p) || !inside(p, im.width, im.height)) continue;
                double u = 2 * p.x / (im.width - 1) - 1, v = 2 * p.y / (im.height - 1) - 1;
                double q = (1 - u * u) * (1 - v * v) + 1e-3;
                q *= q * std::cos(lat);
                val[k] += q * (0.2 * im.gain[0] + 0.5 * im.gain[1] + 0.3 * im.gain[2]);
                wgt[k] += q;
            }
            sum += val[k];
            sw += wgt[k];
        }
    A.expoMean = sw > 0 ? sum / sw : 0;
    A.expoMap = cv::Mat(MH, MW, CV_32F);
    const double s2 = 2 * (11 * kDeg) * (11 * kDeg);
    cv::parallel_for_(cv::Range(0, MW * MH), [&](const cv::Range& rg) {
        for (int k = rg.start; k < rg.end; ++k) {
            double a = 0, b = 0;
            for (int q = 0; q < MW * MH; ++q) {
                if (wgt[q] <= 0) continue;
                double c = 2 - 2 * dir[k].dot(dir[q]);   // ~ squared angle
                double g = std::exp(-c / s2);
                a += g * val[q];
                b += g * wgt[q];
            }
            A.expoMap.at<float>(k / MW, k % MW) = (float)(b > 1e-9 ? a / b : A.expoMean);
        }
    });
}

}  // namespace spherescan
