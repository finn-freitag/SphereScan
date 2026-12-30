// Global alignment: rotations, focal length and lens distortion of all photos
// at once, then levelling with gravity and vertical edges.
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

#include <cstdio>
#include <set>

#include "model.hpp"

namespace spherescan {

namespace {

struct Obs {
    int a, b;            // image a -> image b
    cv::Point2d pa, pb;
    double w;
};

struct RelPrior {
    int i, j;
    cv::Matx33d Rij;     // sensor rotation j -> i
};

constexpr int kGlobal = 3;   // per group: log f, k1, k2

}  // namespace

double bundleAdjust(Alignment& A, const std::vector<Pair>& pairs, const AnalyzeOptions& o, double pxScale, const Tick& tick) {
    const int n = (int)A.images.size(), G = (int)A.groups.size();
    std::vector<int> idx(n, -1);
    int m = 0;
    for (int i = 0; i < n; ++i)
        if (A.images[i].used) idx[i] = m++;
    if (m < 2) return 0;

    // evenly spread selection of matches per pair
    std::vector<Obs> obs;
    std::vector<int> deg(n, 0);
    for (auto& p : pairs) {
        if (idx[p.i] < 0 || idx[p.j] < 0) continue;
        const int Q = 12, perCell = 3;
        std::vector<int> cnt(Q * Q, 0);
        const ImageModel& a = A.images[p.i];
        int used = 0;
        for (size_t k = 0; k < p.m.size(); ++k) {
            const Match& mt = p.m[k];
            int c = std::min(Q - 1, int(mt.a.y * Q / a.height)) * Q + std::min(Q - 1, int(mt.a.x * Q / a.width));
            if (cnt[c]++ >= perCell) continue;
            if (used++ & 1) obs.push_back({p.i, p.j, mt.a, mt.b, 1.0});
            else obs.push_back({p.j, p.i, mt.b, mt.a, 1.0});
        }
        deg[p.i] += used;
        deg[p.j] += used;
    }
    // the sensors know the rotation between neighbouring photos to about a degree
    std::vector<RelPrior> rel;
    {
        std::set<std::pair<int, int>> have;
        for (int i = 0; i < n; ++i) {
            if (idx[i] < 0 || !A.images[i].hasPrior) continue;
            std::vector<std::pair<double, int>> near;
            for (int j = 0; j < n; ++j)
                if (j != i && idx[j] >= 0 && A.images[j].hasPrior) {
                    double ang = cv::norm(logSO3(A.images[i].prior.t() * A.images[j].prior));
                    near.push_back({std::abs(i - j) == 1 ? ang * 0.3 : ang, j});
                }
            std::sort(near.begin(), near.end());
            for (int k = 0; k < std::min<int>(4, (int)near.size()); ++k) {
                int a = std::min(i, near[k].second), b = std::max(i, near[k].second);
                if (have.insert({a, b}).second) rel.push_back({a, b, A.images[a].prior.t() * A.images[b].prior});
            }
        }
    }

    const int P = 4 * m + kGlobal * G;   // per image: rotation (3), log focal scale
    std::vector<cv::Matx33d> R(n);
    std::vector<double> fs(n);
    std::vector<Lens> lens(G);
    for (int i = 0; i < n; ++i) {
        R[i] = A.images[i].R;
        fs[i] = A.images[i].fs;
    }
    for (int g = 0; g < G; ++g) lens[g] = A.groups[g].lens;

    auto residual = [&](const Obs& ob, const cv::Matx33d& Ra, const cv::Matx33d& Rb, double fa, double fb, const Lens& la,
                        const Lens& lb, cv::Vec2d& r) {
        cv::Vec3d d = Rb.t() * (Ra * la.unproject(ob.pa, fa));
        cv::Point2d p;
        if (!lb.project(d, fb, p)) {
            r = {1e3, 1e3};
            return;
        }
        r = {(p.x - ob.pb.x) / pxScale, (p.y - ob.pb.y) / pxScale};
    };
    const double sigRel = 1.2 * kDeg, sigAbs = 12 * kDeg, sigFs = 0.004, sigK1 = 0.04, sigK2 = 0.04;
    auto sigF = [&](int g) { return A.groups[g].knownFocal ? 0.025 : 0.5; };

    double c = 6;  // robust scale in pixels
    // Weight of the lens priors. The lens is meant to be fairly free: in photos taken with an
    // outstretched arm it also absorbs the systematic part of the parallax (measured: clearly
    // better results than with a fixed lens).
    const double lw = 10;
    auto cost = [&](const std::vector<cv::Matx33d>& Rs, const std::vector<double>& f, const std::vector<Lens>& L) {
        double s = 0;
        for (auto& ob : obs) {
            cv::Vec2d r;
            residual(ob, Rs[ob.a], Rs[ob.b], f[ob.a], f[ob.b], L[A.images[ob.a].group], L[A.images[ob.b].group], r);
            s += c * c * std::log1p(r.dot(r) / (c * c));
        }
        for (auto& q : rel) {
            cv::Vec3d e = logSO3(q.Rij.t() * Rs[q.i].t() * Rs[q.j]) * (1 / sigRel);
            s += 9 * std::log1p(e.dot(e) / 9);
        }
        for (int i = 0; i < n; ++i) {
            if (idx[i] < 0) continue;
            if (A.images[i].hasPrior) {
                cv::Vec3d e = logSO3(A.images[i].prior.t() * Rs[i]) * (1 / sigAbs);
                s += e.dot(e);
            }
            double e = std::log(f[i]) / sigFs;
            s += lw * e * e;
        }
        for (int g = 0; g < G; ++g) {
            double e = std::log(L[g].f / A.groups[g].f0) / sigF(g), k1 = L[g].k1 / sigK1, k2 = L[g].k2 / sigK2;
            s += lw * (e * e + k1 * k1 + k2 * k2);
        }
        return s;
    };

    double lambda = 1e-3;
    const int maxIt = 60;
    double cur = cost(R, fs, lens);
    for (int it = 0; it < maxIt; ++it) {
        if (tick) tick(double(it) / maxIt);
        if (it % 5 == 0) {
            // robust scale follows the typical error: scenes with parallax keep larger errors
            std::vector<double> e;
            for (auto& ob : obs) {
                cv::Vec2d r;
                residual(ob, R[ob.a], R[ob.b], fs[ob.a], fs[ob.b], lens[A.images[ob.a].group], lens[A.images[ob.b].group], r);
                e.push_back(cv::norm(r));
            }
            if (!e.empty()) {
                std::nth_element(e.begin(), e.begin() + e.size() / 2, e.end());
                double nc = std::min(std::max(1.5 * e[e.size() / 2], 1.0), 12.0);
                c = it == 0 ? std::max(nc, 4.0) : std::min(c, nc);
            }
            cur = cost(R, fs, lens);
        }
        const bool globals = it >= 5;   // rotations first
        cv::Mat H = cv::Mat::zeros(P, P, CV_64F), b = cv::Mat::zeros(P, 1, CV_64F);
        auto add = [&](const int* ids, const double* J, int k, double r, double w) {
            for (int x = 0; x < k; ++x) {
                if (ids[x] < 0) continue;
                b.at<double>(ids[x]) -= w * J[x] * r;
                for (int y = 0; y < k; ++y)
                    if (ids[y] >= 0) H.at<double>(ids[x], ids[y]) += w * J[x] * J[y];
            }
        };
        for (auto& ob : obs) {
            const int ga = A.images[ob.a].group, gb = A.images[ob.b].group;
            cv::Vec2d r;
            residual(ob, R[ob.a], R[ob.b], fs[ob.a], fs[ob.b], lens[ga], lens[gb], r);
            double w = ob.w / (1 + r.dot(r) / (c * c));
            if (w < 1e-3) continue;
            int ids[14];
            double J[2][14];
            int k = 0;
            const double eps = 1e-6;
            auto num = [&](int id, const cv::Vec2d& r2) {
                ids[k] = id;
                J[0][k] = (r2[0] - r[0]) / eps;
                J[1][k] = (r2[1] - r[1]) / eps;
                ++k;
            };
            cv::Vec2d r2;
            for (int q = 0; q < 3; ++q) {
                cv::Vec3d d(0, 0, 0);
                d[q] = eps;
                cv::Matx33d dR = expSO3(d);
                residual(ob, R[ob.a] * dR, R[ob.b], fs[ob.a], fs[ob.b], lens[ga], lens[gb], r2);
                num(4 * idx[ob.a] + q, r2);
                residual(ob, R[ob.a], R[ob.b] * dR, fs[ob.a], fs[ob.b], lens[ga], lens[gb], r2);
                num(4 * idx[ob.b] + q, r2);
            }
            if (globals && o.estimateFocal) {
                residual(ob, R[ob.a], R[ob.b], fs[ob.a] * (1 + eps), fs[ob.b], lens[ga], lens[gb], r2);
                num(4 * idx[ob.a] + 3, r2);
                residual(ob, R[ob.a], R[ob.b], fs[ob.a], fs[ob.b] * (1 + eps), lens[ga], lens[gb], r2);
                num(4 * idx[ob.b] + 3, r2);
            }
            if (globals)
                for (int g : {ga, gb}) {
                    for (int q = 0; q < kGlobal; ++q) {
                        if (q == 0 ? !o.estimateFocal : !o.estimateDistortion) continue;
                        Lens l = lens[g];
                        if (q == 0) l.f *= 1 + eps;
                        else (q == 1 ? l.k1 : l.k2) += eps;
                        residual(ob, R[ob.a], R[ob.b], fs[ob.a], fs[ob.b], g == ga ? l : lens[ga], g == gb ? l : lens[gb], r2);
                        num(4 * m + kGlobal * g + q, r2);
                    }
                    if (ga == gb) break;
                }
            add(ids, J[0], k, r[0], w);
            add(ids, J[1], k, r[1], w);
        }
        auto rotPrior = [&](const cv::Matx33d& E0, int i, int j, double sig, double robust) {
            // E0 = residual rotation, i (optional) and j right-multiplied increments
            cv::Vec3d e = logSO3(E0) * (1 / sig);
            double w = robust > 0 ? 1 / (1 + e.dot(e) / robust) : 1;
            // e ~ log(E0) + dj - Rj^T Ri di
            for (int q = 0; q < 3; ++q) {
                int ids[6];
                double J[6];
                int k = 0;
                for (int z = 0; z < 3; ++z) {
                    ids[k] = 4 * idx[j] + z;
                    J[k++] = (z == q) / sig;
                }
                if (i >= 0) {
                    cv::Matx33d T = R[j].t() * R[i];
                    for (int z = 0; z < 3; ++z) {
                        ids[k] = 4 * idx[i] + z;
                        J[k++] = -T(q, z) / sig;
                    }
                }
                add(ids, J, k, e[q], w);
            }
        };
        for (auto& q : rel) rotPrior(q.Rij.t() * R[q.i].t() * R[q.j], q.i, q.j, sigRel, 9);
        for (int i = 0; i < n; ++i) {
            if (idx[i] < 0) continue;
            if (A.images[i].hasPrior) rotPrior(A.images[i].prior.t() * R[i], -1, i, sigAbs, 0);
            int id = 4 * idx[i] + 3;
            double J = 1 / sigFs;
            add(&id, &J, 1, std::log(fs[i]) / sigFs, lw);
        }
        for (int g = 0; g < G; ++g) {
            int id = 4 * m + kGlobal * g;
            double J = 1 / sigF(g);
            add(&id, &J, 1, std::log(lens[g].f / A.groups[g].f0) / sigF(g), lw);
            ++id;
            J = 1 / sigK1;
            add(&id, &J, 1, lens[g].k1 / sigK1, lw);
            ++id;
            J = 1 / sigK2;
            add(&id, &J, 1, lens[g].k2 / sigK2, lw);
        }
        bool improved = false;
        double change = 0;
        for (int tries = 0; tries < 6 && !improved; ++tries) {
            cv::Mat D = H.clone(), x;
            for (int k = 0; k < P; ++k) D.at<double>(k, k) = D.at<double>(k, k) * (1 + lambda) + 1e-9;
            if (!cv::solve(D, b, x, cv::DECOMP_CHOLESKY)) {
                lambda *= 10;
                continue;
            }
            auto R2 = R;
            auto fs2 = fs;
            auto L2 = lens;
            for (int i = 0; i < n; ++i) {
                if (idx[i] < 0) continue;
                const double* d = x.ptr<double>(4 * idx[i]);
                R2[i] = nearestRotation(R[i] * expSO3({x.at<double>(4 * idx[i]), x.at<double>(4 * idx[i] + 1), x.at<double>(4 * idx[i] + 2)}));
                (void)d;
                fs2[i] = fs[i] * std::exp(std::min(std::max(x.at<double>(4 * idx[i] + 3), -0.02), 0.02));
            }
            for (int g = 0; g < G; ++g) {
                int id = 4 * m + kGlobal * g;
                L2[g].f *= std::exp(std::min(std::max(x.at<double>(id), -0.1), 0.1));
                L2[g].k1 += x.at<double>(id + 1);
                L2[g].k2 += x.at<double>(id + 2);
                L2[g].finish(A.groups[g].width, A.groups[g].height);
            }
            double nc = cost(R2, fs2, L2);
            if (nc < cur) {
                change = (cur - nc) / std::max(cur, 1e-12);
                R = R2;
                fs = fs2;
                lens = L2;
                cur = nc;
                lambda = std::max(lambda * 0.3, 1e-9);
                improved = true;
            } else
                lambda *= 8;
        }
        if (it > 16 && (!improved || change < 1e-6)) break;
    }
    for (int i = 0; i < n; ++i) {
        A.images[i].R = R[i];
        A.images[i].fs = fs[i];
        A.images[i].visual = idx[i] >= 0 && deg[i] >= 10;
    }
    for (int g = 0; g < G; ++g) A.groups[g].lens = lens[g];
    std::vector<double> e;
    for (auto& ob : obs) {
        cv::Vec2d r;
        residual(ob, R[ob.a], R[ob.b], fs[ob.a], fs[ob.b], lens[A.images[ob.a].group], lens[A.images[ob.b].group], r);
        e.push_back(std::min(cv::norm(r), 1e3));
    }
    double med = 0;
    if (!e.empty()) {
        std::nth_element(e.begin(), e.begin() + e.size() / 2, e.end());
        med = e[e.size() / 2];
    }
    if (debugEnabled())
        for (int g = 0; g < G; ++g)
            std::fprintf(stderr, "bundle: %zu obs, median error %.2f px, f %.1f (start %.1f) k1 %.4f k2 %.4f c %.2f\n", obs.size(), med,
                         lens[g].f, A.groups[g].f0, lens[g].k1, lens[g].k2, c);
    return med;
}

// ------------------------------------------------------------------ levelling

static void turnWorld(Alignment& A, const cv::Matx33d& T) {
    for (auto& im : A.images) im.R = nearestRotation(T * im.R);
}

void alignToGravity(Alignment& A) {
    std::vector<int> id;
    for (int i = 0; i < (int)A.images.size(); ++i)
        if (A.images[i].used && A.images[i].hasPrior) id.push_back(i);
    if (!id.empty()) {
        // prior_i ~ T * R_i * M: T turns the panorama upright, M is the small constant
        // misalignment between camera and orientation sensor
        cv::Matx33d T = cv::Matx33d::eye(), M = cv::Matx33d::eye();
        for (int it = 0; it < 20; ++it) {
            cv::Matx33d S = cv::Matx33d::zeros();
            for (int i : id) S = S + A.images[i].prior * (A.images[i].R * M).t();
            T = nearestRotation(S);
            if (id.size() < 8) continue;
            S = cv::Matx33d::zeros();
            for (int i : id) S = S + (T * A.images[i].R).t() * A.images[i].prior;
            cv::Vec3d w = logSO3(nearestRotation(S));
            double a = cv::norm(w);
            if (a > 3 * kDeg) w *= 3 * kDeg / a;
            M = expSO3(w);
        }
        if (debugEnabled()) std::fprintf(stderr, "gravity: camera/sensor misalignment %.2f deg\n", cv::norm(logSO3(M)) / kDeg);
        turnWorld(A, T);
        return;
    }
    // no sensor data: people hold the camera level, so the x axes of all photos lie in the horizontal plane
    cv::Matx33d C = cv::Matx33d::zeros();
    cv::Vec3d down(0, 0, 0);
    for (auto& im : A.images) {
        if (!im.used) continue;
        cv::Vec3d x(im.R(0, 0), im.R(1, 0), im.R(2, 0));
        down += cv::Vec3d(im.R(0, 1), im.R(1, 1), im.R(2, 1));
        C = C + cv::Matx33d(x[0] * x[0], x[0] * x[1], x[0] * x[2], x[1] * x[0], x[1] * x[1], x[1] * x[2], x[2] * x[0],
                            x[2] * x[1], x[2] * x[2]);
    }
    cv::Matx31d w;
    cv::Matx33d u, vt;
    cv::SVD::compute(C, w, u, vt);
    cv::Vec3d up(u(0, 2), u(1, 2), u(2, 2));
    // narrow panoramas do not determine the axis well: use the mean "up" of the photos then
    if (w(1) < 0.05 * w(0)) up = -unit(down);
    if (up.dot(down) > 0) up = -up;
    cv::Vec3d ax = up.cross(cv::Vec3d(0, 0, 1));
    double s = cv::norm(ax), cs = up[2];
    cv::Matx33d T = s > 1e-9 ? expSO3(ax * (std::atan2(s, cs) / s)) : (cs > 0 ? cv::Matx33d::eye() : rotX(kPi));
    turnWorld(A, T);
}

// Vertical edges of buildings, door frames, posts ... fix the remaining tilt
// more precisely than the acceleration sensor.
void levelByVerticals(Alignment& A, const std::vector<WorkImage>& w) {
    bool sensors = false;
    std::vector<int> ids;
    for (int i = 0; i < (int)A.images.size(); ++i)
        if (A.images[i].used) {
            sensors = sensors || A.images[i].hasPrior;
            if (std::abs(latOf(A.images[i].axis())) < 60 * kDeg) ids.push_back(i);
        }
    struct Line { cv::Vec3d n; double w; };
    std::vector<std::vector<Line>> per(ids.size());
    cv::parallel_for_(cv::Range(0, (int)ids.size()), [&](const cv::Range& rg) {
        for (int k = rg.start; k < rg.end; ++k) {
            int i = ids[k];
            const ImageModel& im = A.images[i];
            const Lens& L = A.grp(i).lens;
            auto lsd = cv::createLineSegmentDetector(cv::LSD_REFINE_STD);
            std::vector<cv::Vec4f> seg;
            lsd->detect(w[i].gray, seg);
            const double minLen = 0.06 * std::max(w[i].gray.cols, w[i].gray.rows);
            for (auto& s : seg) {
                double len = std::hypot(s[2] - s[0], s[3] - s[1]);
                if (len < minLen) continue;
                cv::Vec3d a = im.R * L.unproject(toFull({s[0], s[1]}, w[i].scale), im.fs);
                cv::Vec3d b = im.R * L.unproject(toFull({s[2], s[3]}, w[i].scale), im.fs);
                per[k].push_back({unit(a.cross(b)), len / minLen});
            }
        }
    });
    std::vector<Line> lines;
    for (auto& p : per) lines.insert(lines.end(), p.begin(), p.end());
    const double maxTilt = (sensors ? 3.0 : 12.0) * kDeg;
    cv::Vec3d up(0, 0, 1);
    double support = 0, weakest = 0;
    int count = 0;
    for (double sig = (sensors ? 1.5 : 5.0) * kDeg; ; sig = std::max(sig * 0.7, 0.25 * kDeg)) {
        for (int it = 0; it < 6; ++it) {
            cv::Matx33d C = cv::Matx33d::zeros();
            support = 0;
            count = 0;
            for (auto& l : lines) {
                double e = l.n.dot(up) / sig;
                if (std::abs(e) > 3) continue;
                double q = l.w / ((1 + e * e) * (1 + e * e));
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 3; ++c) C(r, c) += q * l.n[r] * l.n[c];
                support += q;
                ++count;
            }
            if (count < 12) break;
            cv::Matx31d ev;
            cv::Matx33d u, vt;
            cv::SVD::compute(C, ev, u, vt);
            cv::Vec3d v(u(0, 2), u(1, 2), u(2, 2));
            weakest = ev(1) / std::max(1e-12, support);
            up = v[2] < 0 ? -v : v;
        }
        if (count < 12 || sig <= 0.25 * kDeg) break;
    }
    double tilt = angleBetween(up, {0, 0, 1});
    if (debugEnabled())
        std::fprintf(stderr, "verticals: %zu lines, %d support (%.1f), spread %.3f, tilt %.2f deg\n", lines.size(), count, support,
                     weakest, tilt / kDeg);
    if (count < 12 || support < 15 || weakest < 0.06 || tilt > maxTilt || tilt < 1e-6) return;
    cv::Vec3d ax = unit(up.cross(cv::Vec3d(0, 0, 1)));
    turnWorld(A, expSO3(ax * tilt));
}

}  // namespace spherescan
