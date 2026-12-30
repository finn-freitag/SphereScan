// Local alignment. Photos taken by hand never share exactly one viewpoint, so
// near things shift between photos (parallax). Every overlap is compared with
// dense optical flow; a smooth warp per photo then brings all of them together.
#include <opencv2/imgproc.hpp>
#include <opencv2/video/tracking.hpp>

#include <cstdio>
#include <tuple>

#include "model.hpp"
#include "lsq.hpp"

namespace spherescan {

namespace {

struct FlowPair {
    int i, j;
    std::vector<cv::Point2d> a, b;   // full resolution pixels showing the same thing
};

constexpr int kGrid = 14;            // warp nodes along the longer side

void nodeGrid(const ImageModel& im, int& gx, int& gy) {
    int s = std::min(im.width, im.height), l = std::max(im.width, im.height);
    int shortN = std::max(4, (int)std::lround(double(kGrid) * s / l));
    gx = im.width >= im.height ? kGrid : shortN;
    gy = im.width >= im.height ? shortN : kGrid;
}

void compareOverlap(const Alignment& A, const std::vector<WorkImage>& w, FlowPair& fp) {
    const int i = fp.i, j = fp.j;
    const cv::Mat &gi = w[i].gray, &gj = w[j].gray;
    const int S = 8, cw = gi.cols / S + 2, ch = gi.rows / S + 2;
    cv::Mat cx(ch, cw, CV_32F), cy(ch, cw, CV_32F);
    const ImageModel &a = A.images[i], &b = A.images[j];
    const Lens &la = A.grp(i).lens, &lb = A.grp(j).lens;
    const bool warped = !a.warpX.empty() && !b.warpX.empty();
    cv::Matx33d R = b.R.t() * a.R;
    for (int y = 0; y < ch; ++y)
        for (int x = 0; x < cw; ++x) {
            cv::Point2d q, p = toFull({double(x * S), double(y * S)}, w[i].scale);
            if (warped) worldToImage(A, j, imageToWorld(A, i, p), q);
            else lb.project(R * la.unproject(p, a.fs), b.fs, q);
            q = toSmall(q, w[j].scale);
            cx.at<float>(y, x) = (float)q.x;
            cy.at<float>(y, x) = (float)q.y;
        }
    // node x sits at pixel x * S: plain bilinear interpolation between the nodes
    cv::Mat mx(gi.size(), CV_32F), my(gi.size(), CV_32F);
    for (int y = 0; y < gi.rows; ++y) {
        int y0 = y / S;
        float v = float(y - y0 * S) / S;
        for (int x = 0; x < gi.cols; ++x) {
            int x0 = x / S;
            float u = float(x - x0 * S) / S;
            auto lerp = [&](const cv::Mat& m) {
                const float *p = m.ptr<float>(y0) + x0, *q = m.ptr<float>(y0 + 1) + x0;
                return (1 - v) * ((1 - u) * p[0] + u * p[1]) + v * ((1 - u) * q[0] + u * q[1]);
            };
            mx.at<float>(y, x) = lerp(cx);
            my.at<float>(y, x) = lerp(cy);
        }
    }
    cv::Mat valid = (mx >= 2) & (my >= 2) & (mx <= gj.cols - 3) & (my <= gj.rows - 3);
    cv::Rect bb = cv::boundingRect(valid);
    if (bb.width < 40 || bb.height < 40 || cv::countNonZero(valid) < 3000) return;
    cv::Mat J, I = gi(bb).clone(), V = valid(bb);
    cv::remap(gj, J, mx(bb), my(bb), cv::INTER_LINEAR, cv::BORDER_REPLICATE);
    // same brightness and contrast, then fill the part outside photo j with photo i (flow 0)
    cv::Scalar mi, si, mj, sj;
    cv::meanStdDev(I, mi, si, V);
    cv::meanStdDev(J, mj, sj, V);
    double gain = si[0] / std::max(1.0, sj[0]);
    J.convertTo(J, CV_8U, gain, mi[0] - gain * mj[0]);
    I.copyTo(J, ~V);
    auto dis = cv::DISOpticalFlow::create(cv::DISOpticalFlow::PRESET_MEDIUM);
    cv::Mat f, r;
    dis->calc(I, J, f);
    dis->calc(J, I, r);
    cv::Mat If, gx, gy, xx, yy, xy;
    I.convertTo(If, CV_32F);
    cv::Sobel(If, gx, CV_32F, 1, 0, 3, 1.0 / 8);
    cv::Sobel(If, gy, CV_32F, 0, 1, 3, 1.0 / 8);
    cv::boxFilter(gx.mul(gx), xx, CV_32F, {11, 11});
    cv::boxFilter(gy.mul(gy), yy, CV_32F, {11, 11});
    cv::boxFilter(gx.mul(gy), xy, CV_32F, {11, 11});
    const int step = 10;
    const double maxShift = 0.09 * std::max(gi.cols, gi.rows);
    for (int y = step / 2; y < I.rows; y += step)
        for (int x = step / 2; x < I.cols; x += step) {
            if (!V.at<uchar>(y, x)) continue;
            // texture in both directions, otherwise the flow is guessed
            float sxx = xx.at<float>(y, x), syy = yy.at<float>(y, x), sxy = xy.at<float>(y, x);
            float ev = 0.5f * (sxx + syy) - std::sqrt(0.25f * (sxx - syy) * (sxx - syy) + sxy * sxy);
            if (ev < 1.0f) continue;
            cv::Point2f d = f.at<cv::Point2f>(y, x);
            float qx = x + d.x, qy = y + d.y;
            if (std::hypot(d.x, d.y) > maxShift || qx < 0 || qy < 0 || qx > I.cols - 1 || qy > I.rows - 1) continue;
            int ix = (int)std::lround(qx), iy = (int)std::lround(qy);
            if (!V.at<uchar>(iy, ix)) continue;
            cv::Point2f e = r.at<cv::Point2f>(iy, ix);
            if (std::hypot(d.x + e.x, d.y + e.y) > 0.8) continue;
            // position in photo j through the same map
            int px = bb.x + std::min((int)qx, I.cols - 2), py = bb.y + std::min((int)qy, I.rows - 2);
            float u = bb.x + qx - px, v = bb.y + qy - py;
            auto lerp = [&](const cv::Mat& m) {
                return (1 - v) * ((1 - u) * m.at<float>(py, px) + u * m.at<float>(py, px + 1)) +
                       v * ((1 - u) * m.at<float>(py + 1, px) + u * m.at<float>(py + 1, px + 1));
            };
            fp.a.push_back(toFull({double(bb.x + x), double(bb.y + y)}, w[i].scale));
            fp.b.push_back(toFull({lerp(mx), lerp(my)}, w[j].scale));
        }
}

}  // namespace

double alignLocally(Alignment& A, const std::vector<WorkImage>& w, const AnalyzeOptions&, const Tick& tick) {
    const int n = (int)A.images.size();
    std::vector<FlowPair> fps;
    for (int i = 0; i < n; ++i)
        for (int j = i + 1; j < n; ++j) {
            if (!A.images[i].used || !A.images[j].used || !A.images[i].visual || !A.images[j].visual) continue;
            const ImageModel& b = A.images[j];
            int in = 0;
            for (int y = 0; y < 10; ++y)
                for (int x = 0; x < 10; ++x) {
                    cv::Point2d p;
                    cv::Vec3d d = b.R * A.grp(j).lens.unproject({(x + 0.5) / 10 * b.width, (y + 0.5) / 10 * b.height}, b.fs);
                    if (worldToImage(A, i, d, p) && inside(p, A.images[i].width, A.images[i].height)) ++in;
                }
            if (in >= 4) fps.push_back({i, j, {}, {}});
        }
    const int chunk = std::max(1, resolveThreads(0));
    auto compare = [&](double lo, double hi) {
        for (size_t k = 0; k < fps.size(); k += chunk) {
            if (tick) tick(lo + (hi - lo) * k / fps.size());
            cv::parallel_for_(cv::Range((int)k, (int)std::min(fps.size(), k + chunk)), [&](const cv::Range& rg) {
                for (int q = rg.start; q < rg.end; ++q) {
                    fps[q].a.clear();
                    fps[q].b.clear();
                    compareOverlap(A, w, fps[q]);
                }
            });
        }
    };
    // unknowns: warp vectors of all nodes; u_i = ideal position of photo pixel p = p - warp(p) * f
    std::vector<int> base(n, -1);
    int nodes = 0;
    for (int i = 0; i < n; ++i)
        if (A.images[i].used) {
            int gx, gy;
            nodeGrid(A.images[i], gx, gy);
            A.images[i].warpX = cv::Mat::zeros(gy, gx, CV_32F);
            A.images[i].warpY = cv::Mat::zeros(gy, gx, CV_32F);
            base[i] = nodes;
            nodes += gx * gy;
        }
    if (!nodes) return 0;
    struct Row {
        int i, j;
        int ni[4], nj[4];
        double wi[4], wj[4];
        cv::Matx22d Jm;      // d(position in j) / d(position in i), both in units of f
        cv::Vec2d r;         // mismatch in photo j, units of f
    };
    std::vector<double> x(2 * nodes, 0.0);
    double after = 0;
    // With parallax a second comparison, starting from the first correction, finds many more and better points.
    for (int pass = 0; pass < 2; ++pass) {
    compare(pass ? 0.5 : 0, pass ? 0.92 : 0.45);
    std::vector<Row> rows;
    for (auto& fp : fps) {
        const ImageModel &a = A.images[fp.i], &b = A.images[fp.j];
        const Lens &la = A.grp(fp.i).lens, &lb = A.grp(fp.j).lens;
        cv::Matx33d R = b.R.t() * a.R;
        auto T = [&](const cv::Point2d& p, cv::Point2d& q) { return lb.project(R * la.unproject(p, a.fs), b.fs, q); };
        auto weights = [&](const ImageModel& im, int bs, const cv::Point2d& p, int* id, double* wt) {
            const int gx = im.warpX.cols, gy = im.warpX.rows;
            double x = std::min(std::max(p.x / (im.width - 1), 0.0), 1.0) * (gx - 1), y = std::min(std::max(p.y / (im.height - 1), 0.0), 1.0) * (gy - 1);
            int x0 = std::min((int)x, gx - 2), y0 = std::min((int)y, gy - 2);
            double u = x - x0, v = y - y0;
            id[0] = bs + y0 * gx + x0;
            id[1] = id[0] + 1;
            id[2] = id[0] + gx;
            id[3] = id[2] + 1;
            wt[0] = (1 - u) * (1 - v);
            wt[1] = u * (1 - v);
            wt[2] = (1 - u) * v;
            wt[3] = u * v;
        };
        for (size_t k = 0; k < fp.a.size(); ++k) {
            Row r;
            r.i = fp.i;
            r.j = fp.j;
            cv::Point2d q, qx, qy;
            const double h = 2;
            if (!T(fp.a[k], q) || !T(fp.a[k] + cv::Point2d(h, 0), qx) || !T(fp.a[k] + cv::Point2d(0, h), qy)) continue;
            const double s = la.f / lb.f / h;
            r.Jm = cv::Matx22d((qx.x - q.x) * s, (qy.x - q.x) * s, (qx.y - q.y) * s, (qy.y - q.y) * s);
            r.r = {(q.x - fp.b[k].x) / lb.f, (q.y - fp.b[k].y) / lb.f};
            weights(a, base[fp.i], fp.a[k], r.ni, r.wi);
            weights(b, base[fp.j], fp.b[k], r.nj, r.wj);
            rows.push_back(r);
        }
    }
    // mismatch after warping: r - Jm * warp_i(p) + warp_j(q)
    auto mismatch = [&](const Row& r) {
        cv::Vec2d wi(0, 0), wj(0, 0);
        for (int q = 0; q < 4; ++q) {
            wi += cv::Vec2d(x[2 * r.ni[q]], x[2 * r.ni[q] + 1]) * r.wi[q];
            wj += cv::Vec2d(x[2 * r.nj[q]], x[2 * r.nj[q] + 1]) * r.wj[q];
        }
        return r.r - r.Jm * wi + wj;
    };
    auto median = [&] {
        std::vector<double> e;
        for (auto& r : rows) e.push_back(cv::norm(mismatch(r)));
        if (e.empty()) return 0.0;
        std::nth_element(e.begin(), e.begin() + e.size() / 2, e.end());
        return e[e.size() / 2];
    };
    const std::vector<double> x0 = x;
    std::fill(x.begin(), x.end(), 0.0);
    const double before = median();
    x = x0;
    const double lSmooth = 6.0, lFirst = 0.15, lZero = 0.02;
    LeastSquares ls(2 * nodes);
    for (auto& r : rows)
        for (int d = 0; d < 2; ++d) {
            for (int q = 0; q < 4; ++q) {
                ls.entry(2 * r.ni[q], r.Jm(d, 0) * r.wi[q]);
                ls.entry(2 * r.ni[q] + 1, r.Jm(d, 1) * r.wi[q]);
                ls.entry(2 * r.nj[q] + d, -r.wj[q]);
            }
            ls.finishRow(r.r[d]);
        }
    for (int i = 0; i < n; ++i) {   // smooth, and not larger than necessary
        if (base[i] < 0) continue;
        const int gx = A.images[i].warpX.cols, gy = A.images[i].warpX.rows;
        auto reg = [&](std::initializer_list<std::tuple<int, int, double>> t, int d, double l) {
            for (auto& [xx, yy, v] : t) ls.entry(2 * (base[i] + yy * gx + xx) + d, v * std::sqrt(l));
            ls.finishRow(0);
        };
        for (int d = 0; d < 2; ++d)
            for (int y = 0; y < gy; ++y)
                for (int q = 0; q < gx; ++q) {
                    reg({{q, y, 1.0}}, d, lZero);
                    if (q + 1 < gx) reg({{q, y, -1.0}, {q + 1, y, 1.0}}, d, lFirst);
                    if (y + 1 < gy) reg({{q, y, -1.0}, {q, y + 1, 1.0}}, d, lFirst);
                    if (q + 2 < gx) reg({{q, y, 1.0}, {q + 1, y, -2.0}, {q + 2, y, 1.0}}, d, lSmooth);
                    if (y + 2 < gy) reg({{q, y, 1.0}, {q, y + 1, -2.0}, {q, y + 2, 1.0}}, d, lSmooth);
                    if (q + 1 < gx && y + 1 < gy)
                        reg({{q, y, 1.0}, {q + 1, y, -1.0}, {q, y + 1, -1.0}, {q + 1, y + 1, 1.0}}, d, 2 * lSmooth);
                }
    }
    double c = std::max(4 * (pass ? median() : before), 0.006);
    for (int it = 0; it < 6 && !rows.empty(); ++it) {
        std::vector<double> wt(2 * rows.size());
        for (size_t k = 0; k < rows.size(); ++k) {
            cv::Vec2d e = mismatch(rows[k]);
            double v = 1 / (1 + e.dot(e) / (c * c));
            wt[2 * k] = wt[2 * k + 1] = v * v;   // things that really moved must not bend the photo
        }
        ls.solve(wt, x, 400, 1e-10);
        c = std::max(3 * median(), 0.002);
        if (tick) tick(pass ? 0.92 + 0.08 * (it + 1) / 6 : 0.45 + 0.05 * (it + 1) / 6);
    }
    double largest = 0;
    for (int i = 0; i < n; ++i) {
        if (base[i] < 0) continue;
        ImageModel& im = A.images[i];
        for (int k = 0; k < (int)im.warpX.total(); ++k) {
            im.warpX.ptr<float>()[k] = (float)x[2 * (base[i] + k)];
            im.warpY.ptr<float>()[k] = (float)x[2 * (base[i] + k) + 1];
            largest = std::max(largest, std::hypot(x[2 * (base[i] + k)], x[2 * (base[i] + k) + 1]));
        }
    }
    after = median();
    if (debugEnabled())
        std::fprintf(stderr, "local: %zu overlaps, %zu points, median %.3f -> %.3f deg, largest warp %.2f deg\n", fps.size(),
                     rows.size(), before / kDeg, after / kDeg, largest / kDeg);
    if (before < 0.03 * kDeg) break;   // practically no parallax
    }
    return after;
}

}  // namespace spherescan
