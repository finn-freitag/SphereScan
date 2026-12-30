#include <opencv2/imgcodecs.hpp>

#include <cstdlib>
#include <mutex>
#include <thread>

#include "model.hpp"

namespace spherescan {

std::string version() { return "0.1.0"; }

bool debugEnabled() {
    static const bool on = [] { const char* e = std::getenv("SPS_DEBUG"); return e && *e; }();
    return on;
}

void debugImage(const std::string& name, const cv::Mat& img) {
    if (debugEnabled()) cv::imwrite(std::string(std::getenv("SPS_DEBUG")) + "/" + name, img);
}

int resolveThreads(int t) {
    if (t > 0) return t;
    int n = (int)std::thread::hardware_concurrency();
    return n > 0 ? n : 4;
}

cv::Matx33d expSO3(const cv::Vec3d& w) {
    double t = cv::norm(w);
    double a = t > 1e-9 ? std::sin(t) / t : 1 - t * t / 6;
    double b = t > 1e-9 ? (1 - std::cos(t)) / (t * t) : 0.5 - t * t / 24;
    cv::Matx33d K(0, -w[2], w[1], w[2], 0, -w[0], -w[1], w[0], 0);
    return cv::Matx33d::eye() + K * a + K * K * b;
}

cv::Vec3d logSO3(const cv::Matx33d& R) {
    cv::Vec3d v(R(2, 1) - R(1, 2), R(0, 2) - R(2, 0), R(1, 0) - R(0, 1));
    double s = 0.5 * cv::norm(v), c = 0.5 * (R(0, 0) + R(1, 1) + R(2, 2) - 1);
    double t = std::atan2(s, c);
    if (s > 1e-7) return v * (0.5 * t / s);
    if (c > 0) return v * 0.5;
    // half turn: axis from the symmetric part
    int k = R(0, 0) > R(1, 1) ? (R(0, 0) > R(2, 2) ? 0 : 2) : (R(1, 1) > R(2, 2) ? 1 : 2);
    cv::Vec3d a(R(0, k), R(1, k), R(2, k));
    a[k] += 1;
    return unit(a) * kPi;
}

cv::Matx33d nearestRotation(const cv::Matx33d& M) {
    cv::Matx31d w;
    cv::Matx33d u, vt;
    cv::SVD::compute(M, w, u, vt);
    cv::Matx33d R = u * vt;
    if (cv::determinant(R) < 0) {
        for (int i = 0; i < 3; ++i) u(i, 2) = -u(i, 2);
        R = u * vt;
    }
    return R;
}

cv::Matx33d quatToR(const double q0[4]) {
    double n = std::sqrt(q0[0] * q0[0] + q0[1] * q0[1] + q0[2] * q0[2] + q0[3] * q0[3]);
    if (n < 1e-9) return cv::Matx33d::eye();
    double w = q0[0] / n, x = q0[1] / n, y = q0[2] / n, z = q0[3] / n;
    return {1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y),
            2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x),
            2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)};
}

const float* lutToLinear() {
    static float t[256];
    static std::once_flag once;
    std::call_once(once, [] { for (int v = 0; v < 256; ++v) t[v] = (float)srgbToLinear(v / 255.0); });
    return t;
}

const float* lutToDisplay() {
    static std::vector<float> t;
    static std::once_flag once;
    std::call_once(once, [] {
        t.resize(4 * kDispSteps + 2);
        // identity up to the knee, then a smooth roll-off that reaches white at 4x
        const double knee = 0.9;
        for (size_t i = 0; i < t.size(); ++i) {
            double v = double(i) / kDispSteps, d = linearToSrgb(v);
            if (d > knee) {
                double range = 1 - knee, over = d - knee;
                d = knee + range * (1 - std::exp(-over / range)) / (1 - std::exp(-(linearToSrgb(4.0) - knee) / range));
            }
            t[i] = (float)std::min(d, 1.0);
        }
    });
    return t.data();
}

double Alignment::nativeDensity() const {
    std::vector<double> d;
    for (auto& im : images)
        if (im.used) d.push_back(groups[im.group].lens.f * im.fs);
    if (d.empty()) return 1000;
    std::nth_element(d.begin(), d.begin() + d.size() / 2, d.end());
    return d[d.size() / 2];
}

double exposureAt(const Alignment& A, const cv::Vec3d& d, double adaptive) {
    if (A.expoMap.empty()) return 0;
    const cv::Mat& m = A.expoMap;
    double x = (lonOf(d) + kPi) / (2 * kPi) * m.cols - 0.5, y = (kPi / 2 - latOf(d)) / kPi * m.rows - 0.5;
    int x0 = (int)std::floor(x), y0 = (int)std::floor(y);
    double a = x - x0, b = y - y0;
    auto at = [&](int xx, int yy) {
        yy = std::min(std::max(yy, 0), m.rows - 1);
        return (double)m.at<float>(yy, (xx % m.cols + m.cols) % m.cols);
    };
    double v = (1 - b) * ((1 - a) * at(x0, y0) + a * at(x0 + 1, y0)) + b * ((1 - a) * at(x0, y0 + 1) + a * at(x0 + 1, y0 + 1));
    return adaptive * v + (1 - adaptive) * A.expoMean;
}

