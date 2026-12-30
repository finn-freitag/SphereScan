// Rendering of the panorama: tiles with multi-band blending, memory-bounded.
//
// The middle of the sphere is rendered directly as equirectangular image. Near
// the poles that projection stretches every pixel, which would blend and
// sample badly, so the caps are rendered as round azimuthal images and
// converted at the end.
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <cstdio>
#include <future>
#include <list>
#include <map>
#include <memory>

#include "image.hpp"
#include "model.hpp"
#include "parallel.hpp"

namespace spherescan {

namespace {

constexpr double kCapLat = 45 * kDeg;     // the caps start here ...
constexpr double kBandLat = 50 * kDeg;    // ... and are used alone from here

struct Source {
    cv::Mat img;
    double sx = 1, sy = 1;   // full resolution pixels per pixel
};

// Decoded photos, least recently used ones are dropped.
class PhotoCache {
public:
    PhotoCache(const Alignment& A, double density, size_t limit) : A_(A), density_(density), limit_(limit) {}
    std::shared_ptr<const Source> get(int i) {
        std::promise<std::shared_ptr<const Source>> pr;
        std::shared_future<std::shared_ptr<const Source>> fu;
        bool load = false;
        {
            std::lock_guard<std::mutex> l(mu_);
            auto it = map_.find(i);
            if (it != map_.end()) {
                order_.splice(order_.begin(), order_, it->second.pos);
                fu = it->second.fu;
            } else {
                order_.push_front(i);
                fu = pr.get_future().share();
                map_[i] = {fu, order_.begin(), 0};
                load = true;
            }
        }
        if (load) {
            std::shared_ptr<const Source> s;
            try {
                s = read(i);
                pr.set_value(s);
            } catch (...) {
                pr.set_exception(std::current_exception());
                throw;
            }
            std::lock_guard<std::mutex> l(mu_);
            auto& e = map_[i];
            e.bytes = s->img.total() * s->img.elemSize();
            bytes_ += e.bytes;
            for (auto it = order_.end(); bytes_ > limit_ && it != order_.begin();) {
                --it;
                auto m = map_.find(*it);
                if (*it == i || m->second.bytes == 0) continue;
                bytes_ -= m->second.bytes;
                map_.erase(m);
                it = order_.erase(it);
            }
        }
        return fu.get();
    }

private:
    std::shared_ptr<const Source> read(int i) const {
        const ImageModel& im = A_.images[i];
        double ratio = A_.grp(i).lens.f * im.fs / density_;   // photo pixels per output pixel
        int red = ratio >= 8 ? 8 : ratio >= 4 ? 4 : ratio >= 2 ? 2 : 1;
        int flag = red == 8 ? cv::IMREAD_REDUCED_COLOR_8 : red == 4 ? cv::IMREAD_REDUCED_COLOR_4 : red == 2 ? cv::IMREAD_REDUCED_COLOR_2 : cv::IMREAD_COLOR;
        auto s = std::make_shared<Source>();
        s->img = cv::imread(im.path, flag);
        if (s->img.empty()) throw std::runtime_error("A photo can no longer be read: " + im.path);
        double rest = ratio / red;
        if (rest > 1.12) {
            cv::Mat t;
            cv::resize(s->img, t, cv::Size(std::max(1, (int)std::lround(s->img.cols / rest)), std::max(1, (int)std::lround(s->img.rows / rest))), 0, 0, cv::INTER_AREA);
            s->img = t;
        }
        s->sx = double(im.width) / s->img.cols;
        s->sy = double(im.height) / s->img.rows;
        return s;
    }
    struct Entry {
        std::shared_future<std::shared_ptr<const Source>> fu;
        std::list<int>::iterator pos;
        size_t bytes = 0;
    };
    const Alignment& A_;
    double density_;
    size_t limit_, bytes_ = 0;
    std::mutex mu_;
    std::map<int, Entry> map_;
    std::list<int> order_;
};

using DirFn = std::function<cv::Vec3d(double, double)>;   // output pixel -> world direction

constexpr int kStep = 8;   // geometry is computed on every 8th pixel and interpolated

void upsample(const cv::Mat& lat, const cv::Rect& r, cv::Mat& out) {
    out.create(r.height, r.width, CV_32F);
    std::vector<float> row(lat.cols);
    for (int y = 0; y < r.height; ++y) {
        int gy = (r.y + y) / kStep;
        float b = float(r.y + y - gy * kStep) / kStep;
        const float *p = lat.ptr<float>(gy), *q = lat.ptr<float>(gy + 1);
        int c0 = r.x / kStep, c1 = std::min(lat.cols - 1, (r.x + r.width) / kStep + 1);
        for (int c = c0; c <= c1; ++c) row[c] = p[c] + b * (q[c] - p[c]);
        float* o = out.ptr<float>(y);
        for (int x = 0; x < r.width; ++x) {
            int X = r.x + x, gx = X / kStep;
            o[x] = row[gx] + float(X - gx * kStep) * (1.f / kStep) * (row[gx + 1] - row[gx]);
        }
    }
}

struct Blender {
    const Alignment& A;
    PhotoCache& cache;
    std::vector<int> used;
    std::vector<double> radius;   // angular radius of each photo
    int levels;
    double adaptive;
    double feather;               // pixels

