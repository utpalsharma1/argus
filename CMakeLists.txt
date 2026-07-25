cmake_minimum_required(VERSION 3.20)
project(argus VERSION 0.1.0 LANGUAGES CXX)

# ---------------------------------------------------------------------------
# Standard / global settings
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)   # lets clangd / VS Code understand the project
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# ---------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------
option(ARGUS_BUILD_TESTS   "Build the unit tests"                       ON)
option(ARGUS_BUILD_VIEWER  "Build the OpenCV debug viewer window"       ON)
option(ARGUS_NATIVE_ARCH   "Compile with -march=native (faster, less portable)" ON)
option(ARGUS_ASAN          "Build with AddressSanitizer + UBSan"        OFF)

# ---------------------------------------------------------------------------
# Dependencies
#
#   Threads        - std::thread support
#   OpenCV         - image ops (resize / warp / draw) and homography maths only.
#                    We deliberately do NOT use cv::VideoCapture; see ADR-0003.
#   FFmpeg/libav   - RTSP + file demux and video/audio decode. The real ingest path.
#   CURL           - HTTPS uploads for the Telegram alert sink.
#   ONNXRuntime    - neural network inference (CPU execution provider).
# ---------------------------------------------------------------------------
find_package(Threads REQUIRED)
find_package(OpenCV  REQUIRED)
find_package(CURL    REQUIRED)

# nlohmann/json — config file parsing. Header-only. Available as
# `apt install nlohmann-json3-dev`; scripts/fetch_onnxruntime.sh drops a copy
# into third_party/ as a fallback for distros that lack the package.
find_package(nlohmann_json 3.9 QUIET)
if(NOT nlohmann_json_FOUND)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/nlohmann/json.hpp")
        message(STATUS "nlohmann_json: using vendored copy in third_party/")
        add_library(nlohmann_json INTERFACE)
        add_library(nlohmann_json::nlohmann_json ALIAS nlohmann_json)
        target_include_directories(nlohmann_json INTERFACE
            "${CMAKE_CURRENT_SOURCE_DIR}/third_party")
    else()
        message(FATAL_ERROR
            "nlohmann/json not found.\n"
            "  Install it with:  sudo apt install nlohmann-json3-dev\n"
            "  or run:           ./scripts/fetch_onnxruntime.sh")
    endif()
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBAV REQUIRED IMPORTED_TARGET
    libavformat
    libavcodec
    libavutil
    libswscale
    libswresample
)

find_package(ONNXRuntime REQUIRED)

