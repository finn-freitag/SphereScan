#include "image.hpp"

#include <fcntl.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <sys/mman.h>
#include <unistd.h>

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

#include "model.hpp"

namespace spherescan {

std::string errorText(const std::exception& e) {
    if (auto* c = dynamic_cast<const cv::Exception*>(&e))
        return c->code == cv::Error::StsNoMem ? "Not enough memory." : "Internal error: " + c->err.substr(0, 160) + " (" + c->func + ")";
    if (dynamic_cast<const std::bad_alloc*>(&e)) return "Not enough memory.";
    return e.what();
}

std::string dirOf(const std::string& path) {
    size_t p = path.find_last_of('/');
    return p == std::string::npos ? "." : p == 0 ? "/" : path.substr(0, p);
}

void BigImage::release() {
    m.release();
    if (p_) munmap(p_, len_);
    p_ = nullptr;
}

void BigImage::create(int rows, int cols, int type, const std::string& dir) {
    release();
    size_t step = (size_t)cols * CV_ELEM_SIZE(type);
    len_ = step * rows;
    if (len_ > (size_t(48) << 20)) {
        std::string t = (dir.empty() ? std::string(".") : dir) + "/spherescan-XXXXXX";
        std::vector<char> name(t.begin(), t.end());
        name.push_back(0);
        int fd = mkstemp(name.data());
        if (fd < 0) throw std::runtime_error("Cannot create a temporary file.");
        unlink(name.data());
        // reserve the space now: writing to a mapped file on a full disk would crash
        if (posix_fallocate(fd, 0, (off_t)len_) != 0) {
            close(fd);
            throw std::runtime_error("Not enough free storage (" + std::to_string(len_ >> 20) + " MB needed).");
        }
        void* p = mmap(nullptr, len_, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        close(fd);
        if (p == MAP_FAILED) throw std::runtime_error("Out of memory.");
        p_ = p;
        m = cv::Mat(rows, cols, type, p, step);
    } else {
        m.create(rows, cols, type);
        m.setTo(cv::Scalar::all(0));
    }
}

static bool readFile(const std::string& path, std::vector<uchar>& b, size_t limit = 0) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    const long len = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (len <= 0 || len == LONG_MAX) {   // empty, or not a regular file
        std::fclose(f);
        return false;
    }
    size_t n = (size_t)len;
    if (limit) n = std::min(n, limit);
    b.resize(n);
    bool ok = n > 0 && std::fread(b.data(), 1, n, f) == n;
    std::fclose(f);
    return ok;
}

static uint32_t be(const uchar* p, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; ++i) v = v << 8 | p[i];
    return v;
}

static bool isPng(const std::vector<uchar>& b) { return b.size() > 33 && !std::memcmp(b.data(), "\x89PNG\r\n\x1a\n", 8); }

static bool headerSize(const std::vector<uchar>& b, int& w, int& h, bool& alpha) {
    alpha = false;
    if (isPng(b)) {
        w = (int)be(&b[16], 4);
        h = (int)be(&b[20], 4);
        alpha = b[25] == 6 || b[25] == 4;
        return true;
    }
    if (b.size() < 4 || b[0] != 0xFF || b[1] != 0xD8) return false;
    for (size_t p = 2; p + 9 < b.size();) {
        if (b[p] != 0xFF) return false;
        int m = b[p + 1];
        if (m == 0xFF) {
            ++p;
            continue;
        }
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            h = (int)be(&b[p + 5], 2);
            w = (int)be(&b[p + 7], 2);
            return true;
        }
        p += 2 + be(&b[p + 2], 2);
    }
    return false;
}

bool imageSize(const std::string& path, int& w, int& h) {
    std::vector<uchar> b;
    bool a;
    return (readFile(path, b, size_t(1) << 20) && headerSize(b, w, h, a)) || (readFile(path, b) && headerSize(b, w, h, a));
}