    // Renders `core` (pixels of the frame given by dir) into BGR + alpha.
    // alpha: 0 = no photo here, rising to 255 within `feather` pixels.
    void tile(const DirFn& dir, const cv::Rect& core, cv::Mat& out) const {
        const int unitPx = 1 << levels, margin = 2 << levels;
        cv::Rect pr(core.x - margin, core.y - margin, core.width + 2 * margin, core.height + 2 * margin);
        pr.width = (pr.width + unitPx - 1) / unitPx * unitPx;
        pr.height = (pr.height + unitPx - 1) / unitPx * unitPx;
        const int lw = pr.width / kStep + 2, lh = pr.height / kStep + 2;
        std::vector<cv::Vec3d> dirs(lw * lh);
        for (int y = 0; y < lh; ++y)
            for (int x = 0; x < lw; ++x) dirs[y * lw + x] = dir(pr.x + x * kStep, pr.y + y * kStep);
        struct Cand {
            int i;
            cv::Mat mx, my;     // lattice: photo pixels
        };
        std::vector<Cand> cands;
        cv::Mat best = cv::Mat::zeros(pr.size(), CV_8U), index(pr.size(), CV_16S, cv::Scalar(-1));
        for (int i : used) {
            const ImageModel& im = A.images[i];
            cv::Vec3d ax = im.axis();
            const double cosR = std::cos(std::min(kPi, radius[i] + 1.5 * kDeg));
            bool near = false;
            for (auto& d : dirs)
                if (d.dot(ax) > cosR) {
                    near = true;
                    break;
                }
            if (!near) continue;
            Cand c;
            c.i = i;
            c.mx.create(lh, lw, CV_32F);
            c.my.create(lh, lw, CV_32F);
            int x0 = lw, y0 = lh, x1 = -1, y1 = -1;
            for (int y = 0; y < lh; ++y)
                for (int x = 0; x < lw; ++x) {
                    cv::Point2d p;
                    bool ok = worldToImage(A, i, dirs[y * lw + x], p);
                    c.mx.at<float>(y, x) = (float)p.x;
                    c.my.at<float>(y, x) = (float)p.y;
                    if (ok && inside(p, im.width, im.height, -0.02 * im.width)) {
                        x0 = std::min(x0, x);
                        x1 = std::max(x1, x);
                        y0 = std::min(y0, y);
                        y1 = std::max(y1, y);
                    }
                }
            if (x1 < 0) continue;
            cv::Rect r(cv::Point((x0 - 1) * kStep, (y0 - 1) * kStep), cv::Point((x1 + 2) * kStep, (y1 + 2) * kStep));
            r &= cv::Rect(0, 0, pr.width, pr.height);
            if (r.area() <= 0) continue;
            cv::Mat mx, my, sm, ux, uy;
            upsample(c.mx, r, mx);
            upsample(c.my, r, my);
            double kx = double(im.mask.cols) / im.width, ky = double(im.mask.rows) / im.height;
            mx.convertTo(ux, CV_32F, kx, 0.5 * kx - 0.5);
            my.convertTo(uy, CV_32F, ky, 0.5 * ky - 0.5);
            cv::remap(im.mask, sm, ux, uy, cv::INTER_LINEAR, cv::BORDER_REPLICATE);
            const float W1 = im.width - 1.f, H1 = im.height - 1.f;
            int won = 0;
            for (int y = 0; y < r.height; ++y) {
                const float *px = mx.ptr<float>(y), *py = my.ptr<float>(y);
                const uchar* s = sm.ptr<uchar>(y);
                uchar* b = best.ptr<uchar>(r.y + y) + r.x;
                short* id = index.ptr<short>(r.y + y) + r.x;
                for (int x = 0; x < r.width; ++x) {
                    if (s[x] == 0 || px[x] < 0 || py[x] < 0 || px[x] > W1 || py[x] > H1) continue;
                    if (s[x] > b[x]) {
                        b[x] = s[x];
                        id[x] = (short)cands.size();
                        ++won;
                    }
                }
            }
            if (won) cands.push_back(std::move(c));
        }
        out.create(core.size(), CV_8UC4);
        cv::Rect inner(core.x - pr.x, core.y - pr.y, core.width, core.height);
        if (cands.empty()) {
            out.setTo(cv::Scalar::all(0));
            return;
        }
        // bounding boxes of the winning areas
        std::vector<cv::Rect> box(cands.size());
        {
            std::vector<int> x0(cands.size(), 1 << 30), y0 = x0, x1(cands.size(), -1), y1 = x1;
            for (int y = 0; y < pr.height; ++y) {
                const short* id = index.ptr<short>(y);
                for (int x = 0; x < pr.width; ++x) {
                    int k = id[x];
                    if (k < 0) continue;
                    x0[k] = std::min(x0[k], x);
                    x1[k] = std::max(x1[k], x);
                    y0[k] = std::min(y0[k], y);
                    y1[k] = std::max(y1[k], y);
                }
            }
            for (size_t k = 0; k < cands.size(); ++k) {
                if (x1[k] < 0) continue;
                auto lo = [&](int v) { return std::max(0, (v - margin) / unitPx * unitPx); };
                int ax = lo(x0[k]), ay = lo(y0[k]);
                int bx = std::min(pr.width, (x1[k] + margin + unitPx) / unitPx * unitPx), by = std::min(pr.height, (y1[k] + margin + unitPx) / unitPx * unitPx);
                box[k] = cv::Rect(ax, ay, bx - ax, by - ay);
            }
        }
        std::vector<cv::Mat> acc(levels + 1), wgt(levels + 1);
        for (int l = 0; l <= levels; ++l) {
            acc[l] = cv::Mat::zeros(pr.height >> l, pr.width >> l, CV_32FC3);
            wgt[l] = cv::Mat::zeros(pr.height >> l, pr.width >> l, CV_32F);
        }
        const float* lut = lutToLinear();
        for (size_t k = 0; k < cands.size(); ++k) {
            const cv::Rect& r = box[k];
            if (r.area() <= 0) continue;
            const int i = cands[k].i;
            const ImageModel& im = A.images[i];
            auto src = cache.get(i);
            cv::Mat gl(lh, lw, CV_32F);
            for (int y = 0; y < lh; ++y)
                for (int x = 0; x < lw; ++x) {
                    cv::Point2d p(std::min(std::max((double)cands[k].mx.at<float>(y, x), 0.0), im.width - 1.0),
                                  std::min(std::max((double)cands[k].my.at<float>(y, x), 0.0), im.height - 1.0));
                    gl.at<float>(y, x) = (float)std::exp(exposureAt(A, dirs[y * lw + x], adaptive) - spatialGain(A, i, p));
                }
            cv::Mat mx, my, g, warped;
            upsample(cands[k].mx, r, mx);
            upsample(cands[k].my, r, my);
            upsample(gl, r, g);
            mx = mx * (1 / src->sx) + (0.5 / src->sx - 0.5);
            my = my * (1 / src->sy) + (0.5 / src->sy - 0.5);
            cv::remap(src->img, warped, mx, my, cv::INTER_CUBIC, cv::BORDER_REPLICATE);
            cv::Mat cur(r.size(), CV_32FC3), mask(r.size(), CV_32F);
            const float cg[3] = {(float)std::exp(-im.gain[0]), (float)std::exp(-im.gain[1]), (float)std::exp(-im.gain[2])};
            for (int y = 0; y < r.height; ++y) {
                const uchar* s = warped.ptr<uchar>(y);
                const float* gp = g.ptr<float>(y);
                float* d = cur.ptr<float>(y);
                float* m = mask.ptr<float>(y);
                const short* id = index.ptr<short>(r.y + y) + r.x;
                for (int x = 0; x < r.width; ++x) {
                    for (int c = 0; c < 3; ++c) d[3 * x + c] = toDisplay(lut[s[3 * x + c]] * gp[x] * cg[c]);
                    m[x] = id[x] == (short)k ? 1.f : 0.f;
                }
            }
            for (int l = 0; l <= levels; ++l) {
                cv::Mat down, up, md;
                if (l < levels) {
                    cv::pyrDown(cur, down);
                    cv::pyrUp(down, up, cur.size());
                    cur -= up;
                    cv::pyrDown(mask, md);
                }
                cv::Rect rl(r.x >> l, r.y >> l, r.width >> l, r.height >> l);
                cv::Mat ar = acc[l](rl), wr = wgt[l](rl);
                for (int y = 0; y < rl.height; ++y) {
                    const float *s = cur.ptr<float>(y), *m = mask.ptr<float>(y);
                    float *a = ar.ptr<float>(y), *w = wr.ptr<float>(y);
                    for (int x = 0; x < rl.width; ++x) {
                        a[3 * x] += s[3 * x] * m[x];
                        a[3 * x + 1] += s[3 * x + 1] * m[x];
                        a[3 * x + 2] += s[3 * x + 2] * m[x];
                        w[x] += m[x];
                    }
                }
                cur = down;
                mask = md;
            }
        }
        cv::Mat res;
        for (int l = levels; l >= 0; --l) {
            for (int y = 0; y < acc[l].rows; ++y) {
                float *a = acc[l].ptr<float>(y), *w = wgt[l].ptr<float>(y);
                for (int x = 0; x < acc[l].cols; ++x) {
                    float s = 1.f / (w[x] + 1e-5f);
                    a[3 * x] *= s;
                    a[3 * x + 1] *= s;
                    a[3 * x + 2] *= s;
                }
            }
            if (res.empty()) res = acc[l];
            else {
                cv::Mat up;
                cv::pyrUp(res, up, acc[l].size());
                res = up + acc[l];
            }
        }
        cv::Mat dist, cov = index >= 0;
        const bool full = cv::countNonZero(cov) == (int)cov.total();
        if (!full) cv::distanceTransform(cov, dist, cv::DIST_L2, 3);
        for (int y = 0; y < core.height; ++y) {
            const float* s = res.ptr<float>(inner.y + y) + 3 * inner.x;
            const float* q = full ? nullptr : dist.ptr<float>(inner.y + y) + inner.x;
            uchar* d = out.ptr<uchar>(y);
            for (int x = 0; x < core.width; ++x) {
                for (int c = 0; c < 3; ++c) d[4 * x + c] = cv::saturate_cast<uchar>(s[3 * x + c] * 255.f);
                d[4 * x + 3] = !q ? 255 : q[x] <= 0 ? 0 : (uchar)std::min(255.0, 1 + 254 * q[x] / feather);
            }
        }
    }
};

struct Cap {
    bool top = true;
    double rho = 1, c = 0;    // pixels per radian, centre
    BigImage img;             // BGRA
};

// Rendered sphere (or a part of it) at a given width: calls sink(tile, BGRA)
class SphereRenderer {
public:
    SphereRenderer(const Alignment& A, const cv::Matx33d& toWorld, int W, double adaptive, size_t cacheBytes, int threads, const std::string& tmp)
        : A_(A), M_(toWorld), W_(W), H_(W / 2), threads_(threads), tmp_(tmp), cache_(A, W / (2 * kPi), cacheBytes),
          b_{A, cache_, {}, {}, 0, adaptive, std::max(3.0, W / 720.0)} {
        b_.levels = std::min(7, std::max(3, (int)std::lround(std::log2(W / 160.0))));
        b_.radius.assign(A.images.size(), 0);
        for (int i = 0; i < (int)A.images.size(); ++i) {
            const ImageModel& im = A.images[i];
            if (!im.used || im.mask.empty() || cv::countNonZero(im.mask) == 0) continue;
            b_.used.push_back(i);
            for (int k = 0; k < 4; ++k)
                b_.radius[i] = std::max(b_.radius[i], angleBetween(A.grp(i).lens.unproject({(k & 1) * (im.width - 1.0), (k >> 1) * (im.height - 1.0)}, im.fs), {0, 0, 1}));
        }
    }

