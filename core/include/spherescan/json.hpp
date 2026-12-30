// JSON front end of the core, shared by the command line tool and the JNI bridge.
#pragma once

#include <string>

#include "spherescan/spherescan.hpp"

namespace spherescan {

// {"images":[{"path","focal35","focalPx","q":[w,x,y,z]}], "options":{...AnalyzeOptions...}}
std::string analyzeJson(const std::string& manifest, const std::string& alignment, const std::string& preview, const ProgressFn& p);
// {"out","preview","tiles","width","maxMegapixels","quality","crop":"auto|full|covered|clean","fill":"auto|none|all",
//  "yaw","pitch","roll","adaptiveExposure","heading","cacheMB","threads"}
std::string renderJson(const std::string& alignment, const std::string& options, const ProgressFn& p);
// {"in","outDir","size","format","quality","yaw","model","geometry":{"fullWidth","fullHeight","left","top"}}
std::string cubeJson(const std::string& options, const ProgressFn& p);
// {"in","out","width","height","yaw","pitch","roll","fov","planet","quality","geometry"}
std::string viewJson(const std::string& options);
// {"in","out","preview","geometry"}
std::string tilesJson(const std::string& options);
// image file -> {"ok","width","height","photoSphere","fullWidth","fullHeight","left","top"}
std::string infoJson(const std::string& path);

}  // namespace spherescan