bool readBig(const std::string& path, BigImage& out, const std::string& tmpDir, bool wantAlpha) {
    std::vector<uchar> b;
    if (!readFile(path, b)) return false;
    int w = 0, h = 0;
    bool alpha = false;
    if (!headerSize(b, w, h, alpha) || w <= 0 || h <= 0) {   // other formats: plain decoding
        cv::Mat t = cv::imdecode(b, cv::IMREAD_COLOR);
        if (t.empty()) return false;
        out.create(t.rows, t.cols, t.type(), tmpDir);
        t.copyTo(out.m);
        return true;
    }
    alpha = alpha && wantAlpha;
    out.create(h, w, alpha ? CV_8UC4 : CV_8UC3, tmpDir);
    const uchar* mapped = out.m.data;
    cv::Mat dst = out.m;
    cv::imdecode(b, alpha ? cv::IMREAD_UNCHANGED : cv::IMREAD_COLOR | cv::IMREAD_IGNORE_ORIENTATION, &dst);
    if (dst.empty()) return false;
    if (dst.data != mapped) {   // decoded elsewhere (e.g. 16 bit files)
        if (dst.size() != out.m.size()) return false;
        if (dst.depth() == CV_16U) dst.convertTo(dst, CV_8U, 1 / 257.0);
        if (dst.type() != out.m.type()) return false;
        dst.copyTo(out.m);
    }
    return true;
}

cv::Mat shrinkTo(const cv::Mat& img, int maxDim) {
    double s = double(maxDim) / std::max(img.cols, img.rows);
    cv::Mat r;
    if (s >= 1) return img.clone();
    cv::resize(img, r, cv::Size(std::max(1, (int)std::lround(img.cols * s)), std::max(1, (int)std::lround(img.rows * s))), 0, 0, cv::INTER_AREA);
    return r;
}

// ------------------------------------------------------------------ photo sphere metadata

static std::string xmpPacket(const PanoMeta& m, int w, int h) {
    auto tag = [](const char* k, const std::string& v) { return std::string(" GPano:") + k + "=\"" + v + "\""; };
    std::string s = "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
                    "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
                    "<rdf:Description rdf:about=\"\" xmlns:GPano=\"http://ns.google.com/photos/1.0/panorama/\"";
    s += tag("UsePanoramaViewer", "True") + tag("ProjectionType", "equirectangular") + tag("StitchingSoftware", "SphereScan");
    s += tag("FullPanoWidthPixels", std::to_string(m.fullWidth)) + tag("FullPanoHeightPixels", std::to_string(m.fullHeight));
    s += tag("CroppedAreaImageWidthPixels", std::to_string(w)) + tag("CroppedAreaImageHeightPixels", std::to_string(h));
    s += tag("CroppedAreaLeftPixels", std::to_string(m.left)) + tag("CroppedAreaTopPixels", std::to_string(m.top));
    s += tag("PosePitchDegrees", "0.0") + tag("PoseRollDegrees", "0.0");
    if (m.heading >= 0) {
        char b[32];
        std::snprintf(b, sizeof b, "%.1f", m.heading);
        for (char* c = b; *c; ++c)
            if (*c == ',') *c = '.';
        s += tag("PoseHeadingDegrees", b);
    }
    return s + "/></rdf:RDF></x:xmpmeta>\n<?xpacket end=\"r\"?>";
}

static uint32_t crc32(const uchar* p, size_t n) {
    uint32_t c = ~0u;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k) c = c >> 1 ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}

