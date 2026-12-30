// Photo loading, features, matching and the first estimate of the rotations.
#include <opencv2/features2d.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <cstdio>
#include <queue>
#include <random>

#include "model.hpp"
#include "parallel.hpp"

namespace spherescan {

namespace {

// RootSIFT descriptors, strongest features spread evenly over the photo.
void features(const cv::Mat& gray, int maxFeatures, std::vector<cv::Point2f>& pts, cv::Mat& desc) {
    auto sift = cv::SIFT::create(0, 3, 0.008, 12, 1.6);
    std::vector<cv::KeyPoint> kp;
    sift->detect(gray, kp);
    // plain floors, walls and ceilings: faint structure is better than none
    if ((int)kp.size() < maxFeatures * 0.6) {
        sift = cv::SIFT::create(0, 3, 0.0025, 12, 1.6);
        sift->detect(gray, kp);
    }
    const int GX = 10, GY = std::max(1, (int)std::lround(10.0 * gray.rows / gray.cols));
    std::vector<std::vector<int>> cell(GX * GY);
    for (int i = 0; i < (int)kp.size(); ++i) {
        int cx = std::min(GX - 1, int(kp[i].pt.x * GX / gray.cols)), cy = std::min(GY - 1, int(kp[i].pt.y * GY / gray.rows));
        cell[cy * GX + cx].push_back(i);
    }
    for (auto& c : cell)
        std::sort(c.begin(), c.end(), [&](int a, int b) { return kp[a].response > kp[b].response; });
    std::vector<cv::KeyPoint> sel;
    for (size_t r = 0; (int)sel.size() < maxFeatures; ++r) {
        bool any = false;
        for (auto& c : cell)
            if (r < c.size()) {
                sel.push_back(kp[c[r]]);
                any = true;
            }
        if (!any) break;
    }
    if ((int)sel.size() > maxFeatures) sel.resize(maxFeatures);
    cv::Mat d;
    if (!sel.empty()) sift->compute(gray, sel, d);
    desc.create((int)sel.size(), 128, CV_8U);
    pts.clear();
    for (int i = 0; i < (int)sel.size(); ++i) {
        pts.push_back(sel[i].pt);
        const float* s = d.ptr<float>(i);
        float n = 1e-6f;
        for (int k = 0; k < 128; ++k) n += s[k];
        uchar* o = desc.ptr<uchar>(i);
        for (int k = 0; k < 128; ++k) o[k] = cv::saturate_cast<uchar>(512.f * std::sqrt(s[k] / n));
    }
}

inline int descDist(const uchar* a, const uchar* b) {
    int s = 0;
    for (int k = 0; k < 128; ++k) {
        int d = int(a[k]) - int(b[k]);
        s += d * d;
    }
    return s;
}

// Rotation B -> A from two direction pairs
cv::Matx33d fromTwo(const cv::Vec3d& a1, const cv::Vec3d& a2, const cv::Vec3d& b1, const cv::Vec3d& b2) {
    auto frame = [](const cv::Vec3d& u, const cv::Vec3d& v) {
        cv::Vec3d x = unit(u + v), z = unit(u.cross(v)), y = z.cross(x);
        return cv::Matx33d(x[0], y[0], z[0], x[1], y[1], z[1], x[2], y[2], z[2]);
    };
    return frame(a1, a2) * frame(b1, b2).t();
}

struct RotFit {
    cv::Matx33d R = cv::Matx33d::eye();
    int inliers = 0;
    double score = 0;
};

// Robust rotation b -> a. Hand-held photos have parallax: the score prefers
// tight agreement, but directions within `loose` still count a little.
RotFit fitRotation(const std::vector<cv::Vec3d>& a, const std::vector<cv::Vec3d>& b, double thr, int iterations, unsigned seed) {
    const int n = (int)a.size();
    RotFit best;
    if (n < 4) return best;
    std::mt19937 rng(seed);
    auto score = [&](const cv::Matx33d& R, int& in) {
        double s = 0;
        in = 0;
        for (int k = 0; k < n; ++k) {
            double e2 = cv::norm(a[k] - R * b[k], cv::NORM_L2SQR) / (thr * thr);
            if (e2 < 1) {
                s += 1 - e2;
                ++in;
            }
        }
        return s;
    };
    for (int it = 0; it < iterations; ++it) {
        int i = rng() % n, j = rng() % n;
        if (i == j) continue;
        double da = angleBetween(a[i], a[j]), db = angleBetween(b[i], b[j]);
        if (da < 2 * kDeg || std::abs(da - db) > 2 * thr) continue;
        cv::Matx33d R = fromTwo(a[i], a[j], b[i], b[j]);
        int in;
        double s = score(R, in);
        if (s > best.score) best = {R, in, s};
    }
    for (int it = 0; it < 5 && best.inliers >= 4; ++it) {   // refine with all inliers
        cv::Matx33d M = cv::Matx33d::zeros();
        for (int k = 0; k < n; ++k) {
            double e2 = cv::norm(a[k] - best.R * b[k], cv::NORM_L2SQR) / (thr * thr);
            if (e2 >= 1) continue;
            double w = 1 - e2;
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c) M(r, c) += w * a[k][r] * b[k][c];
        }
        cv::Matx33d R = nearestRotation(M);
        int in;
        double s = score(R, in);
        if (s <= best.score) break;
        best = {R, in, s};
    }
    return best;
}

// fraction of photo j that shows something also seen in photo i, for given rotations
double overlap(const Alignment& A, int i, int j, const cv::Matx33d& Ri, const cv::Matx33d& Rj) {
    const ImageModel &a = A.images[i], &b = A.images[j];
    const Lens &la = A.grp(i).lens, &lb = A.grp(j).lens;
    cv::Matx33d R = Ri.t() * Rj;
    int in = 0;
    const int G = 9;
    for (int y = 0; y < G; ++y)
        for (int x = 0; x < G; ++x) {
            cv::Point2d p((x + 0.5) / G * b.width, (y + 0.5) / G * b.height), q;
            if (la.project(R * lb.unproject(p, b.fs), a.fs, q) && inside(q, a.width, a.height)) ++in;
        }
    return double(in) / (G * G);
}

}  // namespace

