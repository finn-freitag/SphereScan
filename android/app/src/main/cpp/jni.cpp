// JNI bridge between the app (com.finnfreitag.spherescan.NativeLib) and the core.
// Options and results are JSON strings, see spherescan/json.hpp.
#include <jni.h>

#include <string>

#include "spherescan/json.hpp"

using namespace spherescan;

namespace {

std::string str(JNIEnv* env, jstring s) {
    if (!s) return {};
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string r(c ? c : "");
    if (c) env->ReleaseStringUTFChars(s, c);
    return r;
}

// Progress callback into Kotlin: interface NativeLib.Progress { boolean onProgress(double, String) }.
// The core calls it only from the thread that called into the core.
ProgressFn callback(JNIEnv* env, jobject obj) {
    if (!obj) return nullptr;
    jclass c = env->GetObjectClass(obj);
    jmethodID mid = env->GetMethodID(c, "onProgress", "(DLjava/lang/String;)Z");
    env->DeleteLocalRef(c);
    return [=](double f, const std::string& stage) -> bool {
        jstring s = env->NewStringUTF(stage.c_str());
        jboolean r = env->CallBooleanMethod(obj, mid, (jdouble)f, s);
        env->DeleteLocalRef(s);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            return false;
        }
        return r == JNI_TRUE;
    };
}

}  // namespace

#define JNI(ret, name) extern "C" JNIEXPORT ret JNICALL Java_com_finnfreitag_spherescan_NativeLib_##name

JNI(jstring, version)(JNIEnv* env, jclass) { return env->NewStringUTF(version().c_str()); }

JNI(jstring, analyze)(JNIEnv* env, jclass, jstring manifest, jstring align, jstring preview, jobject cb) {
    return env->NewStringUTF(analyzeJson(str(env, manifest), str(env, align), str(env, preview), callback(env, cb)).c_str());
}

JNI(jstring, render)(JNIEnv* env, jclass, jstring align, jstring options, jobject cb) {
    return env->NewStringUTF(renderJson(str(env, align), str(env, options), callback(env, cb)).c_str());
}

JNI(jstring, cube)(JNIEnv* env, jclass, jstring options, jobject cb) {
    return env->NewStringUTF(cubeJson(str(env, options), callback(env, cb)).c_str());
}

JNI(jstring, view)(JNIEnv* env, jclass, jstring options) { return env->NewStringUTF(viewJson(str(env, options)).c_str()); }

JNI(jstring, tiles)(JNIEnv* env, jclass, jstring options) { return env->NewStringUTF(tilesJson(str(env, options)).c_str()); }

JNI(jstring, info)(JNIEnv* env, jclass, jstring path) { return env->NewStringUTF(infoJson(str(env, path)).c_str()); }
