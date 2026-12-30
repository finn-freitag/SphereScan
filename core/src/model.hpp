// Internal data model: cameras on the sphere, warps, photometry.
#pragma once

#include <opencv2/core.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

#include "spherescan/spherescan.hpp"

namespace spherescan {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180;

int resolveThreads(int t);

struct Cancelled : std::runtime_error {
    Cancelled() : std::runtime_error("Cancelled.") {}
};

// ------------------------------------------------------------------ rotations

cv::Matx33d expSO3(const cv::Vec3d& w);
cv::Vec3d logSO3(const cv::Matx33d& R);
cv::Matx33d nearestRotation(const cv::Matx33d& M);
cv::Matx33d quatToR(const double q[4]);
inline cv::Matx33d rotZ(double a) {
    double c = std::cos(a), s = std::sin(a);
    return {c, -s, 0, s, c, 0, 0, 0, 1};
}
inline cv::Matx33d rotX(double a) {
    double c = std::cos(a), s = std::sin(a);
    return {1, 0, 0, 0, c, -s, 0, s, c};
}
inline cv::Matx33d rotY(double a) {
    double c = std::cos(a), s = std::sin(a);
    return {c, 0, s, 0, 1, 0, -s, 0, c};
}
inline cv::Vec3d unit(const cv::Vec3d& v) { return v * (1.0 / std::max(1e-300, cv::norm(v))); }
inline double angleBetween(const cv::Vec3d& a, const cv::Vec3d& b) {
    return std::atan2(cv::norm(a.cross(b)), a.dot(b));
}

inline cv::Vec3d sphereDir(double lon, double lat) {
    double c = std::cos(lat);
    return {c * std::sin(lon), c * std::cos(lon), std::sin(lat)};
}
inline double lonOf(const cv::Vec3d& d) { return std::atan2(d[0], d[1]); }
inline double latOf(const cv::Vec3d& d) { return std::atan2(d[2], std::hypot(d[0], d[1])); }

// ------------------------------------------------------------------ camera

// Pinhole with radial distortion (in normalized image coordinates). Beyond the
// image corner the distortion polynomial is continued linearly: polynomials
// fold back outside the calibrated area, which would show parts twice.
struct Lens {
    double f = 1000, cx = 0, cy = 0, k1 = 0, k2 = 0;
    double rLim = 10, dLim = 10, slope = 1;  // set by finish()

    double poly(double r) const { double r2 = r * r; return r * (1 + r2 * (k1 + r2 * k2)); }
    double dpoly(double r) const { double r2 = r * r; return 1 + r2 * (3 * k1 + r2 * 5 * k2); }
    void finish(int width, int height) {
        double corner = std::hypot(std::max(cx, width - 1 - cx), std::max(cy, height - 1 - cy)) / f;
        double r = 0, step = corner / 256;
        while (r < corner * 1.6 && poly(r) < corner * 1.03) {
            if (dpoly(r + step) < 0.25) break;
            r += step;
        }
        rLim = r;
        dLim = poly(r);
        slope = std::max(0.25, dpoly(r));
    }
    double distort(double r) const { return r <= rLim ? poly(r) : dLim + slope * (r - rLim); }
    double undistort(double d) const {
        if (d >= dLim) return rLim + (d - dLim) / slope;
        double r = d;
        for (int i = 0; i < 12; ++i) {
            double e = poly(r) - d;
            r -= e / std::max(0.2, dpoly(r));
            if (std::abs(e) < 1e-12) break;
        }
        return r;
    }
    // camera direction -> pixel; false (and a far away pixel) behind the camera
    bool project(const cv::Vec3d& c, double fs, cv::Point2d& p) const {
        double rho = std::hypot(c[0], c[1]);
        if (c[2] <= 0.05 * rho || c[2] <= 1e-9) {
            double s = rho > 1e-12 ? 40 * f * fs / rho : 0;
            p = {cx + c[0] * s, cy + c[1] * s};
            return false;
        }
        double x = c[0] / c[2], y = c[1] / c[2], r = std::hypot(x, y);
        double s = f * fs * (r > 1e-9 ? distort(r) / r : 1.0);
        p = {cx + x * s, cy + y * s};
        return true;
    }
    cv::Vec3d unproject(const cv::Point2d& p, double fs) const {
        double x = (p.x - cx) / (f * fs), y = (p.y - cy) / (f * fs), d = std::hypot(x, y);
        double s = d > 1e-9 ? undistort(d) / d : 1.0;
        return unit({x * s, y * s, 1.0});
    }
};

struct CameraGroup {   // photos with the same size and focal length
    int width = 0, height = 0;
    Lens lens;
    double f0 = 0;                 // initial focal length
    bool knownFocal = false;
    double vig1 = 0, vig2 = 0;     // log vignetting: vig1 r^2 + vig2 r^4, r = 1 in the corner
};

constexpr int kGainTerms = 5;      // x, y, x^2, xy, y^2 (image coordinates -1..1)

struct ImageModel {
    std::string path;
    int width = 0, height = 0, group = 0;
    bool used = false, hasPrior = false, visual = false;
    cv::Matx33d prior = cv::Matx33d::eye();
    cv::Matx33d R = cv::Matx33d::eye();    // camera -> world
    double fs = 1;                         // individual focal scale (focus breathing)
    cv::Mat warpX, warpY;                  // CV_32F grid, displacement in units of f: photo pixel = ideal + warp * f
    cv::Vec3d gain{0, 0, 0};               // log gain per channel (b, g, r)
    cv::Vec<double, kGainTerms> gainXY = cv::Vec<double, kGainTerms>::all(0);
    double sharp = 1;                      // relative sharpness of the photo
    cv::Mat mask;                          // CV_8U, area of this photo used in the panorama