    // out: 8UC4 image of `area` (pixels of the full sphere)
    void run(const cv::Rect& area, cv::Mat& out, const Tick& tick, const std::function<void(cv::Mat&, const cv::Rect&)>& finish) {
        const int T = 1024;
        const double pxLat = H_ / kPi;
        const int yBand0 = (int)std::ceil((kPi / 2 - kBandLat) * pxLat), yBand1 = H_ - yBand0;   // directly rendered rows
        const bool needTop = area.y < (kPi / 2 - kCapLat) * pxLat, needBottom = area.y + area.height > (kPi / 2 + kCapLat) * pxLat;
        std::vector<cv::Rect> mid;
        for (int x = area.x; x < area.x + area.width; x += T)
            for (int y = std::max(area.y, yBand0); y < std::min(area.y + area.height, yBand1); y += T)
                mid.push_back(cv::Rect(x, y, std::min(T, area.x + area.width - x), std::min(T, std::min(area.y + area.height, yBand1) - y)));
        const double rho = 1.12 * W_ / (2 * kPi);
        const int CS = 2 * ((int)std::ceil(rho * (kPi / 2 - kCapLat)) + 4);
        const double capWork = (needTop + needBottom) * double(CS) * CS, midWork = [&] { double s = 0; for (auto& r : mid) s += r.area(); return s; }();
        const double all = std::max(1.0, capWork + midWork);
        double done = 0;
        Cap caps[2];
        for (int q = 0; q < 2; ++q) {
            if (!(q == 0 ? needTop : needBottom)) continue;
            Cap& c = caps[q];
            c.top = q == 0;
            c.rho = rho;
            c.c = CS / 2.0;
            c.img.create(CS, CS, CV_8UC4, tmp_);
            DirFn dir = [&](double x, double y) {
                double dx = (x + 0.5 - c.c) / c.rho, dy = (y + 0.5 - c.c) / c.rho, a = std::hypot(dx, dy);
                double s = a > 1e-12 ? std::sin(a) / a : 1;
                return M_ * cv::Vec3d(dx * s, (c.top ? -dy : dy) * s, (c.top ? 1 : -1) * std::cos(a));
            };
            std::vector<cv::Rect> ts;
            const double lim = CS / 2.0 + 2;
            for (int y = 0; y < CS; y += T)
                for (int x = 0; x < CS; x += T) {
                    cv::Rect r(x, y, std::min(T, CS - x), std::min(T, CS - y));
                    // tiles completely outside the circle are not needed
                    double nx = std::min(std::max(c.c, (double)r.x), (double)r.x + r.width) - c.c, ny = std::min(std::max(c.c, (double)r.y), (double)r.y + r.height) - c.c;
                    if (std::hypot(nx, ny) < lim) ts.push_back(r);
                }
            runParallel((int)ts.size(), threads_, [&](double f) { if (tick) tick((done + f * CS * double(CS)) / all); }, [&](int k) {
                cv::Mat t;
                b_.tile(dir, ts[k], t);
                t.copyTo(c.img.m(ts[k]));
            });
            done += double(CS) * CS;
        }
        DirFn eq = [&](double x, double y) {
            return M_ * sphereDir((x + 0.5) / W_ * 2 * kPi - kPi, kPi / 2 - (y + 0.5) / H_ * kPi);
        };
        runParallel((int)mid.size(), threads_, [&](double f) { if (tick) tick((done + f * midWork) / all); }, [&](int k) {
            cv::Mat t;
            b_.tile(eq, mid[k], t);
            for (int q = 0; q < 2; ++q)
                if (!caps[q].img.m.empty()) mixCap(caps[q], mid[k], t, true);
            if (finish) finish(t, mid[k]);
            put(t, mid[k], area, out);
        });
        // rows shown from the caps only
        std::vector<cv::Rect> rest;
        for (int q = 0; q < 2; ++q) {
            int a = std::max(area.y, q == 0 ? 0 : yBand1), b = std::min(area.y + area.height, q == 0 ? yBand0 : H_);
            for (int y = a; y < b; y += 256)
                for (int x = area.x; x < area.x + area.width; x += 2048)
                    rest.push_back(cv::Rect(x, y, std::min(2048, area.x + area.width - x), std::min(256, b - y)));
        }
        runParallel((int)rest.size(), threads_, nullptr, [&](int k) {
            cv::Mat t = cv::Mat::zeros(rest[k].size(), CV_8UC4);
            mixCap(caps[rest[k].y < H_ / 2 ? 0 : 1], rest[k], t, false);
            if (finish) finish(t, rest[k]);
            put(t, rest[k], area, out);
        });
    }
    int levels() const { return b_.levels; }

private:
    static void put(const cv::Mat& t, const cv::Rect& r, const cv::Rect& area, cv::Mat& out) {
        cv::Mat d = out(cv::Rect(r.x - area.x, r.y - area.y, r.width, r.height));
        if (out.channels() == 4) t.copyTo(d);
        else cv::cvtColor(t, d, cv::COLOR_BGRA2BGR);
    }
    void mixCap(const Cap& c, const cv::Rect& r, cv::Mat& t, bool fade) const {
        const double edge = c.top ? kPi / 2 - kCapLat : kPi / 2 - kCapLat;
        auto colat = [&](int y) {
            double a = (y + 0.5) / H_ * kPi;
            return c.top ? a : kPi - a;
        };
        if (std::min(colat(r.y), colat(r.y + r.height - 1)) >= edge) return;
        cv::Mat mx(r.size(), CV_32F), my(r.size(), CV_32F), s;
        for (int y = 0; y < r.height; ++y) {
            double a = std::min(colat(r.y + y), edge) * c.rho;
            for (int x = 0; x < r.width; ++x) {
                double lon = (r.x + x + 0.5) / W_ * 2 * kPi - kPi;
                mx.at<float>(y, x) = (float)(c.c + a * std::sin(lon) - 0.5);
                my.at<float>(y, x) = (float)(c.c + (c.top ? -a : a) * std::cos(lon) - 0.5);
            }
        }
        cv::remap(c.img.m, s, mx, my, cv::INTER_CUBIC, cv::BORDER_REPLICATE);
        const double full = kPi / 2 - kBandLat;
        for (int y = 0; y < r.height; ++y) {
            double a = colat(r.y + y), w = fade ? std::min(1.0, std::max(0.0, (edge - a) / (edge - full))) : 1.0;
            if (w <= 0) continue;
            const int wi = (int)std::lround(w * 256);
            const uchar* p = s.ptr<uchar>(y);
            uchar* d = t.ptr<uchar>(y);
            for (int x = 0; x < 4 * r.width; ++x) d[x] = (uchar)((p[x] * wi + d[x] * (256 - wi) + 128) >> 8);
        }
    }

