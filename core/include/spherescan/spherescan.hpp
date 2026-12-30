// SphereScan core: stitches photos taken from (roughly) one point into a full
// or partial 360 x 180 degree panorama. Shared by the Android app (JNI) and the
// server (spherescan-cli).
//
// Conventions
//   world   x = east, y = north, z = up (the frame of Android's rotation vector sensors)
//   camera  x = right, y = down, z = forward, in the upright photo
//   sphere  lon = atan2(x, y) (clockwise seen from above), lat = asin(z)
//   panorama (equirectangular): centre column = lon 0, right = clockwise, top row = zenith
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace spherescan {

// Return false to cancel.
using ProgressFn = std::function<bool(double fraction, const std::string& stage)>;

std::string version();

struct InputImage {
    std::string path;
    double focal35 = 0;        // 35 mm equivalent focal length (diagonal based), 0 = unknown
    double focalPx = 0;        // overrides focal35
    bool hasRotation = false;  // orientation sensor reading at the time of exposure
    double q[4] = {1, 0, 0, 0};  // camera -> world quaternion (w, x, y, z)
};

struct AnalyzeOptions {
    int registrationMaxDim = 1600;  // photos are matched at this size
    int maxFeatures = 4000;
    int seamWidth = 1536;           // width of the panorama on which the seams are searched
    bool estimateFocal = true;
    bool estimateDistortion = true;
    bool localAlign = true;         // per-photo mesh against parallax (hand-held shots)
    bool level = true;              // straighten with gravity and vertical edges
    bool exposure = true;           // match brightness and colour between photos
    int threads = 0;
};

struct AnalyzeResult {
    bool ok = false;
    std::string error;
    std::vector<std::string> warnings;
    int imagesUsed = 0, imagesTotal = 0;
    int imagesBySensor = 0;   // placed only by the orientation sensor (no visual matches)
    double rmsPx = 0;         // global alignment, pixels of the registration size
    double rmsLocalPx = 0;    // after local alignment
    double focalPx = 0, k1 = 0, k2 = 0;
    int nativeWidth = 0;      // panorama width that keeps the full photo resolution
    double coverage = 0;      // covered fraction of the sphere
};

AnalyzeResult analyze(const std::vector<InputImage>& images, const AnalyzeOptions& opt,
                      const std::string& alignmentPath, const std::string& previewPath,
                      const ProgressFn& progress);

enum class Crop { Auto, Full, Covered, Clean };
enum class Fill { Auto, None, All };

struct RenderOptions {
    std::string outPath;       // .jpg or .png
    std::string previewPath;   // small jpg (optional)
    std::string tilesPath;     // tile pyramid for the viewer (optional)
    std::string workDir;       // for temporary files; default: next to outPath
    int width = 0;             // width of the full 360 degrees, 0 = native resolution
    double maxMegapixels = 0;  // limit of the saved area, 0 = none
    int quality = 94;
    Crop crop = Crop::Auto;    // Auto: whole sphere if (nearly) complete, else the covered area
    Fill fill = Fill::Auto;    // Auto: small gaps are filled smoothly, large ones stay empty
    double yaw = 0, pitch = 0, roll = 0;  // degrees, turns the panorama
    double adaptiveExposure = 0.9;        // 1 = brightness of the photos, 0 = uniform exposure
    double heading = -1;       // compass heading of the photo sphere's centre (metadata), -1 = unknown
    size_t cacheBytes = size_t(1) << 30;
    int threads = 0;
};

struct RenderResult {
    bool ok = false;
    std::string error;
    int width = 0, height = 0;           // saved image
    int fullWidth = 0, fullHeight = 0;   // whole sphere at the same scale
    int left = 0, top = 0;               // position of the saved image in the whole sphere
    double coverage = 0;
    double yaw = 0;                      // total yaw applied (partial panoramas are centred)
};

RenderResult render(const std::string& alignmentPath, const RenderOptions& opt, const ProgressFn& progress);

// ---- working with finished panoramas (also with imported 360 degree images)

// Placement of an image file in the whole sphere. fullWidth 0: the file is the whole sphere.
struct PanoGeometry {
    int fullWidth = 0, fullHeight = 0, left = 0, top = 0;
};

// Reads the photo sphere metadata (GPano XMP); returns false if there is none.
bool readPanoGeometry(const std::string& path, PanoGeometry& g, int& width, int& height);

// Tile pyramid for fast viewing. Format: see src/tiles.cpp.
bool makeTiles(const std::string& panoPath, const PanoGeometry& g, const std::string& tilesPath,
               const std::string& previewPath, std::string& err);

struct CubeOptions {
    int size = 0;                // edge length in pixels, 0 = keeps the detail of the panorama
    std::string format = "jpg";  // jpg | png (png: uncovered area transparent)
    int quality = 95;
    double yaw = 0;              // degrees, turns the front face
    bool model = true;           // also cube.obj + cube.mtl and a README with the placement
};
struct CubeResult {
    bool ok = false;
    std::string error;
    int size = 0;
    std::vector<std::string> files;   // the six images, then the other files
};
// Writes front, back, left, right, top, bottom into outDir. Seen from the centre
// of the cube the six images show the complete sphere: the top edge of "front"
// touches the bottom edge of "top", its bottom edge the top edge of "bottom".
CubeResult makeCube(const std::string& panoPath, const PanoGeometry& g, const std::string& outDir,
                    const CubeOptions& opt, const ProgressFn& progress);

struct ViewOptions {
    int width = 1920, height = 1080;
    double yaw = 0, pitch = 0, roll = 0;
    double fov = 90;        // horizontal, degrees
    bool planet = false;    // stereographic "little planet" instead of a normal view
    int quality = 95;
};
// A normal photo (or a little planet) out of the panorama.
bool makeView(const std::string& panoPath, const PanoGeometry& g, const std::string& outPath,
              const ViewOptions& opt, std::string& err);

// Live capture: sharpness measure of a luminance frame.
double sharpness(const unsigned char* gray, int width, int height, int stride);

}  // namespace spherescan
