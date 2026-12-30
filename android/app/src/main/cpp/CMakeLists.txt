cmake_minimum_required(VERSION 3.22.1)
project(spherescan_jni CXX)

# OpenCV comes from the org.opencv:opencv AAR via prefab
find_package(OpenCV REQUIRED CONFIG)

set(SPHERESCAN_BUILD_CLI OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../../../core ${CMAKE_BINARY_DIR}/core)

add_library(spherescan SHARED jni.cpp)
target_link_libraries(spherescan PRIVATE spherescan_core log)