void loadPhotos(Alignment& A, std::vector<WorkImage>& w, const AnalyzeOptions& o, const Tick& tick) {
    const int n = (int)A.images.size();
    w.assign(n, WorkImage());
    int threads = resolveThreads(o.threads);
    // SIFT needs ~250 MB per photo at 1600 px
    int par = std::max(1, std::min(threads, o.registrationMaxDim > 1300 ? 3 : 2));
    runParallel(n, par, tick, [&](int k) {
        ImageModel& im = A.images[k];
        cv::Mat img = cv::imread(im.path, cv::IMREAD_COLOR);
        if (img.empty()) return;   // reported by the caller
        im.width = img.cols;
        im.height = img.rows;
        WorkImage& wi = w[k];
        double s = std::max(1.0, double(std::max(img.cols, img.rows)) / o.registrationMaxDim);
        cv::Mat reg;
        cv::resize(img, reg, cv::Size((int)std::lround(img.cols / s), (int)std::lround(img.rows / s)), 0, 0, cv::INTER_AREA);
        double ss = std::max(1.0, double(std::max(img.cols, img.rows)) / 800);
        cv::resize(reg, wi.color, cv::Size((int)std::lround(img.cols / ss), (int)std::lround(img.rows / ss)), 0, 0, cv::INTER_AREA);
        wi.scale = double(img.cols) / wi.color.cols;
        cv::cvtColor(wi.color, wi.gray, cv::COLOR_BGR2GRAY);
        cv::Mat gray;
        cv::cvtColor(reg, gray, cv::COLOR_BGR2GRAY);
        // sharpness: fine detail relative to coarser detail, independent of the subject
        cv::Mat l1, l2, half;
        cv::Laplacian(gray, l1, CV_32F);
        cv::resize(gray, half, cv::Size(), 0.5, 0.5, cv::INTER_AREA);
        cv::Laplacian(half, l2, CV_32F);
        wi.sharp = cv::norm(l1, cv::NORM_L1) / l1.total() / (0.5 + cv::norm(l2, cv::NORM_L1) / l2.total());
        std::vector<cv::Point2f> pts;
        features(gray, o.maxFeatures, pts, wi.desc);
        double sx = double(img.cols) / gray.cols;
        for (auto& p : pts) {
            cv::Point2d f = toFull(p, sx);
            wi.kp.push_back(cv::Point2f((float)f.x, (float)f.y));
        }
    });
}