    const Alignment& A_;
    cv::Matx33d M_;
    int W_, H_, threads_;
    std::string tmp_;
    PhotoCache cache_;
    Blender b_;
};

// Smooth continuation of the picture into areas without photos: solves the
// heat equation on the sphere, so it has no star pattern at the poles.
cv::Mat harmonicFill(const cv::Mat& bgra) {
    const cv::Mat& s = bgra;
    const int W = s.cols, H = s.rows;
    cv::Mat v(H, W, CV_32FC3), known(H, W, CV_8U);
    cv::Vec3f mean(0, 0, 0);
    double cnt = 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const cv::Vec4b& p = s.at<cv::Vec4b>(y, x);
            known.at<uchar>(y, x) = p[3] >= 200;
            v.at<cv::Vec3f>(y, x) = cv::Vec3f(p[0], p[1], p[2]);
            if (p[3] >= 200) {
                mean += v.at<cv::Vec3f>(y, x);
                ++cnt;
            }
        }
    // the border colour is averaged, single bright pixels would draw stripes
    cv::Mat fk, num, den;
    known.convertTo(fk, CV_32F);
    cv::Mat k3;
    cv::merge(std::vector<cv::Mat>{fk, fk, fk}, k3);
    cv::GaussianBlur(v.mul(k3), num, {0, 0}, W / 170.0);
    cv::GaussianBlur(fk, den, {0, 0}, W / 170.0);
    if (cnt > 0) mean *= 1.0 / cnt;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            float d = den.at<float>(y, x);
            v.at<cv::Vec3f>(y, x) = d > 0.02f ? num.at<cv::Vec3f>(y, x) * (1 / d) : mean;
        }
    // red-black over-relaxation
    std::vector<float> cy(H + 1);
    for (int y = 0; y <= H; ++y) cy[y] = (float)std::sin(kPi * y / H);   // cos(lat) at the row borders
    std::vector<cv::Point> todo[2];
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            if (!known.at<uchar>(y, x)) todo[(x + y) & 1].push_back({x, y});
    for (int it = 0; it < 900 && !(todo[0].empty() && todo[1].empty()); ++it) {
        const float om = it < 20 ? 1.0f : 1.93f;
        for (auto& list : todo)
            for (auto& pt : list) {
                const int x = pt.x, y = pt.y;
                const float wx = 1 / (float)std::sin(kPi * (y + 0.5) / H), wu = cy[y], wd = cy[y + 1];
                cv::Vec3f a = (v.at<cv::Vec3f>(y, x ? x - 1 : W - 1) + v.at<cv::Vec3f>(y, x + 1 < W ? x + 1 : 0)) * wx;
                if (y > 0) a += v.at<cv::Vec3f>(y - 1, x) * wu;
                if (y + 1 < H) a += v.at<cv::Vec3f>(y + 1, x) * wd;
                a *= 1 / (2 * wx + (y > 0 ? wu : 0) + (y + 1 < H ? wd : 0));
                v.at<cv::Vec3f>(y, x) += (a - v.at<cv::Vec3f>(y, x)) * om;
            }
    }
    return v;
}

