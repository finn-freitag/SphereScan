// spherescan-cli: command line front end used by the server.
//
//   spherescan-cli analyze <manifest.json> <alignment.json> [preview.jpg]
//   spherescan-cli render  <alignment.json> <options.json | {json}>
//   spherescan-cli cube    <options>     six cube faces of a panorama
//   spherescan-cli view    <options>     normal photo or little planet
//   spherescan-cli tiles   <options>     tile pyramid for the viewer
//   spherescan-cli info    <image>
//   spherescan-cli version
//
// Options are JSON objects (file name or inline), described in spherescan/json.hpp.
// Progress lines: "PROGRESS <0..1> <stage>"; last line: "RESULT <json>".
#include <sys/resource.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

#include "spherescan/json.hpp"

using namespace spherescan;

static bool progress(double f, const std::string& stage) {
    std::printf("PROGRESS %.4f %s\n", f, stage.c_str());
    std::fflush(stdout);
    return true;
}

static std::string load(const std::string& a) {
    if (!a.empty() && a[0] == '{') return a;
    std::ifstream f(a, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

int main(int argc, char** argv) {
    auto t0 = std::chrono::steady_clock::now();
    std::string cmd = argc > 1 ? argv[1] : "", r;
    auto arg = [&](int k) { return argc > k ? std::string(argv[k]) : std::string(); };
    if (cmd == "version") {
        std::printf("%s\n", version().c_str());
        return 0;
    }
    if (cmd == "analyze" && argc >= 4) r = analyzeJson(load(arg(2)), arg(3), arg(4), progress);
    else if (cmd == "render" && argc >= 4) r = renderJson(arg(2), load(arg(3)), progress);
    else if (cmd == "cube" && argc >= 3) r = cubeJson(load(arg(2)), progress);
    else if (cmd == "view" && argc >= 3) r = viewJson(load(arg(2)));
    else if (cmd == "tiles" && argc >= 3) r = tilesJson(load(arg(2)));
    else if (cmd == "info" && argc >= 3) r = infoJson(arg(2));
    else {
        std::fprintf(stderr, "usage: spherescan-cli analyze|render|cube|view|tiles|info|version ...\n");
        return 2;
    }
    if (std::getenv("SPS_DEBUG")) {
        rusage u;
        getrusage(RUSAGE_SELF, &u);
        std::fprintf(stderr, "%s: %.1f s, %ld MB\n", cmd.c_str(),
                     std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), u.ru_maxrss / 1024);
    }
    std::printf("RESULT %s\n", r.c_str());
    return r.rfind("{\"ok\":true", 0) == 0 ? 0 : 1;
}