std::vector<Pair> matchPhotos(const Alignment& A, const std::vector<WorkImage>& w, const AnalyzeOptions& o,
                              bool refine, const Tick& tick) {
    const int n = (int)A.images.size();
    // orientation used to predict where to look: sensor first, then the current estimate
    auto known = [&](int i) { return refine ? A.images[i].used : A.images[i].hasPrior; };
    auto rot = [&](int i) { return refine ? A.images[i].R : A.images[i].prior; };
    struct Cand { int i, j; bool guided; };
    std::vector<Cand> cand;
    for (int i = 0; i < n; ++i)
        for (int j = i + 1; j < n; ++j) {
            if (w[i].desc.rows < 4 || w[j].desc.rows < 4) continue;
            if (known(i) && known(j)) {
                double ov = std::max(overlap(A, i, j, rot(i), rot(j)), overlap(A, j, i, rot(j), rot(i)));
                if (ov < (refine ? 0.04 : 0.01)) continue;
                cand.push_back({i, j, true});
            } else if (!refine)
                cand.push_back({i, j, false});
        }
    const double radius = (refine ? 3.5 : 14.0) * kDeg;
    const double thr = (refine ? 0.6 : 1.3) * kDeg;
    std::vector<Pair> out(cand.size());
    runParallel((int)cand.size(), resolveThreads(o.threads), tick, [&](int c) {
        int i = cand[c].i, j = cand[c].j;
        const WorkImage &a = w[i], &b = w[j];
        const Lens &la = A.grp(i).lens, &lb = A.grp(j).lens;
        const ImageModel &ia = A.images[i], &ib = A.images[j];
        const int na = a.desc.rows, nb = b.desc.rows;
        std::vector<cv::Vec3d> da(na), db(nb);
        for (int k = 0; k < na; ++k) da[k] = la.unproject(a.kp[k], ia.fs);
        for (int k = 0; k < nb; ++k) db[k] = lb.unproject(b.kp[k], ib.fs);
        std::vector<int> best(na, -1), d1(na, 1 << 30), d2(na, 1 << 30), rbest(nb, -1), rd(nb, 1 << 30), rd2(nb, 1 << 30);
        auto test = [&](int ka, int kb) {
            int d = descDist(a.desc.ptr<uchar>(ka), b.desc.ptr<uchar>(kb));
            // a second detection at the same place is not a competing match
            if (d < d1[ka]) {
                if (best[ka] < 0 || cv::norm(b.kp[best[ka]] - b.kp[kb]) > 4) d2[ka] = d1[ka];
                d1[ka] = d;
                best[ka] = kb;
            } else if (d < d2[ka] && cv::norm(b.kp[best[ka]] - b.kp[kb]) > 4)
                d2[ka] = d;
            if (d < rd[kb]) {
                rd2[kb] = rd[kb];
                rd[kb] = d;
                rbest[kb] = ka;
            } else if (d < rd2[kb])
                rd2[kb] = d;
        };
        if (cand[c].guided) {
            // features of b in a grid; look only around the predicted position
            const double cell = std::max(ib.width, ib.height) / 40.0;
            const int gw = int(ib.width / cell) + 1, gh = int(ib.height / cell) + 1;
            std::vector<std::vector<int>> grid(gw * gh);
            for (int k = 0; k < nb; ++k)
                grid[std::min(gh - 1, int(b.kp[k].y / cell)) * gw + std::min(gw - 1, int(b.kp[k].x / cell))].push_back(k);
            cv::Matx33d Rba = rot(j).t() * rot(i);
            const double cosR = std::cos(radius);
            for (int ka = 0; ka < na; ++ka) {
                cv::Vec3d d = Rba * da[ka];
                cv::Point2d p;
                if (!lb.project(d, ib.fs, p)) continue;
                // the image scale grows towards the corners
                double rp = lb.f * std::tan(radius) * (1 + (d[0] * d[0] + d[1] * d[1]) / (d[2] * d[2])) * 1.15;
                if (!inside(p, ib.width, ib.height, -rp)) continue;
                int x0 = std::max(0, int((p.x - rp) / cell)), x1 = std::min(gw - 1, int((p.x + rp) / cell));
                int y0 = std::max(0, int((p.y - rp) / cell)), y1 = std::min(gh - 1, int((p.y + rp) / cell));
                for (int y = y0; y <= y1; ++y)
                    for (int x = x0; x <= x1; ++x)
                        for (int kb : grid[y * gw + x])
                            if (d.dot(db[kb]) > cosR) test(ka, kb);
            }
        } else {
            for (int ka = 0; ka < na; ++ka)
                for (int kb = 0; kb < nb; ++kb) test(ka, kb);
        }
        const float ratio = refine ? 0.86f * 0.86f : 0.8f * 0.8f;
        std::vector<cv::Vec3d> va, vb;
        std::vector<Match> m;
        for (int ka = 0; ka < na; ++ka) {
            int kb = best[ka];
            if (kb < 0 || rbest[kb] != ka || d1[ka] > ratio * d2[ka] || d1[ka] > 90000) continue;
            va.push_back(da[ka]);
            vb.push_back(db[kb]);
            m.push_back({a.kp[ka], b.kp[kb], 1});
        }
        Pair p;
        p.i = i;
        p.j = j;
        RotFit f = fitRotation(va, vb, thr, 600, 17u * i + 31u * j + 5);
        // Enough agreement compared to the number of random matches (Brown & Lowe). In the second
        // pass the search area is small and known, so the number expected by chance is known too:
        // photos of plain walls and ceilings are accepted with fewer matches.
        const double chance = m.size() * (thr * thr) / (radius * radius);
        const bool enough = refine && cand[c].guided ? f.inliers >= 7 && f.inliers > 5 + 4 * chance
                                                     : f.inliers >= 10 && f.inliers > 8 + 0.25 * m.size() * (cand[c].guided ? 0.6 : 1.0);
        if (debugEnabled() && m.size() >= 12)
            std::fprintf(stderr, "  %d-%d: %zu matches, %d agree, %.1f deg from expected\n", i, j, m.size(), f.inliers,
                         cv::norm(logSO3(f.R.t() * rot(i).t() * rot(j))) / kDeg);
        if (enough) {
            bool ok = true;
            if (cand[c].guided) {
                double dev = cv::norm(logSO3(f.R.t() * rot(i).t() * rot(j)));
                // Near floors and ceilings shift by several degrees when the phone was not turned
                // exactly around the lens: believe it if nearly all matches say the same.
                const bool clear = f.inliers >= 30 && f.inliers > 0.6 * m.size();
                ok = dev < (refine ? (clear ? 7.0 : 2.5) : 16.0) * kDeg;
            }
            if (ok) {
                p.Rij = f.R;
                p.inliers = f.inliers;
                // keep parallax matches near the consensus: the robust adjustment weighs them
                for (size_t k = 0; k < m.size(); ++k)
                    if (angleBetween(va[k], f.R * vb[k]) < 1.5 * thr) p.m.push_back(m[k]);
            }
        }
        out[c] = std::move(p);
    });
    std::vector<Pair> res;
    for (auto& p : out)
        if (p.inliers) res.push_back(std::move(p));
    if (debugEnabled()) std::fprintf(stderr, "match: %zu candidates, %zu pairs\n", cand.size(), res.size());
    return res;
}