bool writeImage(const std::string& path, const cv::Mat& img, int quality, const PanoMeta* meta, std::string& err) {
    const bool png = path.size() > 4 && path.substr(path.size() - 4) == ".png";
    const std::string part = path + (png ? ".part.png" : ".part.jpg");
    std::vector<int> par;
    if (png) par = {cv::IMWRITE_PNG_COMPRESSION, 4};
    else {
        par = {cv::IMWRITE_JPEG_QUALITY, quality};
        // full colour resolution: red edges and foliage stay crisp
#if CV_VERSION_MAJOR > 4 || CV_VERSION_MINOR >= 7      // older versions always halve the colour resolution
        if (quality >= 90) par.insert(par.end(), {cv::IMWRITE_JPEG_SAMPLING_FACTOR, cv::IMWRITE_JPEG_SAMPLING_FACTOR_444});
#endif
    }
    bool ok = false;
    try {
        ok = cv::imwrite(part, img, par);
    } catch (const std::exception&) {
    }
    if (!ok) {
        std::remove(part.c_str());
        err = "Cannot save the image (storage full?).";
        return false;
    }
    if (meta) {
        std::string x = xmpPacket(*meta, img.cols, img.rows);
        std::vector<uchar> ins;
        size_t at;
        if (png) {
            std::string d = std::string("iTXt") + "XML:com.adobe.xmp" + std::string(5, '\0') + x;
            uint32_t n = (uint32_t)d.size() - 4, c = crc32((const uchar*)d.data(), d.size());
            for (int k = 3; k >= 0; --k) ins.push_back(uchar(n >> (8 * k)));
            ins.insert(ins.end(), d.begin(), d.end());
            for (int k = 3; k >= 0; --k) ins.push_back(uchar(c >> (8 * k)));
            at = 33;   // after IHDR
        } else {
            std::string d = std::string("http://ns.adobe.com/xap/1.0/") + '\0' + x;
            uint32_t n = (uint32_t)d.size() + 2;
            ins = {0xFF, 0xE1, uchar(n >> 8), uchar(n)};
            ins.insert(ins.end(), d.begin(), d.end());
            at = 2;    // after SOI
            uchar h[6];
            if (FILE* f = std::fopen(part.c_str(), "rb")) {   // keep a JFIF header in front
                if (std::fread(h, 1, 6, f) == 6 && h[2] == 0xFF && h[3] == 0xE0) at = 4 + be(h + 4, 2);
                std::fclose(f);
            }
        }
        const std::string part2 = path + ".part";
        FILE *a = std::fopen(part.c_str(), "rb"), *b = std::fopen(part2.c_str(), "wb");
        ok = a && b;
        std::vector<uchar> buf(1 << 20);
        if (ok) ok = std::fread(buf.data(), 1, at, a) == at && std::fwrite(buf.data(), 1, at, b) == at && std::fwrite(ins.data(), 1, ins.size(), b) == ins.size();
        while (ok) {
            size_t n = std::fread(buf.data(), 1, buf.size(), a);
            if (!n) break;
            ok = std::fwrite(buf.data(), 1, n, b) == n;
        }
        if (a) std::fclose(a);
        if (b && std::fclose(b) != 0) ok = false;
        std::remove(part.c_str());
        ok = ok && std::rename(part2.c_str(), path.c_str()) == 0;
        if (!ok) std::remove(part2.c_str());
    } else
        ok = std::rename(part.c_str(), path.c_str()) == 0;
    if (!ok) err = "Cannot save the image (storage full?).";
    return ok;
}

bool readPanoGeometry(const std::string& path, PanoGeometry& g, int& width, int& height) {
    if (!imageSize(path, width, height)) return false;
    std::vector<uchar> b;
    if (!readFile(path, b, size_t(1) << 20)) return false;
    const std::string s(b.begin(), b.end());
    auto num = [&](const char* key) {
        // attribute (GPano:Key="123") or element (<GPano:Key>123<)
        size_t p = s.find(std::string("GPano:") + key);
        if (p == std::string::npos) return -1;
        p += 6 + std::strlen(key);
        while (p < s.size() && (s[p] == '=' || s[p] == '"' || s[p] == '\'' || s[p] == '>' || s[p] == ' ')) ++p;
        return p < s.size() && std::isdigit((unsigned char)s[p]) ? std::atoi(s.c_str() + p) : -1;
    };
    int fw = num("FullPanoWidthPixels"), fh = num("FullPanoHeightPixels");
    int cw = num("CroppedAreaImageWidthPixels");
    if (fw <= 0 || fh <= 0) return false;
    // files are often resized without updating the metadata
    double k = cw > 0 ? double(width) / cw : double(width) / fw;
    g.fullWidth = (int)std::lround(fw * k);
    g.fullHeight = (int)std::lround(fh * k);
    g.left = (int)std::lround(std::max(0, num("CroppedAreaLeftPixels")) * k);
    g.top = (int)std::lround(std::max(0, num("CroppedAreaTopPixels")) * k);
    return g.fullWidth >= width && g.fullHeight >= height && g.left + width <= g.fullWidth + 1 && g.top + height <= g.fullHeight + 1;
}

