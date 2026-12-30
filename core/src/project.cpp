// Views of a finished panorama: cube faces, normal photos, little planets.
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>

#include <fstream>
#include <sstream>

#include "image.hpp"
#include "model.hpp"
#include "parallel.hpp"

namespace spherescan {

namespace {

struct Pano {
    BigImage img;
    PanoGeometry g;
    std::string error;

    bool open(const std::string& path, const PanoGeometry& geo, const std::string& tmp) {
        if (!readBig(path, img, tmp, true)) {
            error = "Cannot read the panorama.";
            return false;
        }
        g = geo;
        if (g.fullWidth <= 0) g = {img.m.cols, std::max(img.m.rows, img.m.cols / 2), 0, std::max(0, img.m.cols / 2 - img.m.rows) / 2};
        // the file may have been rounded by a pixel
        g.fullWidth = std::max(g.fullWidth, img.m.cols);
        g.fullHeight = std::max(g.fullHeight, img.m.rows);
        return true;
    }

    // dst: BGRA, transparent where the panorama has no picture. dir returns directions in the panorama's frame.
    // `density`: output pixels per radian, chooses the prefiltered level.
    void sample(const std::function<cv::Vec3d(double, double)>& dir, const cv::Rect& r, double density, const std::vector<cv::Mat>& levels,
                cv::Mat& dst) const {
        double src = g.fullWidth / (2 * kPi);
        size_t l = 0;
        while (l + 1 < levels.size() && src / (2 << l) >= density * 0.8) ++l;
        const cv::Mat& m = levels[l];
        const double kx = double(m.cols) / img.m.cols, ky = double(m.rows) / img.m.rows;
        const bool wrap = img.m.cols == g.fullWidth;
        dst = cv::Mat::zeros(r.size(), CV_8UC4);
        // cubic interpolation (Catmull-Rom) written out: it has to wrap around the back and cross the poles
        auto cubic = [](float t, float* w) {
            float t2 = t * t, t3 = t2 * t;
            w[0] = -0.5f * t3 + t2 - 0.5f * t;
            w[1] = 1.5f * t3 - 2.5f * t2 + 1;
            w[2] = -1.5f * t3 + 2 * t2 + 0.5f * t;
            w[3] = 0.5f * t3 - 0.5f * t2;
        };
        const int cn = m.channels();
        for (int y = 0; y < r.height; ++y)
            for (int x = 0; x < r.width; ++x) {
                cv::Vec3d d = dir(r.x + x, r.y + y);
                double u = (lonOf(d) + kPi) / (2 * kPi) * g.fullWidth - g.left, v = (kPi / 2 - latOf(d)) / kPi * g.fullHeight - g.top;
                if (!wrap && (u < 0 || u > img.m.cols)) continue;
                if ((v < 0 && g.top > 0) || (v > img.m.rows && g.top + img.m.rows < g.fullHeight)) continue;
                u = u * kx - 0.5;
                v = v * ky - 0.5;
                int x0 = (int)std::floor(u), y0 = (int)std::floor(v);
                float wx[4], wy[4], s[4] = {0, 0, 0, 0};
                cubic((float)(u - x0), wx);
                cubic((float)(v - y0), wy);
                for (int j = 0; j < 4; ++j) {
                    int yy = y0 - 1 + j, shift = 0;
                    if (yy < 0) {
                        shift = g.top == 0 && wrap ? m.cols / 2 : 0;
                        yy = shift ? -1 - yy : 0;
                    } else if (yy >= m.rows) {
                        shift = g.top + img.m.rows >= g.fullHeight && wrap ? m.cols / 2 : 0;
                        yy = shift ? 2 * m.rows - 1 - yy : m.rows - 1;
                    }
                    const uchar* p = m.ptr<uchar>(yy);
                    for (int i = 0; i < 4; ++i) {
                        int xx = x0 - 1 + i + shift;
                        if (wrap) xx = (xx % m.cols + m.cols) % m.cols;
                        else xx = std::min(std::max(xx, 0), m.cols - 1);
                        float w = wx[i] * wy[j];
                        for (int c = 0; c < cn; ++c) s[c] += w * p[cn * xx + c];
                    }
                }
                cv::Vec4b& o = dst.at<cv::Vec4b>(y, x);
                for (int c = 0; c < 3; ++c) o[c] = cv::saturate_cast<uchar>(s[c]);
                o[3] = cn == 4 ? cv::saturate_cast<uchar>(s[3]) : 255;
            }
    }