// Focal length check: the right focal length makes the overlaps rotate rigidly.
double searchFocalScale(const Alignment& A, const std::vector<Pair>& pairs0) {
    std::vector<const Pair*> ps;
    for (auto& p : pairs0) ps.push_back(&p);
    std::sort(ps.begin(), ps.end(), [](const Pair* a, const Pair* b) { return a->inliers > b->inliers; });
    if (ps.size() > 24) ps.resize(24);
    if (ps.size() < 2) return 1;
    bool known = true;
    for (auto& g : A.groups) known = known && g.knownFocal;
    double best = 1, bestScore = -1, at1 = 0;
    std::vector<double> sc;
    for (double s = known ? 0.85 : 0.45; s < (known ? 1.18 : 2.3); s *= 1.03) sc.push_back(s);
    sc.push_back(1.0);
    for (double s : sc) {
        double total = 0;
        for (auto* p : ps) {
            Lens la = A.grp(p->i).lens, lb = A.grp(p->j).lens;
            la.f *= s;
            lb.f *= s;
            std::vector<cv::Vec3d> a, b;
            for (auto& m : p->m) {
                a.push_back(la.unproject(m.a, 1));
                b.push_back(lb.unproject(m.b, 1));
            }
            // threshold in pixels, otherwise long focal lengths always win
            total += fitRotation(a, b, 0.0045 / s, 120, 7).score / std::max<size_t>(1, a.size());
        }
        if (s == 1.0) at1 = total;
        if (total > bestScore) {
            bestScore = total;
            best = s;
        }
    }
    if (debugEnabled()) std::fprintf(stderr, "focal search: x%.3f (score %.2f, at 1: %.2f)\n", best, bestScore, at1);
    // a focal length from the phone is only overruled by clear evidence (e.g. digital zoom
    // missing in the metadata); parallax also shifts the optimum a little
    if (known && (bestScore < 0.5 * ps.size() || std::abs(best - 1) < 0.04)) return 1.0;
    return bestScore > at1 * (known ? 1.15 : 1.02) ? best : 1.0;
}

