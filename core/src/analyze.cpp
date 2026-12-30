// The analysis: from photos to an alignment file that render() turns into panoramas.
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>

#include "image.hpp"
#include "model.hpp"

namespace spherescan {

static std::string count(int n) { return n == 1 ? "1 photo" : std::to_string(n) + " photos"; }

AnalyzeResult analyze(const std::vector<InputImage>& input, const AnalyzeOptions& o, const std::string& alignmentPath,
                      const std::string& previewPath, const ProgressFn& progress) {
    AnalyzeResult res;
    res.imagesTotal = (int)input.size();
    if (input.empty()) {
        res.error = "No photos.";
        return res;
    }
    try {
        double lo = 0, hi = 0;
        const char* stage = "";
        auto t0 = std::chrono::steady_clock::now();
        Tick tick = [&](double f) {
            if (progress && !progress(lo + (hi - lo) * std::min(1.0, f), stage)) throw Cancelled();
        };
        auto begin = [&](const char* s, double a, double b) {
            if (debugEnabled())
                std::fprintf(stderr, "[%6.1f s] %s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), s);
            stage = s;
            lo = a;
            hi = b;
            tick(0);
        };
        Alignment A;
        for (auto& in : input) {
            ImageModel im;
            im.path = in.path;
            im.hasPrior = in.hasRotation;
            if (in.hasRotation) im.R = im.prior = quatToR(in.q);
            A.images.push_back(im);
        }
        std::vector<WorkImage> w;
        begin("Reading photos", 0, 0.34);
        loadPhotos(A, w, o, tick);
        int broken = 0;
        for (size_t i = 0; i < input.size(); ++i) {
            ImageModel& im = A.images[i];
            if (im.width <= 0) {
                ++broken;
                im.width = im.height = 1;
                im.hasPrior = false;
                im.group = -1;
                continue;
            }
            const double diag = std::hypot(im.width, im.height);
            bool known = input[i].focalPx > 0 || input[i].focal35 > 0;
            double f = input[i].focalPx > 0 ? input[i].focalPx : (input[i].focal35 > 0 ? input[i].focal35 : 26.0) / 43.2666 * diag;
            im.group = -1;
            for (size_t g = 0; g < A.groups.size(); ++g)
                if (A.groups[g].width == im.width && A.groups[g].height == im.height && A.groups[g].knownFocal == known &&
                    std::abs(A.groups[g].f0 / f - 1) < 0.02) im.group = (int)g;
            if (im.group < 0) {
                CameraGroup g;
                g.width = im.width;
                g.height = im.height;
                g.f0 = g.lens.f = f;
                g.lens.cx = 0.5 * (im.width - 1);
                g.lens.cy = 0.5 * (im.height - 1);
                g.lens.finish(im.width, im.height);
                g.knownFocal = known;
                im.group = (int)A.groups.size();
                A.groups.push_back(g);
            }
        }
        if (A.groups.empty()) {
            res.error = "The photos cannot be read.";
            return res;
        }
        if (broken) {   // keep the indices in step
            size_t k = 0;
            for (size_t i = 0; i < A.images.size(); ++i)
                if (A.images[i].group >= 0) {
                    if (k != i) {
                        A.images[k] = A.images[i];
                        w[k] = std::move(w[i]);
                    }
                    ++k;
                }
            A.images.resize(k);
            w.resize(k);
            A.warnings.push_back(count(broken) + " could not be read.");
        }
        const int n = (int)A.images.size();

        begin("Matching photos", 0.34, 0.46);
        auto pairs = matchPhotos(A, w, o, false, tick);
        if (o.estimateFocal) {
            double s = searchFocalScale(A, pairs);
            if (s != 1.0) {
                for (auto& g : A.groups) {
                    g.f0 *= s;
                    g.lens.f = g.f0;
                    g.lens.finish(g.width, g.height);
                }
                pairs = matchPhotos(A, w, o, false, tick);
            }
        }
        initRotations(A, pairs);
        double px = 0;
        for (int i = 0; i < n; ++i) px = std::max(px, double(std::max(A.images[i].width, A.images[i].height)));
        px = std::max(1.0, px / o.registrationMaxDim);
        begin("Aligning photos", 0.46, 0.52);
        res.rmsPx = bundleAdjust(A, pairs, o, px, tick);
        begin("Refining matches", 0.52, 0.60);
        pairs = matchPhotos(A, w, o, true, tick);
        begin("Aligning photos", 0.60, 0.66);
        res.rmsPx = bundleAdjust(A, pairs, o, px, tick);
        begin("Levelling", 0.66, 0.69);
        alignToGravity(A);
        if (o.level) levelByVerticals(A, w);
        // the panorama starts in the direction of the first photo that looks around the horizon
        for (auto& im : A.images)
            if (im.used && std::abs(latOf(im.axis())) < 50 * kDeg) {
                cv::Matx33d T = rotZ(lonOf(im.axis()));
                for (auto& q : A.images) q.R = T * q.R;
                break;
            }
        for (auto& im : A.images) {
            res.imagesUsed += im.used;
            res.imagesBySensor += im.used && !im.visual;
        }
        if (n > 1 && res.imagesUsed < 2) {
            res.error = "The photos do not overlap enough to be combined.";
            return res;
        }
        for (auto& wi : w) {   // no longer needed
            wi.desc.release();
            std::vector<cv::Point2f>().swap(wi.kp);
        }
        begin("Correcting parallax", 0.69, 0.80);
        if (o.localAlign) res.rmsLocalPx = alignLocally(A, w, o, tick) * A.nativeDensity() / px;
        begin("Matching brightness", 0.80, 0.84);
        solvePhotometry(A, w, o);
        begin("Finding seams", 0.84, 1.0);
        findSeams(A, w, o, tick);

        if (res.imagesUsed < n) A.warnings.push_back(count(n - res.imagesUsed) + " could not be placed and left out.");
        if (res.imagesBySensor > 0 && n > 1)
            A.warnings.push_back(count(res.imagesBySensor) + " placed by the motion sensors only, because of too little detail.");
        const Lens& L = A.groups[0].lens;
        res.focalPx = L.f;
        res.k1 = L.k1;
        res.k2 = L.k2;
        res.nativeWidth = (int)std::lround(A.nativeDensity() * 2 * kPi);
        res.coverage = A.coverage;
        res.warnings = A.warnings;
        if (!saveAlignment(A, alignmentPath)) {
            res.error = "Cannot save the analysis (storage full?).";
            return res;
        }
        if (!previewPath.empty()) {
            RenderOptions ro;
            ro.outPath = previewPath;
            ro.width = 1600;
            ro.quality = 85;
            ro.threads = o.threads;
            render(alignmentPath, ro, nullptr);
        }
        begin("Done", 1, 1);
        res.ok = true;
    } catch (const std::exception& e) {
        res.error = errorText(e);
    }
    return res;
}

}  // namespace spherescan