// Marks the uncovered areas to be filled (255) in a small panorama.
cv::Mat chooseFill(const cv::Mat& empty, Fill mode) {
    const int W = empty.cols, H = empty.rows;
    if (mode == Fill::All) return empty.clone();
    cv::Mat out = cv::Mat::zeros(H, W, CV_8U);
    if (mode == Fill::None) return out;
    cv::Mat lab;
    int n = cv::connectedComponents(empty, lab, 4);
    std::vector<int> parent(n);
    for (int k = 0; k < n; ++k) parent[k] = k;
    std::function<int(int)> root = [&](int k) { return parent[k] == k ? k : parent[k] = root(parent[k]); };
    auto join = [&](int a, int b) { if (a && b) parent[root(a)] = root(b); };
    for (int y = 0; y < H; ++y) join(lab.at<int>(y, 0), lab.at<int>(y, W - 1));
    for (int y : {0, H - 1})
        for (int x = 0; x < W / 2; ++x) join(lab.at<int>(y, x), lab.at<int>(y, x + W / 2));
    std::vector<double> area(n, 0);
    for (int y = 0; y < H; ++y) {
        double c = std::sin(kPi * (y + 0.5) / H) * kPi / 2 / (double(H) * W);
        for (int x = 0; x < W; ++x)
            if (lab.at<int>(y, x)) area[root(lab.at<int>(y, x))] += c;
    }
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            if (lab.at<int>(y, x) && area[root(lab.at<int>(y, x))] < 0.04) out.at<uchar>(y, x) = 255;
    return out;
}

