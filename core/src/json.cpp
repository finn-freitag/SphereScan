#include "spherescan/json.hpp"

#include <opencv2/core.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "image.hpp"

namespace spherescan {

namespace {

// OpenCV's parser knows neither "\/" nor "\u0041" nor "1E-5", all common in JSON written by other libraries.
std::string plainJson(const std::string& s) {
    std::string o;
    o.reserve(s.size());
    bool quoted = false;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (!quoted) {
            quoted = c == '"';
            o += c == 'E' ? 'e' : c;     // outside of strings E only occurs in numbers
        } else if (c == '\\' && i + 1 < s.size()) {
            char n = s[++i];
            if (n == '/') o += n;
            else if (n == 'u' && i + 4 < s.size()) {
                auto hex = [&](size_t at) { return (unsigned)std::strtoul(s.substr(at, 4).c_str(), nullptr, 16); };
                unsigned u = hex(i + 1);
                i += 4;
                if (u >= 0xD800 && u < 0xDC00 && i + 6 < s.size() && s[i + 1] == '\\' && s[i + 2] == 'u') {
                    u = 0x10000 + ((u - 0xD800) << 10) + (hex(i + 3) & 0x3FF);
                    i += 6;
                }
                if (u < 0x20) o += ' ';
                else if (u == '"' || u == '\\') o += '\\', o += char(u);
                else if (u < 0x80) o += char(u);
                else if (u < 0x800) o += char(0xC0 | u >> 6), o += char(0x80 | (u & 63));
                else if (u < 0x10000) o += char(0xE0 | u >> 12), o += char(0x80 | (u >> 6 & 63)), o += char(0x80 | (u & 63));
                else o += char(0xF0 | u >> 18), o += char(0x80 | (u >> 12 & 63)), o += char(0x80 | (u >> 6 & 63)), o += char(0x80 | (u & 63));
            } else o += c, o += n;
        } else {
            quoted = c != '"';
            o += c;
        }
    }
    return o;
}

cv::FileStorage parse(const std::string& s) {
    return cv::FileStorage(plainJson(s), cv::FileStorage::READ | cv::FileStorage::MEMORY | cv::FileStorage::FORMAT_JSON);
}
template <typename T>
void rd(const cv::FileNode& n, const char* k, T& v) {
    if (!n[k].empty() && (n[k].isReal() || n[k].isInt())) v = (T)(double)n[k];
}
void rd(const cv::FileNode& n, const char* k, bool& v) {
    if (!n[k].empty() && (n[k].isReal() || n[k].isInt())) v = (double)n[k] != 0;
}
std::string str(const cv::FileNode& n, const char* k, const std::string& def = "") {
    return !n[k].empty() && n[k].isString() ? (std::string)n[k] : def;
}

struct Out {
    std::string s = "{";
    void key(const char* k) { s += (s.size() > 1 ? ",\"" : "\"") + std::string(k) + "\":"; }
    static std::string quote(const std::string& v) {
        std::string o = "\"";
        for (char c : v) {
            if (c == '"' || c == '\\') o += '\\', o += c;
            else if ((unsigned char)c < 32) o += ' ';
            else o += c;
        }
        return o + "\"";
    }
    Out& put(const char* k, const std::string& v) { key(k); s += quote(v); return *this; }
    Out& put(const char* k, bool v) { key(k); s += v ? "true" : "false"; return *this; }
    Out& put(const char* k, int v) { key(k); s += std::to_string(v); return *this; }
    Out& put(const char* k, double v) {
        char b[40];
        std::snprintf(b, sizeof b, "%.6g", std::isfinite(v) ? v : 0.0);
        for (char* c = b; *c; ++c)
            if (*c == ',') *c = '.';
        key(k);
        s += b;
        return *this;
    }
    Out& put(const char* k, const std::vector<std::string>& v) {
        key(k);
        s += "[";
        for (size_t i = 0; i < v.size(); ++i) s += (i ? "," : "") + quote(v[i]);
        s += "]";
        return *this;
    }
    std::string done() const { return s + "}"; }
};

std::string failure(const std::string& e) { return Out().put("ok", false).put("error", e).done(); }

PanoGeometry geometry(const cv::FileNode& n, const std::string& file) {
    PanoGeometry g;
    cv::FileNode q = n["geometry"];
    if (!q.empty()) {
        rd(q, "fullWidth", g.fullWidth);
        rd(q, "fullHeight", g.fullHeight);
        rd(q, "left", g.left);
        rd(q, "top", g.top);
    } else {
        int w, h;
        if (!readPanoGeometry(file, g, w, h)) g = PanoGeometry();
    }
    return g;
}

template <typename F>
std::string guarded(F f) {
    try {
        return f();
    } catch (const std::exception& e) {
        return failure(errorText(e));
    }
}

}  // namespace