// ------------------------------------------------------------------ tile pyramid
//
// File layout (little endian):
//   char[4]  "SPHT"
//   u32      version (1)
//   u32      width, height           saved image
//   u32      fullWidth, fullHeight, left, top   its place in the whole sphere
//   u32      tileSize                core size of a tile (512)
//   u32      levels                  level k is downscaled by 2^k
//   per level: u32 width, height, cols, rows
//   per tile (level major, then row major): u64 offset, u32 length   (JPEG bytes)
//   tile data
// Every tile has a border of one extra pixel on all four sides, copied from its
// neighbours (around the back of the sphere for complete panoramas), so that
// texture filtering shows no lines between tiles.
bool writeTiles(const cv::Mat& img, int fullWidth, int fullHeight, int left, int top, const std::string& path, int threads,
                std::string& err) {
    if (img.empty() || img.type() != CV_8UC3) {
        err = "tiles: invalid image";
        return false;
    }
    const int T = 512;
    const bool wrap = img.cols == fullWidth;
    struct Level { cv::Mat m; int cols, rows; };
    std::vector<Level> lv;
    lv.push_back({img, (img.cols + T - 1) / T, (img.rows + T - 1) / T});
    while (std::max(lv.back().m.cols, lv.back().m.rows) > 1024) {
        const cv::Mat& p = lv.back().m;
        cv::Mat h;
        cv::resize(p, h, cv::Size((p.cols + 1) / 2, (p.rows + 1) / 2), 0, 0, cv::INTER_AREA);
        lv.push_back({h, (h.cols + T - 1) / T, (h.rows + T - 1) / T});
    }
    struct Job { int l, x, y; };
    std::vector<Job> jobs;
    for (int l = 0; l < (int)lv.size(); ++l)
        for (int y = 0; y < lv[l].rows; ++y)
            for (int x = 0; x < lv[l].cols; ++x) jobs.push_back({l, x, y});
    std::vector<std::vector<uchar>> data(jobs.size());
    cv::parallel_for_(cv::Range(0, (int)jobs.size()), [&](const cv::Range& rg) {
        for (int k = rg.start; k < rg.end; ++k) {
            const cv::Mat& m = lv[jobs[k].l].m;
            int x0 = jobs[k].x * T, y0 = jobs[k].y * T, w = std::min(T, m.cols - x0), h = std::min(T, m.rows - y0);
            cv::Mat t(h + 2, w + 2, CV_8UC3);
            for (int y = 0; y < h + 2; ++y) {
                const cv::Vec3b* s = m.ptr<cv::Vec3b>(std::min(std::max(y0 + y - 1, 0), m.rows - 1));
                cv::Vec3b* d = t.ptr<cv::Vec3b>(y);
                std::copy(s + x0, s + x0 + w, d + 1);
                d[0] = x0 > 0 ? s[x0 - 1] : s[wrap ? m.cols - 1 : 0];
                d[w + 1] = x0 + w < m.cols ? s[x0 + w] : s[wrap ? 0 : m.cols - 1];
            }
            cv::imencode(".jpg", t, data[k], {cv::IMWRITE_JPEG_QUALITY, 90});
        }
    }, resolveThreads(threads));
    std::vector<uchar> hdr{'S', 'P', 'H', 'T'};
    auto put = [&](uint64_t v, int n) {
        for (int k = 0; k < n; ++k) hdr.push_back(uchar(v >> (8 * k)));
    };
    for (int v : {1, img.cols, img.rows, fullWidth, fullHeight, left, top, T, (int)lv.size()}) put((uint64_t)v, 4);
    for (auto& l : lv)
        for (int v : {l.m.cols, l.m.rows, l.cols, l.rows}) put((uint64_t)v, 4);
    uint64_t off = hdr.size() + jobs.size() * 12;
    for (auto& d : data) {
        put(off, 8);
        put(d.size(), 4);
        off += d.size();
    }
    const std::string tmp = path + ".part";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    bool ok = f && std::fwrite(hdr.data(), 1, hdr.size(), f) == hdr.size();
    for (auto& d : data) ok = ok && std::fwrite(d.data(), 1, d.size(), f) == d.size();
    if (f) ok = (std::fclose(f) == 0) && ok;
    ok = ok && std::rename(tmp.c_str(), path.c_str()) == 0;
    if (!ok) {
        std::remove(tmp.c_str());
        err = "Cannot save the viewer data (storage full?).";
    }
    return ok;
}

}  // namespace spherescan