// Largest rectangle without empty pixels.
cv::Rect largestRect(const cv::Mat& ok) {
    std::vector<int> h(ok.cols + 1, 0);
    cv::Rect best;
    for (int y = 0; y < ok.rows; ++y) {
        for (int x = 0; x < ok.cols; ++x) h[x] = ok.at<uchar>(y, x) ? h[x] + 1 : 0;
        std::vector<int> st;
        for (int x = 0; x <= ok.cols; ++x) {
            while (!st.empty() && h[st.back()] >= h[x]) {
                int hh = h[st.back()];
                st.pop_back();
                int l = st.empty() ? 0 : st.back() + 1;
                if (hh * (x - l) > best.area()) best = cv::Rect(l, y - hh + 1, x - l, hh);
            }
            st.push_back(x);
        }
    }
    return best;
}

}  // namespace

RenderResult render(const std::string& alignmentPath, const RenderOptions& o, const ProgressFn& progress) {
    RenderResult res;
    try {
        auto report = [&](double f, const char* stage) {
            if (progress && !progress(f, stage)) throw Cancelled();
        };
        report(0, "Preparing");
        Alignment A;
        if (!loadAlignment(A, alignmentPath)) {
            res.error = "The analysis of this sphere is missing or damaged.";
            return res;
        }
        const int threads = resolveThreads(o.threads);
        const std::string tmp = o.workDir.empty() ? dirOf(o.outPath) : o.workDir;
        auto toWorld = [&](double yaw) { return rotZ(-yaw * kDeg) * rotX(o.pitch * kDeg) * rotY(o.roll * kDeg); };

        // small version: finds the covered area and the colours for gaps
        const int LW = 1024, LH = LW / 2;
        cv::Mat small(LH, LW, CV_8UC4);
        double yaw = o.yaw;
        SphereRenderer(A, toWorld(yaw), LW, o.adaptiveExposure, o.cacheBytes, threads, tmp)
            .run(cv::Rect(0, 0, LW, LH), small, [&](double f) { report(0.12 * f, "Preparing"); }, nullptr);
        cv::Mat alpha, empty;
        cv::extractChannel(small, alpha, 3);
        empty = alpha == 0;
        double cov = 0;
        for (int y = 0; y < LH; ++y) cov += (LW - cv::countNonZero(empty.row(y))) * std::sin(kPi * (y + 0.5) / LH);
        res.coverage = cov * kPi / 2 / (double(LH) * LW);
        if (res.coverage <= 0) {
            res.error = "Nothing to show: no photo could be placed.";
            return res;
        }
        cv::Mat fillMask = chooseFill(empty, o.fill), open = empty & ~fillMask;
        double openArea = 0;
        for (int y = 0; y < LH; ++y) openArea += cv::countNonZero(open.row(y)) * std::sin(kPi * (y + 0.5) / LH);
        openArea *= kPi / 2 / (double(LH) * LW);
        Crop crop = o.crop == Crop::Auto ? (openArea < 0.01 ? Crop::Full : Crop::Covered) : o.crop;
        if (crop == Crop::Full || cv::countNonZero(open) == 0) crop = Crop::Full;
        cv::Rect2d part(0, 0, 1, 1);     // saved part of the sphere
        if (crop != Crop::Full) {
            // turn the largest empty gap to the back so that the image does not wrap around
            std::vector<char> col(LW, 0);
            for (int x = 0; x < LW; ++x) col[x] = cv::countNonZero(open.col(x)) < LH;
            int gap = 0, gapEnd = 0;
            for (int x = 0, run = 0; x < 2 * LW; ++x) {
                run = col[x % LW] ? 0 : std::min(run + 1, LW);
                if (run > gap) {
                    gap = run;
                    gapEnd = x % LW;
                }
            }
            if (gap > 0) {
                int centre = (gapEnd + 1 + (LW - gap) / 2) % LW, shift = centre - LW / 2;   // new centre column
                yaw += shift * 360.0 / LW;
                auto roll = [&](cv::Mat& m) {
                    cv::Mat r(m.size(), m.type());
                    int s = ((shift % LW) + LW) % LW;
                    if (!s) return;
                    m.colRange(s, LW).copyTo(r.colRange(0, LW - s));
                    m.colRange(0, s).copyTo(r.colRange(LW - s, LW));
                    m = r;
                };
                roll(small);
                roll(fillMask);
                roll(open);
            }
            cv::Mat ok = ~open;
            cv::Rect r;
            if (crop == Crop::Clean) {
                cv::Mat e;
                cv::erode(ok, e, cv::Mat::ones(3, 3, CV_8U), {-1, -1}, 1, cv::BORDER_REPLICATE);
                r = largestRect(e);
            } else
                r = cv::boundingRect(ok);
            if (r.width < 8 || r.height < 8) r = cv::boundingRect(ok);
            part = cv::Rect2d(double(r.x) / LW, double(r.y) / LH, double(r.width) / LW, double(r.height) / LH);
        }
        while (yaw > 180) yaw -= 360;
        while (yaw <= -180) yaw += 360;

        int W = o.width > 0 ? o.width : (int)std::lround(A.nativeDensity() * 2 * kPi);
        W = std::min(W, 64000);
        double mp = double(W) * (W / 2) * part.area() / 1e6;
        if (o.maxMegapixels > 0 && mp > o.maxMegapixels) W = (int)(W * std::sqrt(o.maxMegapixels / mp));
        W = std::max(512, W / 32 * 32);
        const int H = W / 2;
        cv::Rect area((int)std::floor(part.x * W), (int)std::floor(part.y * H), 0, 0);
        area.width = std::min(W, (int)std::ceil((part.x + part.width) * W)) - area.x;
        area.height = std::min(H, (int)std::ceil((part.y + part.height) * H)) - area.y;

        const bool png = o.outPath.size() > 4 && o.outPath.substr(o.outPath.size() - 4) == ".png";
        const bool transparent = png && cv::countNonZero(open) > 0;
        // Everything not next to a large empty area is filled. That includes gaps of a few
        // pixels between photos, which are invisible in the small version.
        const bool filling = o.fill != Fill::None;
        cv::Mat fillColor, noFill;
        if (filling) {
            fillColor = harmonicFill(small);
            cv::dilate(open, noFill, cv::Mat::ones(3, 3, CV_8U), {-1, -1}, 2);
        }
        BigImage img;
        img.create(area.height, area.width, transparent ? CV_8UC4 : CV_8UC3, tmp);
        auto finish = [&](cv::Mat& t, const cv::Rect& r) {
            for (int y = 0; y < r.height; ++y) {
                cv::Vec4b* p = t.ptr<cv::Vec4b>(y);
                double v = (r.y + y + 0.5) * LH / H - 0.5;
                int y0 = std::min(std::max((int)std::floor(v), 0), LH - 1), y1 = std::min(y0 + 1, LH - 1);
                float b = (float)std::min(std::max(v - y0, 0.0), 1.0);
                for (int x = 0; x < r.width; ++x) {
                    if (p[x][3] == 255) continue;
                    double u = (r.x + x + 0.5) * LW / W - 0.5;
                    int x0 = (int)std::floor(u);
                    float a = (float)(u - x0);
                    int xa = (x0 + LW) % LW, xb = (x0 + 1) % LW;
                    if (filling && !noFill.at<uchar>(b < 0.5f ? y0 : y1, a < 0.5f ? xa : xb)) {
                        cv::Vec3f c = (fillColor.at<cv::Vec3f>(y0, xa) * (1 - a) + fillColor.at<cv::Vec3f>(y0, xb) * a) * (1 - b) +
                                      (fillColor.at<cv::Vec3f>(y1, xa) * (1 - a) + fillColor.at<cv::Vec3f>(y1, xb) * a) * b;
                        float k = p[x][3] / 255.f;
                        k = k * k * (3 - 2 * k);
                        for (int q = 0; q < 3; ++q) p[x][q] = cv::saturate_cast<uchar>(p[x][q] * k + c[q] * (1 - k));
                        p[x][3] = 255;
                    } else if (p[x][3] < 2) p[x] = cv::Vec4b(0, 0, 0, 0);
                    else p[x][3] = 255;
                }
            }
        };
        SphereRenderer R(A, toWorld(yaw), W, o.adaptiveExposure, o.cacheBytes, threads, tmp);
        R.run(area, img.m, [&](double f) { report(0.12 + 0.70 * f, "Rendering"); }, finish);
        report(0.83, "Saving");

        res.width = area.width;
        res.height = area.height;
        res.fullWidth = W;
        res.fullHeight = H;
        res.left = area.x;
        res.top = area.y;
        res.yaw = yaw;
        PanoMeta meta{W, H, area.x, area.y, o.heading >= 0 ? std::fmod(o.heading + yaw + 720, 360.0) : -1};
        if (!writeImage(o.outPath, img.m, o.quality, &meta, res.error)) return res;
        cv::Mat bgr = img.m;
        BigImage flat;
        if (transparent && (!o.tilesPath.empty() || !o.previewPath.empty())) {
            flat.create(area.height, area.width, CV_8UC3, tmp);
            cv::cvtColor(img.m, flat.m, cv::COLOR_BGRA2BGR);
            bgr = flat.m;
        }
        if (!o.previewPath.empty()) cv::imwrite(o.previewPath, shrinkTo(bgr, 2048), {cv::IMWRITE_JPEG_QUALITY, 88});
        report(0.92, "Preparing the viewer");
        if (!o.tilesPath.empty() && !writeTiles(bgr, W, H, area.x, area.y, o.tilesPath, threads, res.error)) return res;
        res.ok = true;
    } catch (const std::exception& e) {
        res.error = errorText(e);
    }
    return res;
}

}  // namespace spherescan