    cv::Vec3d axis() const { return {R(0, 2), R(1, 2), R(2, 2)}; }
};

struct Alignment {
    std::vector<CameraGroup> groups;
    std::vector<ImageModel> images;
    cv::Mat expoMap;       // CV_32F equirect, smooth log exposure of the photos
    double expoMean = 0;
    double coverage = 0;
    std::vector<std::string> warnings;

    const CameraGroup& grp(int i) const { return groups[images[i].group]; }
    // native density of the panorama: pixels per radian in the image centre
    double nativeDensity() const;
};

// Bilinear sample of a grid stretched over the image (nodes on the borders).
inline float sampleGrid(const cv::Mat& g, double x, double y, int w, int h) {
    double gx = std::min(std::max(x / (w - 1), 0.0), 1.0) * (g.cols - 1);
    double gy = std::min(std::max(y / (h - 1), 0.0), 1.0) * (g.rows - 1);
    int x0 = std::min((int)gx, g.cols - 2), y0 = std::min((int)gy, g.rows - 2);
    float a = (float)(gx - x0), b = (float)(gy - y0);
    const float *p = g.ptr<float>(y0) + x0, *q = g.ptr<float>(y0 + 1) + x0;
    return (1 - b) * ((1 - a) * p[0] + a * p[1]) + b * ((1 - a) * q[0] + a * q[1]);
}

// World direction -> pixel of photo i (including the local warp).
inline bool worldToImage(const Alignment& A, int i, const cv::Vec3d& d, cv::Point2d& p) {
    const ImageModel& im = A.images[i];
    const CameraGroup& g = A.groups[im.group];
    cv::Vec3d c(im.R(0, 0) * d[0] + im.R(1, 0) * d[1] + im.R(2, 0) * d[2],
                im.R(0, 1) * d[0] + im.R(1, 1) * d[1] + im.R(2, 1) * d[2],
                im.R(0, 2) * d[0] + im.R(1, 2) * d[1] + im.R(2, 2) * d[2]);
    if (!g.lens.project(c, im.fs, p)) return false;
    if (!im.warpX.empty()) {
        double f = g.lens.f;
        cv::Point2d q = p;
        p.x += f * sampleGrid(im.warpX, q.x, q.y, im.width, im.height);
        p.y += f * sampleGrid(im.warpY, q.x, q.y, im.width, im.height);
    }
    return true;
}
inline cv::Vec3d imageToWorld(const Alignment& A, int i, const cv::Point2d& p0) {
    const ImageModel& im = A.images[i];
    const CameraGroup& g = A.groups[im.group];
    cv::Point2d p = p0;
    if (!im.warpX.empty())
        for (int k = 0; k < 3; ++k) {
            p.x = p0.x - g.lens.f * sampleGrid(im.warpX, p.x, p.y, im.width, im.height);
            p.y = p0.y - g.lens.f * sampleGrid(im.warpY, p.x, p.y, im.width, im.height);
        }
    return im.R * g.lens.unproject(p, im.fs);
}
inline bool inside(const cv::Point2d& p, int w, int h, double margin = 0) {
    return p.x >= margin && p.y >= margin && p.x <= w - 1 - margin && p.y <= h - 1 - margin;
}

bool saveAlignment(const Alignment& a, const std::string& path);
bool loadAlignment(Alignment& a, const std::string& path);

// ------------------------------------------------------------------ photometry

inline double srgbToLinear(double v) {
    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}
inline double linearToSrgb(double v) {
    return v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055;
}
const float* lutToLinear();               // 256 entries
// linear light 0..4 -> display value 0..1 (sRGB with a soft shoulder instead of hard clipping)
const float* lutToDisplay();              // 4 * kDispSteps + 2 entries
constexpr int kDispSteps = 4096;
inline float toDisplay(float lin) {
    const float* t = lutToDisplay();
    float x = std::min(std::max(lin, 0.0f), 3.999f) * kDispSteps;
    int i = (int)x;
    float a = x - i;
    return t[i] + a * (t[i + 1] - t[i]);
}

// log of the luminance falloff/brightness model of photo i at pixel p, without the channel gain
inline double spatialGain(const Alignment& A, int i, const cv::Point2d& p) {
    const ImageModel& im = A.images[i];
    const CameraGroup& g = A.groups[im.group];
    double x = 2 * p.x / (im.width - 1) - 1, y = 2 * p.y / (im.height - 1) - 1;
    double hw = 0.5 * im.width, hh = 0.5 * im.height, r2 = (x * x * hw * hw + y * y * hh * hh) / (hw * hw + hh * hh);
    const auto& b = im.gainXY;
    return r2 * (g.vig1 + r2 * g.vig2) + b[0] * x + b[1] * y + b[2] * x * x + b[3] * x * y + b[4] * y * y;
}
// target log exposure in world direction d
double exposureAt(const Alignment& A, const cv::Vec3d& d, double adaptive);

// ------------------------------------------------------------------ working data of the analysis

struct WorkImage {
    // features in full resolution pixels
    std::vector<cv::Point2f> kp;
    cv::Mat desc;          // CV_8U n x 128
    cv::Mat color;         // CV_8UC3 small copy
    cv::Mat gray;          // CV_8U small copy
    double scale = 1;      // full resolution pixels per small pixel
    double sharp = 0;
};
inline cv::Point2d toFull(const cv::Point2d& s, double scale) {
    return {(s.x + 0.5) * scale - 0.5, (s.y + 0.5) * scale - 0.5};
}
inline cv::Point2d toSmall(const cv::Point2d& f, double scale) {
    return {(f.x + 0.5) / scale - 0.5, (f.y + 0.5) / scale - 0.5};
}

struct Match {
    cv::Point2f a, b;      // full resolution pixels in photo i / j
    float w = 1;
};
struct Pair {
    int i = 0, j = 0;
    std::vector<Match> m;
    cv::Matx33d Rij;       // camera j -> camera i
    int inliers = 0;
};

using Tick = std::function<void(double)>;   // progress within a stage, throws Cancelled

void loadPhotos(Alignment& A, std::vector<WorkImage>& w, const AnalyzeOptions& o, const Tick& tick);

std::vector<Pair> matchPhotos(const Alignment& A, const std::vector<WorkImage>& w, const AnalyzeOptions& o,
                              bool refine, const Tick& tick);
double searchFocalScale(const Alignment& A, const std::vector<Pair>& pairs);
void initRotations(Alignment& A, std::vector<Pair>& pairs);
double bundleAdjust(Alignment& A, const std::vector<Pair>& pairs, const AnalyzeOptions& o, double pxScale,
                    const Tick& tick);
void alignToGravity(Alignment& A);
void levelByVerticals(Alignment& A, const std::vector<WorkImage>& w);
double alignLocally(Alignment& A, const std::vector<WorkImage>& w, const AnalyzeOptions& o, const Tick& tick);
void solvePhotometry(Alignment& A, const std::vector<WorkImage>& w, const AnalyzeOptions& o);
void findSeams(Alignment& A, const std::vector<WorkImage>& w, const AnalyzeOptions& o, const Tick& tick);

bool debugEnabled();
void debugImage(const std::string& name, const cv::Mat& img);   // into the folder $SPS_DEBUG

}  // namespace spherescan