std::string analyzeJson(const std::string& manifest, const std::string& alignment, const std::string& preview, const ProgressFn& p) {
    return guarded([&] {
        cv::FileStorage fs = parse(manifest);
        std::vector<InputImage> in;
        for (const auto& n : fs["images"]) {
            InputImage im;
            im.path = str(n, "path");
            rd(n, "focal35", im.focal35);
            rd(n, "focalPx", im.focalPx);
            cv::FileNode q = n["q"];
            if (q.isSeq() && q.size() == 4) {
                im.hasRotation = true;
                for (int k = 0; k < 4; ++k) im.q[k] = (double)q[k];
            }
            in.push_back(im);
        }
        AnalyzeOptions o;
        cv::FileNode n = fs["options"];
        if (!n.empty()) {
            rd(n, "registrationMaxDim", o.registrationMaxDim);
            rd(n, "maxFeatures", o.maxFeatures);
            rd(n, "seamWidth", o.seamWidth);
            rd(n, "estimateFocal", o.estimateFocal);
            rd(n, "estimateDistortion", o.estimateDistortion);
            rd(n, "localAlign", o.localAlign);
            rd(n, "level", o.level);
            rd(n, "exposure", o.exposure);
            rd(n, "threads", o.threads);
        }
        o.registrationMaxDim = std::min(std::max(o.registrationMaxDim, 600), 3200);
        o.maxFeatures = std::min(std::max(o.maxFeatures, 500), 12000);
        o.seamWidth = std::min(std::max(o.seamWidth, 512), 4096);
        AnalyzeResult r = analyze(in, o, alignment, preview, p);
        return Out().put("ok", r.ok).put("error", r.error).put("warnings", r.warnings).put("imagesUsed", r.imagesUsed)
            .put("imagesTotal", r.imagesTotal).put("imagesBySensor", r.imagesBySensor).put("rmsPx", r.rmsPx).put("rmsLocalPx", r.rmsLocalPx)
            .put("focalPx", r.focalPx).put("k1", r.k1).put("k2", r.k2).put("nativeWidth", r.nativeWidth).put("coverage", r.coverage).done();
    });
}

std::string renderJson(const std::string& alignment, const std::string& options, const ProgressFn& p) {
    return guarded([&] {
        cv::FileStorage fs = parse(options);
        cv::FileNode n = fs.root();
        RenderOptions o;
        o.outPath = str(n, "out");
        o.previewPath = str(n, "preview");
        o.tilesPath = str(n, "tiles");
        rd(n, "width", o.width);
        rd(n, "maxMegapixels", o.maxMegapixels);
        rd(n, "quality", o.quality);
        o.quality = std::min(std::max(o.quality, 10), 100);
        std::string c = str(n, "crop"), f = str(n, "fill");
        o.crop = c == "full" ? Crop::Full : c == "covered" ? Crop::Covered : c == "clean" ? Crop::Clean : Crop::Auto;
        o.fill = f == "none" ? Fill::None : f == "all" ? Fill::All : Fill::Auto;
        rd(n, "yaw", o.yaw);
        rd(n, "pitch", o.pitch);
        rd(n, "roll", o.roll);
        rd(n, "adaptiveExposure", o.adaptiveExposure);
        o.adaptiveExposure = std::min(std::max(o.adaptiveExposure, 0.0), 1.0);
        rd(n, "heading", o.heading);
        double mb = 1024;
        rd(n, "cacheMB", mb);
        o.cacheBytes = size_t(std::max(64.0, mb)) << 20;
        rd(n, "threads", o.threads);
        RenderResult r = render(alignment, o, p);
        return Out().put("ok", r.ok).put("error", r.error).put("width", r.width).put("height", r.height).put("fullWidth", r.fullWidth)
            .put("fullHeight", r.fullHeight).put("left", r.left).put("top", r.top).put("coverage", r.coverage).put("yaw", r.yaw).done();
    });
}

std::string cubeJson(const std::string& options, const ProgressFn& p) {
    return guarded([&] {
        cv::FileStorage fs = parse(options);
        cv::FileNode n = fs.root();
        CubeOptions o;
        rd(n, "size", o.size);
        rd(n, "quality", o.quality);
        rd(n, "yaw", o.yaw);
        rd(n, "model", o.model);
        o.format = str(n, "format", "jpg") == "png" ? "png" : "jpg";
        std::string in = str(n, "in");
        CubeResult r = makeCube(in, geometry(n, in), str(n, "outDir", "."), o, p);
        return Out().put("ok", r.ok).put("error", r.error).put("size", r.size).put("files", r.files).done();
    });
}

std::string viewJson(const std::string& options) {
    return guarded([&] {
        cv::FileStorage fs = parse(options);
        cv::FileNode n = fs.root();
        ViewOptions o;
        rd(n, "width", o.width);
        rd(n, "height", o.height);
        rd(n, "yaw", o.yaw);
        rd(n, "pitch", o.pitch);
        rd(n, "roll", o.roll);
        rd(n, "fov", o.fov);
        rd(n, "planet", o.planet);
        rd(n, "quality", o.quality);
        std::string in = str(n, "in"), err;
        bool ok = makeView(in, geometry(n, in), str(n, "out"), o, err);
        return Out().put("ok", ok).put("error", err).done();
    });
}

std::string tilesJson(const std::string& options) {
    return guarded([&] {
        cv::FileStorage fs = parse(options);
        cv::FileNode n = fs.root();
        std::string in = str(n, "in"), err;
        bool ok = makeTiles(in, geometry(n, in), str(n, "out"), str(n, "preview"), err);
        return Out().put("ok", ok).put("error", err).done();
    });
}

std::string infoJson(const std::string& path) {
    return guarded([&] {
        PanoGeometry g;
        int w = 0, h = 0;
        bool sphere = readPanoGeometry(path, g, w, h);
        if (w <= 0) return failure("Unknown image format.");
        return Out().put("ok", true).put("width", w).put("height", h).put("photoSphere", sphere).put("fullWidth", g.fullWidth)
            .put("fullHeight", g.fullHeight).put("left", g.left).put("top", g.top).done();
    });
}

}  // namespace spherescan
