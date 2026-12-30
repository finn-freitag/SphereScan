package com.finnfreitag.spherescan

/** JNI bindings to the C++ core (cpp/jni.cpp). All options and results are JSON, see core/include/spherescan/json.hpp. */
object NativeLib {
    init {
        System.loadLibrary("opencv_java4")
        System.loadLibrary("spherescan")
    }

    fun interface Progress {
        /** Return false to cancel. */
        fun onProgress(fraction: Double, stage: String): Boolean
    }

    @JvmStatic external fun version(): String
    @JvmStatic external fun analyze(manifest: String, alignmentPath: String, previewPath: String, progress: Progress?): String
    @JvmStatic external fun render(alignmentPath: String, options: String, progress: Progress?): String
    @JvmStatic external fun cube(options: String, progress: Progress?): String
    @JvmStatic external fun view(options: String): String
    @JvmStatic external fun tiles(options: String): String
    @JvmStatic external fun info(path: String): String
}