void initRotations(Alignment& A, std::vector<Pair>& pairs) {
    const int n = (int)A.images.size();
    std::vector<std::vector<int>> adj(n);
    for (int k = 0; k < (int)pairs.size(); ++k) {
        adj[pairs[k].i].push_back(k);
        adj[pairs[k].j].push_back(k);
    }
    // components grown along the strongest pairs
    std::vector<int> comp(n, -1);
    std::vector<cv::Matx33d> R(n, cv::Matx33d::eye());
    std::vector<std::vector<int>> members;
    for (;;) {
        int seed = -1, bestDeg = -1;
        for (int i = 0; i < n; ++i)
            if (comp[i] < 0) {
                int d = 0;
                for (int k : adj[i]) d += pairs[k].inliers;
                if (d > bestDeg) {
                    bestDeg = d;
                    seed = i;
                }
            }
        if (seed < 0) break;
        int c = (int)members.size();
        members.push_back({seed});
        comp[seed] = c;
        if (A.images[seed].hasPrior) R[seed] = A.images[seed].prior;
        std::priority_queue<std::pair<int, int>> q;
        for (int k : adj[seed]) q.push({pairs[k].inliers, k});
        while (!q.empty()) {
            const Pair& p = pairs[q.top().second];
            q.pop();
            int from = comp[p.i] == c ? p.i : p.j, to = from == p.i ? p.j : p.i;
            if (comp[to] >= 0) continue;
            R[to] = from == p.i ? R[from] * p.Rij : R[from] * p.Rij.t();
            comp[to] = c;
            members[c].push_back(to);
            for (int k : adj[to]) q.push({pairs[k].inliers, k});
        }
    }
    size_t largest = 0;
    for (size_t c = 1; c < members.size(); ++c)
        if (members[c].size() > members[largest].size()) largest = c;
    for (size_t c = 0; c < members.size(); ++c) {
        // turn the component to fit the sensor orientation
        cv::Matx33d M = cv::Matx33d::zeros();
        int np = 0;
        for (int i : members[c])
            if (A.images[i].hasPrior) {
                M = M + A.images[i].prior * R[i].t();
                ++np;
            }
        cv::Matx33d G = np ? nearestRotation(M) : cv::Matx33d::eye();
        for (int i : members[c]) {
            ImageModel& im = A.images[i];
            im.used = c == largest || np > 0;
            im.visual = members[c].size() > 1;
            im.R = G * R[i];
        }
    }
    // parts that are only connected through sensors need sensors in the main part as well
    bool mainPrior = false;
    for (int i : members[largest]) mainPrior = mainPrior || A.images[i].hasPrior;
    if (!mainPrior)
        for (int i = 0; i < n; ++i) A.images[i].used = comp[i] == (int)largest;
}

double sharpness(const unsigned char* g, int w, int h, int stride) {
    // mean absolute Laplacian on a sparse grid of the central area
    long sum = 0, cnt = 0;
    for (int y = h / 6; y < h * 5 / 6; y += 2) {
        const unsigned char* p = g + (size_t)y * stride;
        for (int x = w / 6; x < w * 5 / 6; x += 2) {
            sum += std::abs(4 * p[x] - p[x - 1] - p[x + 1] - p[x - stride] - p[x + stride]);
            ++cnt;
        }
    }
    return cnt ? double(sum) / cnt : 0;
}

}  // namespace spherescan