// The seam masks are stored as one PNG next to the JSON file.
static std::string maskPath(const std::string& p) { return p + ".masks.png"; }

bool saveAlignment(const Alignment& a, const std::string& path) {
    cv::FileStorage fs(path, cv::FileStorage::WRITE | cv::FileStorage::FORMAT_JSON);
    if (!fs.isOpened()) return false;
    fs << "format" << "spherescan-alignment-1";
    fs << "groups" << "[";
    for (auto& g : a.groups)
        fs << "{" << "width" << g.width << "height" << g.height << "f" << g.lens.f << "cx" << g.lens.cx << "cy"
           << g.lens.cy << "k1" << g.lens.k1 << "k2" << g.lens.k2 << "f0" << g.f0 << "vig1" << g.vig1 << "vig2"
           << g.vig2 << "}";
    fs << "]";
    int mw = 0, mh = 0;
    for (auto& im : a.images) {
        mw = std::max(mw, im.mask.cols);
        mh += im.mask.rows;
    }
    cv::Mat masks = cv::Mat::zeros(std::max(mh, 1), std::max(mw, 1), CV_8U);
    int y = 0;
    fs << "images" << "[";
    for (auto& im : a.images) {
        fs << "{" << "path" << im.path << "width" << im.width << "height" << im.height << "group" << im.group
           << "used" << (int)im.used << "visual" << (int)im.visual << "R" << cv::Mat(im.R) << "fs" << im.fs << "gain"
           << cv::Mat(im.gain) << "gainXY" << cv::Mat(im.gainXY) << "sharp" << im.sharp;
        if (!im.warpX.empty()) fs << "warpX" << im.warpX << "warpY" << im.warpY;
        if (!im.mask.empty()) {
            fs << "maskY" << y << "maskW" << im.mask.cols << "maskH" << im.mask.rows;
            im.mask.copyTo(masks(cv::Rect(0, y, im.mask.cols, im.mask.rows)));
            y += im.mask.rows;
        }
        fs << "}";
    }
    fs << "]";
    if (!a.expoMap.empty()) fs << "expoMap" << a.expoMap;
    fs << "expoMean" << a.expoMean << "coverage" << a.coverage;
    fs << "warnings" << "[";
    for (auto& w : a.warnings) fs << w;
    fs << "]";
    fs.release();
    return cv::imwrite(maskPath(path), masks);
}

bool loadAlignment(Alignment& a, const std::string& path) {
    cv::FileStorage fs(path, cv::FileStorage::READ);
    if (!fs.isOpened() || (std::string)fs["format"] != "spherescan-alignment-1") return false;
    cv::Mat masks = cv::imread(maskPath(path), cv::IMREAD_GRAYSCALE);
    if (masks.empty()) return false;
    a = Alignment();
    for (const auto& n : fs["groups"]) {
        CameraGroup g;
        g.width = (int)n["width"];
        g.height = (int)n["height"];
        g.lens.f = (double)n["f"];
        g.lens.cx = (double)n["cx"];
        g.lens.cy = (double)n["cy"];
        g.lens.k1 = (double)n["k1"];
        g.lens.k2 = (double)n["k2"];
        g.f0 = (double)n["f0"];
        g.vig1 = (double)n["vig1"];
        g.vig2 = (double)n["vig2"];
        g.lens.finish(g.width, g.height);
        a.groups.push_back(g);
    }
    for (const auto& n : fs["images"]) {
        ImageModel im;
        im.path = (std::string)n["path"];
        im.width = (int)n["width"];
        im.height = (int)n["height"];
        im.group = (int)n["group"];
        im.used = (int)n["used"] != 0;
        im.visual = (int)n["visual"] != 0;
        cv::Mat m;
        n["R"] >> m;
        for (int k = 0; k < 9; ++k) im.R.val[k] = m.at<double>(k / 3, k % 3);
        im.fs = (double)n["fs"];
        n["gain"] >> m;
        for (int k = 0; k < 3; ++k) im.gain[k] = m.at<double>(k);
        n["gainXY"] >> m;
        for (int k = 0; k < kGainTerms; ++k) im.gainXY[k] = m.at<double>(k);
        im.sharp = (double)n["sharp"];
        if (!n["warpX"].empty()) {
            n["warpX"] >> im.warpX;
            n["warpY"] >> im.warpY;
        }
        if (!n["maskY"].empty()) {
            cv::Rect r(0, (int)n["maskY"], (int)n["maskW"], (int)n["maskH"]);
            if ((r & cv::Rect(0, 0, masks.cols, masks.rows)) != r) return false;
            im.mask = masks(r).clone();
        }
        a.images.push_back(im);
    }
    if (!fs["expoMap"].empty()) fs["expoMap"] >> a.expoMap;
    a.expoMean = (double)fs["expoMean"];
    a.coverage = (double)fs["coverage"];
    for (const auto& w : fs["warnings"]) a.warnings.push_back((std::string)w);
    return true;
}

}  // namespace spherescan
