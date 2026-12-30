// Large images and files.
#pragma once

#include <opencv2/core.hpp>

#include <string>
#include <vector>

namespace spherescan {

// 8 bit image that lives in a (deleted) temporary file when it is large, so
// panoramas of several hundred megapixels do not need that much memory.
class BigImage {
public:
    BigImage() = default;
    ~BigImage() { release(); }
    BigImage(const BigImage&) = delete;
    BigImage& operator=(const BigImage&) = delete;
    void create(int rows, int cols, int type, const std::string& dir);
    void release();
    cv::Mat m;

private:
    void* p_ = nullptr;
    size_t len_ = 0;
};

// Decodes an image file into a BigImage (BGR, or BGRA if it has transparency and `alpha` is set).
bool readBig(const std::string& path, BigImage& out, const std::string& tmpDir, bool alpha = false);

struct PanoMeta {
    int fullWidth = 0, fullHeight = 0, left = 0, top = 0;
    double heading = -1;
};
// Writes jpg or png and adds the photo sphere metadata (GPano XMP) if `meta` is given.
bool writeImage(const std::string& path, const cv::Mat& img, int quality, const PanoMeta* meta, std::string& err);

bool imageSize(const std::string& path, int& w, int& h);

std::string dirOf(const std::string& path);

// Message for the user; library errors are shortened to what they are about.
std::string errorText(const std::exception& e);

bool writeTiles(const cv::Mat& img, int fullWidth, int fullHeight, int left, int top, const std::string& path,
                int threads, std::string& err);

cv::Mat shrinkTo(const cv::Mat& img, int maxDim);

}  // namespace spherescan
