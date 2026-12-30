// Seams: decides which photo is shown where. A graph cut puts the borders
// where neighbouring photos look the same, so people and cars that moved are
// shown completely or not at all, and parallax jumps are avoided.
#include <opencv2/imgproc.hpp>
#include <opencv2/imgproc/detail/gcgraph.hpp>

#include <cstdio>

#include "model.hpp"

namespace spherescan {

namespace {

struct Layer {            // photo projected onto the (small) panorama
    int x0 = 0, y0 = 0;   // x0 may be anywhere, columns wrap around
    cv::Mat img;          // CV_32FC3 display values
    cv::Mat cost;         // CV_32F data cost, < 0 = photo does not reach here
};

}  // namespace

void findSeams(Alignment& A, const std::vector<WorkImage>& w, const AnalyzeOptions& o, const Tick& tick) {
    const int n = (int)A.images.size(), W = o.seamWidth & ~1, H = W / 2;
    std::vector<Layer> L(n);
    double sharpBest = 1e-9;
    std::vector<double> sh;
    for (int i = 0; i < n; ++i)
        if (A.images[i].used) sh.push_back(w[i].sharp);
    if (!sh.empty()) {
        std::nth_element(sh.begin(), sh.begin() + sh.size() / 2, sh.end());
        sharpBest = sh[sh.size() / 2];
    }
    std::vector<double> cosLat(H);
    for (int y = 0; y < H; ++y) cosLat[y] = std::cos(kPi / 2 - (y + 0.5) / H * kPi);
    auto dirOf = [&](int x, int y) { return sphereDir((x + 0.5) / W * 2 * kPi - kPi, kPi / 2 - (y + 0.5) / H * kPi); };
    cv::parallel_for_(cv::Range(0, n), [&](const cv::Range& rg) {
        for (int i = rg.start; i < rg.end; ++i) {
            ImageModel& im = A.images[i];
            if (!im.used) continue;
            const Lens& l = A.grp(i).lens;
            im.sharp = std::min(1.0, w[i].sharp / sharpBest);
            // bounding box from a cap around the optical axis
            double rad = 0;
            for (int k = 0; k < 4; ++k)
                rad = std::max(rad, angleBetween(l.unproject({(k & 1) * (im.width - 1.0), (k >> 1) * (im.height - 1.0)}, im.fs), {0, 0, 1}));
            rad += 3 * kDeg;
            double lat = latOf(im.axis()), lon = lonOf(im.axis());
            int y0 = std::max(0, (int)std::floor((kPi / 2 - lat - rad) / kPi * H)), y1 = std::min(H, (int)std::ceil((kPi / 2 - lat + rad) / kPi * H));
            double hw = std::abs(lat) + rad >= kPi / 2 - 0.02 ? kPi : std::asin(std::min(1.0, std::sin(rad) / std::cos(lat)));
            int xw = std::min(W, 2 * (int)std::ceil(hw / (2 * kPi) * W) + 2);
            int x0 = xw == W ? 0 : (int)std::floor((lon + kPi) / (2 * kPi) * W) - xw / 2;
            Layer& a = L[i];
            a.x0 = x0;
            a.y0 = y0;
            a.img = cv::Mat::zeros(y1 - y0, xw, CV_32FC3);
            a.cost = cv::Mat(y1 - y0, xw, CV_32F, cv::Scalar(-1));
            const float* lut = lutToLinear();
            // detail finer than the seam panorama only disturbs the comparison
            cv::Mat src;
            double ratio = l.f / w[i].scale / (W / (2 * kPi));
            if (ratio > 1.2) cv::GaussianBlur(w[i].color, src, {0, 0}, 0.45 * ratio);
            else src = w[i].color;
            const double corner2 = 0.25 * (double(im.width) * im.width + double(im.height) * im.height);
            for (int y = 0; y < a.img.rows; ++y)
                for (int x = 0; x < xw; ++x) {
                    cv::Vec3d d = dirOf(x0 + x, y0 + y);
                    cv::Point2d p;
                    if (!worldToImage(A, i, d, p) || !inside(p, im.width, im.height, 0.004 * im.width)) continue;
                    cv::Point2d s = toSmall(p, w[i].scale);
                    int sx = std::min(std::max((int)s.x, 0), src.cols - 2), sy = std::min(std::max((int)s.y, 0), src.rows - 2);
                    float u = (float)std::min(std::max(s.x - sx, 0.0), 1.0), v = (float)std::min(std::max(s.y - sy, 0.0), 1.0);
                    const cv::Vec3b *r0 = src.ptr<cv::Vec3b>(sy) + sx, *r1 = src.ptr<cv::Vec3b>(sy + 1) + sx;
                    double expo = exposureAt(A, d, 0.9) - spatialGain(A, i, p);
                    cv::Vec3f c;
                    int mx = 0;
                    for (int k = 0; k < 3; ++k) {
                        float z = (1 - v) * ((1 - u) * r0[0][k] + u * r0[1][k]) + v * ((1 - u) * r1[0][k] + u * r1[1][k]);
                        mx = std::max(mx, (int)z);
                        c[k] = toDisplay(lut[cv::saturate_cast<uchar>(z)] * (float)std::exp(expo - im.gain[k]));
                    }
                    a.img.at<cv::Vec3f>(y, x) = c;
                    double dx = p.x - 0.5 * im.width, dy = p.y - 0.5 * im.height, r2 = (dx * dx + dy * dy) / corner2;
                    double cost = 0.05 * r2 + 0.10 * (1 - im.sharp);
                    if (mx >= 250) cost += 0.12;                  // another photo may show detail here
                    if (!im.visual) cost += 0.5;                  // position known less precisely
                    double border = std::min({p.x, p.y, im.width - 1 - p.x, im.height - 1 - p.y}) / im.width;
                    if (border < 0.03) cost += 0.3 * (1 - border / 0.03);
                    a.cost.at<float>(y, x) = (float)cost;
                }
        }
    });
    if (tick) tick(0.15);

    auto col = [&](const Layer& a, int x) {
        int c = (x - a.x0) % W;
        return c < 0 ? c + W : c;
    };
    auto costAt = [&](int i, int x, int y) -> float {
        const Layer& a = L[i];
        int c = col(a, x), r = y - a.y0;
        return c < a.cost.cols && r >= 0 && r < a.cost.rows ? a.cost.at<float>(r, c) : -1.f;
    };
    auto colorAt = [&](int i, int x, int y) -> const cv::Vec3f& { return L[i].img.at<cv::Vec3f>(y - L[i].y0, col(L[i], x)); };

    cv::Mat label(H, W, CV_16S, cv::Scalar(-1));
    cv::Mat bestCost(H, W, CV_32F, cv::Scalar(1e9));
    for (int i = 0; i < n; ++i) {
        const Layer& a = L[i];
        for (int y = 0; y < a.cost.rows; ++y)
            for (int x = 0; x < a.cost.cols; ++x) {
                float c = a.cost.at<float>(y, x);
                int X = ((a.x0 + x) % W + W) % W, Y = a.y0 + y;
                if (c >= 0 && c < bestCost.at<float>(Y, X)) {
                    bestCost.at<float>(Y, X) = c;
                    label.at<short>(Y, X) = (short)i;
                }
            }
    }
    double cov = 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            if (label.at<short>(y, x) >= 0) cov += cosLat[y];
    A.coverage = cov * kPi / 2 / (double(H) * W);

    // difference of two photos at a pixel; missing coverage is expensive to touch
    auto diff = [&](int a, int b, int x, int y) -> float {
        if (costAt(a, x, y) < 0 || costAt(b, x, y) < 0) return 1.0f;
        const cv::Vec3f &p = colorAt(a, x, y), &q = colorAt(b, x, y);
        float d = std::abs(p[0] - q[0]) + std::abs(p[1] - q[1]) + std::abs(p[2] - q[2]);
        return std::min(1.0f, 1.6f * d);
    };
    const double kPair = 1.0, kLen = 0.015, kData = 0.12 * 1536.0 / W;
    const int sweeps = 2;
    int step = 0, steps = 0;
    for (auto& im : A.images) steps += im.used;
    for (int s = 0; s < sweeps; ++s) {
        int changed = 0;
        for (int al = 0; al < n; ++al) {
            if (!A.images[al].used) continue;
            if (tick) tick(0.15 + 0.8 * (step++) / (sweeps * steps));
            const Layer& a = L[al];
            const int aw = a.cost.cols, ah = a.cost.rows;
            cv::Mat node(ah, aw, CV_32S, cv::Scalar(-1));
            int cnt = 0;
            for (int y = 0; y < ah; ++y)
                for (int x = 0; x < aw; ++x)
                    if (a.cost.at<float>(y, x) >= 0 && label.at<short>(a.y0 + y, ((a.x0 + x) % W + W) % W) != al) node.at<int>(y, x) = cnt++;
            if (!cnt) continue;
            cv::detail::GCGraph<double> g(cnt, 4 * cnt);
            for (int k = 0; k < cnt; ++k) g.addVtx();
            // source side = keep the label, sink side = switch to this photo
            for (int y = 0; y < ah; ++y)
                for (int x = 0; x < aw; ++x) {
                    int k = node.at<int>(y, x);
                    if (k < 0) continue;
                    int X = ((a.x0 + x) % W + W) % W, Y = a.y0 + y, lp = label.at<short>(Y, X);
                    double keep = kData * costAt(lp, X, Y) * cosLat[Y], take = kData * a.cost.at<float>(y, x) * cosLat[Y];
                    for (int d = 0; d < 4; ++d) {
                        int xx = X + (d == 0) - (d == 1), yy = Y + (d == 2) - (d == 3);
                        if (yy < 0 || yy >= H) continue;
                        xx = (xx + W) % W;
                        int lq = label.at<short>(yy, xx);
                        if (lq < 0) continue;
                        // a border between columns runs vertically and has the full length, one between rows shrinks to the poles
                        double len = d < 2 ? 1.0 : 0.5 * (cosLat[Y] + cosLat[yy]);
                        auto V = [&](int l1, int l2) {
                            return l1 == l2 ? 0.0 : len * (kLen + kPair * (diff(l1, l2, X, Y) + diff(l1, l2, xx, yy)));
                        };
                        int c2 = col(a, xx), r2 = yy - a.y0;
                        int q = c2 < aw && r2 >= 0 && r2 < ah ? node.at<int>(r2, c2) : -1;
                        if (q < 0) {   // neighbour is fixed (it already shows this photo, or lies outside of it)
                            keep += V(lp, lq);
                            take += V(al, lq);
                        } else if (d == 0 || d == 2) {
                            double E00 = V(lp, lq), E01 = V(lp, al), E10 = V(al, lq);
                            if (E00 > E01 + E10) E00 = E01 + E10;   // keep the cut solvable
                            // E = E00 + (E10 - E00) xp + ... decomposed into terminal and edge weights
                            double cap = E01 + E10 - E00;
                            // xp: 0 keep, 1 take
                            take += E10 - E00;                      // cost of xp = 1
                            double tq = -E10;                       // cost of xq = 1 relative to xq = 0
                            // edge pays when xp = 0 and xq = 1
                            g.addEdges(k, q, cap, 0);
                            g.addTermWeights(q, std::max(0.0, tq), std::max(0.0, -tq));
                            (void)E01;
                        }
                    }
                    // source weight is paid when the node ends on the sink side
                    double t = take - keep;
                    g.addTermWeights(k, std::max(0.0, t), std::max(0.0, -t));
                }
            g.maxFlow();
            for (int y = 0; y < ah; ++y)
                for (int x = 0; x < aw; ++x) {
                    int k = node.at<int>(y, x);
                    if (k >= 0 && !g.inSourceSegment(k)) {
                        label.at<short>(a.y0 + y, ((a.x0 + x) % W + W) % W) = (short)al;
                        ++changed;
                    }
                }
        }
        if (debugEnabled()) std::fprintf(stderr, "seams: sweep %d, %d pixels changed\n", s, changed);
        if (changed < W * H / 2000) break;
    }

    // continue the labels a little into empty areas, the exact border is found when rendering
    for (int it = 0; it < 3; ++it) {
        cv::Mat src = label.clone();
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x)
                if (src.at<short>(y, x) < 0)
                    for (int d = 0; d < 4; ++d) {
                        int yy = y + (d == 2) - (d == 3), xx = (x + (d == 0) - (d == 1) + W) % W;
                        if (yy >= 0 && yy < H && src.at<short>(yy, xx) >= 0) {
                            label.at<short>(y, x) = src.at<short>(yy, xx);
                            break;
                        }
                    }
    }
    if (debugEnabled()) {
        cv::Mat vis(H, W, CV_8UC3, cv::Scalar(0, 0, 0));
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                int l = label.at<short>(y, x);
                if (l < 0 || costAt(l, x, y) < 0) continue;
                cv::Vec3f c = colorAt(l, x, y) * 255.f;
                bool e = (x + 1 < W && label.at<short>(y, x + 1) != l) || (y + 1 < H && label.at<short>(y + 1, x) != l);
                vis.at<cv::Vec3b>(y, x) = e ? cv::Vec3b(0, 0, 255) : cv::Vec3b(cv::saturate_cast<uchar>(c[0]), cv::saturate_cast<uchar>(c[1]), cv::saturate_cast<uchar>(c[2]));
            }
        debugImage("seams.jpg", vis);
    }
    // mask of each photo in its own pixels: independent of how the panorama is turned later
    cv::parallel_for_(cv::Range(0, n), [&](const cv::Range& rg) {
        for (int i = rg.start; i < rg.end; ++i) {
            ImageModel& im = A.images[i];
            im.mask.release();
            if (!im.used) continue;
            const double k = std::min(1.0, 1.5 * W / (2 * kPi) / A.grp(i).lens.f);
            int mw = std::max(16, (int)std::lround(im.width * k)), mh = std::max(16, (int)std::lround(im.height * k));
            im.mask = cv::Mat::zeros(mh, mw, CV_8U);
            for (int y = 0; y < mh; ++y)
                for (int x = 0; x < mw; ++x) {
                    cv::Vec3d d = imageToWorld(A, i, {(x + 0.5) * im.width / mw - 0.5, (y + 0.5) * im.height / mh - 0.5});
                    double u = (lonOf(d) + kPi) / (2 * kPi) * W - 0.5, v = (kPi / 2 - latOf(d)) / kPi * H - 0.5;
                    int x0 = (int)std::floor(u), y0 = (int)std::floor(v);
                    double a = u - x0, b = v - y0, s = 0;
                    for (int q = 0; q < 4; ++q) {
                        int xx = ((x0 + (q & 1)) % W + W) % W, yy = std::min(std::max(y0 + (q >> 1), 0), H - 1);
                        if (label.at<short>(yy, xx) == i) s += ((q & 1) ? a : 1 - a) * ((q >> 1) ? b : 1 - b);
                    }
                    im.mask.at<uchar>(y, x) = cv::saturate_cast<uchar>(s * 255);
                }
            cv::GaussianBlur(im.mask, im.mask, {5, 5}, 1.2);
        }
    });
    if (tick) tick(1.0);
}

}  // namespace spherescan
