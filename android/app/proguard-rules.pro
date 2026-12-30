# JNI entry points and the progress callback are looked up by name.
-keep class com.finnfreitag.spherescan.NativeLib { *; }
-keep interface com.finnfreitag.spherescan.NativeLib$Progress { *; }
-keep class * implements com.finnfreitag.spherescan.NativeLib$Progress { *; }
-keep class org.opencv.** { *; }
