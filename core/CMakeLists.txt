cmake_minimum_required(VERSION 3.18)
project(spherescan_core CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(SPHERESCAN_BUILD_CLI "Build the command line tool" ON)

# Android: OpenCV comes from the AAR via prefab as one library (OpenCV::opencv_java4)
if(TARGET OpenCV::opencv_java4)
  set(SPHERESCAN_OPENCV_TARGET OpenCV::opencv_java4)
else()
  find_package(OpenCV REQUIRED COMPONENTS core imgproc imgcodecs features2d flann video)
endif()

add_library(spherescan_core STATIC
  src/analyze.cpp src/base.cpp src/bundle.cpp src/image.cpp src/json.cpp src/local.cpp src/photometry.cpp
  src/project.cpp src/registration.cpp src/render.cpp src/seams.cpp)
target_include_directories(spherescan_core PUBLIC include)
target_compile_options(spherescan_core PRIVATE -Wall -Wextra -O3)
if(SPHERESCAN_OPENCV_TARGET)
  target_link_libraries(spherescan_core PUBLIC ${SPHERESCAN_OPENCV_TARGET})
else()
  find_package(Threads REQUIRED)
  target_include_directories(spherescan_core PUBLIC ${OpenCV_INCLUDE_DIRS})
  target_link_libraries(spherescan_core PUBLIC ${OpenCV_LIBS} Threads::Threads)
endif()

if(SPHERESCAN_BUILD_CLI)
  add_executable(spherescan-cli cli/main.cpp)
  target_link_libraries(spherescan-cli PRIVATE spherescan_core)
  install(TARGETS spherescan-cli RUNTIME DESTINATION bin)
endif()