# Treat FFmpeg's headers as system headers so warnings raised inside its macros
# (AV_NOPTS_VALUE and friends expand to C-style casts) do not pollute our build
# log.
get_target_property(_libav_incs PkgConfig::LIBAV INTERFACE_INCLUDE_DIRECTORIES)
if(_libav_incs)
    set_target_properties(PkgConfig::LIBAV PROPERTIES
        INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${_libav_incs}")
endif()

# ---------------------------------------------------------------------------
# Warning / optimisation interface target
# ---------------------------------------------------------------------------
add_library(argus_flags INTERFACE)

# We deliberately do NOT enable -Wconversion / -Wold-style-cast. Argus talks to
# three large C APIs (FFmpeg, ONNX Runtime, OpenCV) whose headers are full of
# C-style casts and implicit narrowing inside macros. Those two flags would bury
# our own genuine warnings under thousands of unfixable ones from headers we do
# not control — and a warning set nobody reads is worth less than a smaller one
# everybody does. See docs/decisions/0007-warning-policy.md
target_compile_options(argus_flags INTERFACE
    $<$<CXX_COMPILER_ID:GNU,Clang>:
        -Wall -Wextra -Wpedantic
        -Wshadow -Wnon-virtual-dtor -Wcast-align
        -Wunused -Woverloaded-virtual -Wdouble-promotion
        -Wnull-dereference -Wformat=2
        -fno-omit-frame-pointer          # keeps stack traces usable in perf/gdb
    >
    $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive->
)

if(ARGUS_NATIVE_ARCH)
    include(CheckCXXCompilerFlag)
    check_cxx_compiler_flag("-march=native" HAS_MARCH_NATIVE)
    if(HAS_MARCH_NATIVE)
        target_compile_options(argus_flags INTERFACE
            $<$<CONFIG:Release,RelWithDebInfo>:-march=native>)
    endif()
endif()

if(ARGUS_ASAN)
    target_compile_options(argus_flags INTERFACE -fsanitize=address,undefined -g)
    target_link_options   (argus_flags INTERFACE -fsanitize=address,undefined)
endif()

# ---------------------------------------------------------------------------
# The core library — everything except main()
# ---------------------------------------------------------------------------
add_library(argus_core STATIC
    src/core/types.cpp
    src/core/log.cpp
    src/core/config.cpp
    src/core/metrics.cpp

    src/ingest/media_source.cpp

    src/vision/motion_gate.cpp
    src/vision/nms.cpp
    src/vision/detector.cpp
    src/vision/pose_estimator.cpp

    src/track/kalman.cpp
    src/track/assignment.cpp
    src/track/tracker.cpp

    src/geometry/ground_plane.cpp

    src/temporal/kinematics.cpp
    src/temporal/rule_engine.cpp

    src/audio/fft.cpp
    src/audio/mel.cpp
    src/audio/audio_analyzer.cpp

    src/fusion/fusion_engine.cpp

    src/alert/alert_bus.cpp
    src/alert/clip_writer.cpp
    src/alert/telegram_sink.cpp

    src/pipeline/stream_worker.cpp
    src/pipeline/pipeline.cpp
)

target_include_directories(argus_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/third_party>
)

target_link_libraries(argus_core
    PUBLIC
        argus_flags
        Threads::Threads
        ${OpenCV_LIBS}
        PkgConfig::LIBAV
        nlohmann_json::nlohmann_json
    PRIVATE
        CURL::libcurl
        ONNXRuntime::ONNXRuntime
)

# SYSTEM suppresses warnings originating inside third-party headers. Without
# this, our strict -Wconversion / -Wold-style-cast flags would bury our own
# warnings under thousands from OpenCV and ONNX Runtime.
target_include_directories(argus_core SYSTEM PUBLIC ${OpenCV_INCLUDE_DIRS})

if(ARGUS_BUILD_VIEWER)
    target_compile_definitions(argus_core PUBLIC ARGUS_WITH_VIEWER=1)
endif()

# ---------------------------------------------------------------------------
# Applications
# ---------------------------------------------------------------------------
add_executable(argus           apps/argus_main.cpp)
add_executable(argus_bench     apps/argus_bench.cpp)
add_executable(argus_calibrate apps/argus_calibrate.cpp)

foreach(app argus argus_bench argus_calibrate)
    target_link_libraries(${app} PRIVATE argus_core)
    set_target_properties(${app} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endforeach()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(ARGUS_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# ---------------------------------------------------------------------------
# Configure summary — printed at the end of `cmake ..`
# ---------------------------------------------------------------------------
message(STATUS "")
message(STATUS "  Argus ${PROJECT_VERSION}")
message(STATUS "  ------------------------------------------")
message(STATUS "  Build type      : ${CMAKE_BUILD_TYPE}")
message(STATUS "  Compiler        : ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
message(STATUS "  OpenCV          : ${OpenCV_VERSION}")
message(STATUS "  ONNX Runtime    : ${ONNXRuntime_ROOT}")
message(STATUS "  libavcodec      : ${LIBAV_libavcodec_VERSION}")
message(STATUS "  Tests           : ${ARGUS_BUILD_TESTS}")
message(STATUS "  Debug viewer    : ${ARGUS_BUILD_VIEWER}")
message(STATUS "  -march=native   : ${ARGUS_NATIVE_ARCH}")
message(STATUS "  Sanitizers      : ${ARGUS_ASAN}")
message(STATUS "")