    std::vector<cv::Mat> pyramid(double density) const {
        std::vector<cv::Mat> p{img.m};
        double src = g.fullWidth / (2 * kPi);
        while (src / 2 >= density * 0.8 && p.back().rows > 64 && p.size() < 8) {
            cv::Mat h;
            cv::resize(p.back(), h, cv::Size((p.back().cols + 1) / 2, (p.back().rows + 1) / 2), 0, 0, cv::INTER_AREA);
            p.push_back(h);
            src /= 2;
        }
        return p;
    }
};

bool isPngPath(const std::string& p) { return p.size() > 4 && p.substr(p.size() - 4) == ".png"; }

bool saveView(const std::string& path, const cv::Mat& bgra, int quality, std::string& err) {
    if (isPngPath(path)) {
        cv::Mat a;
        cv::extractChannel(bgra, a, 3);
        if (cv::countNonZero(a < 255)) return writeImage(path, bgra, quality, nullptr, err);
    }
    cv::Mat bgr;
    cv::cvtColor(bgra, bgr, cv::COLOR_BGRA2BGR);
    return writeImage(path, bgr, quality, nullptr, err);
}

struct Face { const char* name; cv::Vec3d f, r, u; };   // seen from the centre: direction, right, up

bool saveText(const std::string& path, const std::string& text) {
    std::ofstream f(path, std::ios::binary);
    f << text;
    return bool(f.flush());
}

// The cube as a 3D model (y up, front = -z as in OpenGL, three.js and the usual OBJ importers),
// edge length 2, centre at the origin, faces visible from the inside.
bool saveCubeModel(const Face* faces, const std::string& ext, const std::string& dir) {
    std::ostringstream obj, mtl;
    obj << "# Cube seen from its centre: put the camera at 0 0 0\nmtllib cube.mtl\no cube\n";
    auto gl = [](const cv::Vec3d& v) { return cv::Vec3d(v[0], v[2], -v[1]); };
    for (int k = 0; k < 6; ++k) {
        const Face& f = faces[k];
        for (int c = 0; c < 4; ++c) {   // bottom left, bottom right, top right, top left: counterclockwise from inside
            cv::Vec3d v = gl(f.f + f.r * (c == 1 || c == 2 ? 1 : -1) + f.u * (c >= 2 ? 1 : -1));
            obj << "v " << v[0] << " " << v[1] << " " << v[2] << "\n";
        }
    }
    obj << "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n";
    for (int k = 0; k < 6; ++k) {
        cv::Vec3d n = gl(-faces[k].f);
        obj << "vn " << n[0] << " " << n[1] << " " << n[2] << "\n";
    }
    for (int k = 0; k < 6; ++k) {
        obj << "usemtl " << faces[k].name << "\nf";
        for (int c = 1; c <= 4; ++c) obj << " " << 4 * k + c << "/" << c << "/" << k + 1;
        obj << "\n";
        mtl << "newmtl " << faces[k].name << "\nKa 0 0 0\nKd 1 1 1\nKe 1 1 1\nillum 0\nmap_Kd " << faces[k].name << ext
            << "\nmap_Ke " << faces[k].name << ext << "\n\n";
    }
    std::ostringstream t;
    t << "Six images of a 360 degree sphere\n"
         "=================================\n\n"
         "Placed as the walls of a cube they show the complete sphere to a camera in the\n"
         "centre of the cube. Every image covers exactly 90 x 90 degrees.\n\n"
         "Ready-made model: import cube.obj (Blender, Unity, Unreal, Godot, three.js, ...)\n"
         "and put the camera at the origin (0, 0, 0). Scale it as you like.\n\n"
         "Placing the images yourself (y up, -z forward, cube with edge length S centred at\n"
         "the origin, camera in the origin, each image S x S and facing the centre):\n\n"
         "  image    centre         the image's right side   the image's top edge\n"
         "                          points towards           points towards\n"
         "  front    (0, 0, -S/2)   +x (right)               +y (up)\n"
         "  right    (S/2, 0, 0)    +z (back)                +y (up)\n"
         "  back     (0, 0, S/2)    -x (left)                +y (up)\n"
         "  left     (-S/2, 0, 0)   -z (front)               +y (up)\n"
         "  top      (0, S/2, 0)    +x (right)               +z (back)\n"
         "  bottom   (0, -S/2, 0)   +x (right)               -z (front)\n\n"
         "The top edge of \"front\" touches the bottom edge of \"top\", the bottom edge of\n"
         "\"front\" touches the top edge of \"bottom\".\n\n"
         "Tips: use an unlit (emissive) material, clamp the textures at the edges (no\n"
         "repeat), and leave them in sRGB. As a skybox (OpenGL cube map) the images are\n"
         "+x right, -x left, +y top, -y bottom, +z back, -z front.\n";
    return saveText(dir + "/cube.obj", obj.str()) && saveText(dir + "/cube.mtl", mtl.str()) && saveText(dir + "/README.txt", t.str());
}

}  // namespace

CubeResult makeCube(const std::string& panoPath, const PanoGeometry& geo, const std::string& outDir, const CubeOptions& o, const ProgressFn& progress) {
    CubeResult res;
    try {
        auto report = [&](double f, const char* s) {
            if (progress && !progress(f, s)) throw Cancelled();
        };
        report(0, "Reading panorama");
        Pano p;
        if (!p.open(panoPath, geo, outDir)) {
            res.error = p.error;
            return res;
        }
        // full detail in the middle of a face needs width / pi pixels
        int N = o.size > 0 ? o.size : (int)std::ceil(p.g.fullWidth / kPi / 16) * 16;
        N = std::min(std::max(N, 64), 16384);
        res.size = N;
        const cv::Vec3d X(1, 0, 0), Y(0, 1, 0), Z(0, 0, 1);
        const Face faces[6] = {{"front", Y, X, Z}, {"right", X, -Y, Z}, {"back", -Y, -X, Z},
                               {"left", -X, Y, Z}, {"top", Z, X, -Y}, {"bottom", -Z, X, Y}};
        const double density = N / 2.0;
        auto levels = p.pyramid(density);
        cv::Matx33d R = rotZ(-o.yaw * kDeg);
        for (int k = 0; k < 6; ++k) {
            const Face& f = faces[k];
            BigImage face;
            face.create(N, N, CV_8UC4, outDir);
            const int T = 256, tiles = (N + T - 1) / T;
            runParallel(tiles, resolveThreads(0), [&](double q) { report((k + 0.8 * q) / 6, f.name); }, [&](int t) {
                cv::Rect r(0, t * T, N, std::min(T, N - t * T));
                cv::Mat s;
                p.sample([&](double x, double y) {
                    double a = 2 * (x + 0.5) / N - 1, b = 2 * (y + 0.5) / N - 1;
                    return R * (f.f + f.r * a - f.u * b);
                }, r, density, levels, s);
                s.copyTo(face.m(r));
            });
            std::string file = std::string(f.name) + (o.format == "png" ? ".png" : ".jpg");
            if (!saveView(outDir + "/" + file, face.m, o.quality, res.error)) return res;
            res.files.push_back(file);
        }
        if (o.model) {
            if (!saveCubeModel(faces, o.format == "png" ? ".png" : ".jpg", outDir)) {
                res.error = "Cannot save the cube model (storage full?).";
                return res;
            }
            for (const char* f : {"cube.obj", "cube.mtl", "README.txt"}) res.files.push_back(f);
        }
        res.ok = true;
    } catch (const std::exception& e) {
        res.error = errorText(e);
    }
    return res;
}

bool makeView(const std::string& panoPath, const PanoGeometry& geo, const std::string& outPath, const ViewOptions& o, std::string& err) {
    try {
        Pano p;
        if (!p.open(panoPath, geo, dirOf(outPath))) {
            err = p.error;
            return false;
        }
        const int W = std::min(std::max(o.width, 16), 16384), H = std::min(std::max(o.height, 16), 16384);
        const double fov = std::min(std::max(o.fov, 5.0), o.planet ? 330.0 : 150.0) * kDeg;
        const double f = o.planet ? 0.5 * W / (2 * std::tan(fov / 4)) : 0.5 * W / std::tan(fov / 2);
        cv::Matx33d R = rotZ(-o.yaw * kDeg) * rotX(o.pitch * kDeg) * rotY(o.roll * kDeg);
        auto levels = p.pyramid(f);
        cv::Mat out(H, W, CV_8UC4);
        const int T = 128;
        runParallel((H + T - 1) / T, resolveThreads(0), nullptr, [&](int t) {
            cv::Rect r(0, t * T, W, std::min(T, H - t * T));
            cv::Mat s;
            p.sample([&](double x, double y) {
                double a = (x + 0.5 - 0.5 * W) / f, b = (y + 0.5 - 0.5 * H) / f;
                if (!o.planet) return R * cv::Vec3d(a, 1, -b);
                double q = std::hypot(a, b), th = 2 * std::atan(q / 2), k = q > 1e-12 ? std::sin(th) / q : 1;
                return R * cv::Vec3d(a * k, std::cos(th), -b * k);
            }, r, o.planet ? f : f, levels, s);
            s.copyTo(out(r));
        });
        return saveView(outPath, out, o.quality, err);
    } catch (const std::exception& e) {
        err = errorText(e);
        return false;
    }
}

bool makeTiles(const std::string& panoPath, const PanoGeometry& geo, const std::string& tilesPath, const std::string& previewPath, std::string& err) {
    try {
        Pano p;
        if (!p.open(panoPath, geo, dirOf(tilesPath))) {
            err = p.error;
            return false;
        }
        BigImage flat;
        cv::Mat m = p.img.m;
        if (m.channels() == 4) {
            flat.create(m.rows, m.cols, CV_8UC3, dirOf(tilesPath));
            cv::cvtColor(m, flat.m, cv::COLOR_BGRA2BGR);
            m = flat.m;
        }
        if (!previewPath.empty()) cv::imwrite(previewPath, shrinkTo(m, 2048), {cv::IMWRITE_JPEG_QUALITY, 88});
        return writeTiles(m, p.g.fullWidth, p.g.fullHeight, p.g.left, p.g.top, tilesPath, 0, err);
    } catch (const std::exception& e) {
        err = errorText(e);
        return false;
    }
}

}  // namespace spherescan
