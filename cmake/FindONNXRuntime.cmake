# FindONNXRuntime.cmake
#
# Locates a prebuilt ONNX Runtime distribution and exposes it as the imported
# target ONNXRuntime::ONNXRuntime.
#
# ONNX Runtime is not packaged in Ubuntu's apt repositories, so we download the
# official prebuilt tarball into third_party/ (see scripts/fetch_onnxruntime.sh).
# This module finds that copy first, then falls back to a system install.
#
# Search order:
#   1. -DONNXRuntime_ROOT=/path/to/onnxruntime  (explicit override)
#   2. $ENV{ONNXRUNTIME_ROOT}
#   3. <repo>/third_party/onnxruntime           (what fetch_onnxruntime.sh creates)
#   4. Standard system prefixes
#
# Sets:
#   ONNXRuntime_FOUND
#   ONNXRuntime_ROOT
#   ONNXRuntime_INCLUDE_DIR
#   ONNXRuntime_LIBRARY
#   ONNXRuntime_VERSION   (parsed from the directory name when available)

include(FindPackageHandleStandardArgs)

set(_ort_hints "")

if(ONNXRuntime_ROOT)
    list(APPEND _ort_hints "${ONNXRuntime_ROOT}")
endif()

if(DEFINED ENV{ONNXRUNTIME_ROOT})
    list(APPEND _ort_hints "$ENV{ONNXRUNTIME_ROOT}")
endif()

list(APPEND _ort_hints "${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime")

find_path(ONNXRuntime_INCLUDE_DIR
    NAMES onnxruntime_cxx_api.h
    HINTS ${_ort_hints}
    PATH_SUFFIXES include include/onnxruntime include/onnxruntime/core/session
    DOC "Directory containing onnxruntime_cxx_api.h"
)

find_library(ONNXRuntime_LIBRARY
    NAMES onnxruntime
    HINTS ${_ort_hints}
    PATH_SUFFIXES lib lib64
    DOC "Path to libonnxruntime"
)

# Derive the root and try to recover a version string from the folder name,
# e.g. onnxruntime-linux-x64-1.18.0 -> 1.18.0
if(ONNXRuntime_INCLUDE_DIR)
    get_filename_component(_ort_root "${ONNXRuntime_INCLUDE_DIR}" DIRECTORY)
    set(ONNXRuntime_ROOT "${_ort_root}" CACHE PATH "ONNX Runtime root" FORCE)

    get_filename_component(_ort_dirname "${_ort_root}" NAME)
    if(_ort_dirname MATCHES "([0-9]+\\.[0-9]+\\.[0-9]+)")
        set(ONNXRuntime_VERSION "${CMAKE_MATCH_1}")
    endif()

    # The real tarball is often symlinked as third_party/onnxruntime; resolve it
    # so the reported version is useful in the configure summary.
    if(NOT ONNXRuntime_VERSION AND EXISTS "${_ort_root}/VERSION_NUMBER")
        file(READ "${_ort_root}/VERSION_NUMBER" ONNXRuntime_VERSION)
        string(STRIP "${ONNXRuntime_VERSION}" ONNXRuntime_VERSION)
    endif()
endif()

find_package_handle_standard_args(ONNXRuntime
    REQUIRED_VARS ONNXRuntime_LIBRARY ONNXRuntime_INCLUDE_DIR
    VERSION_VAR   ONNXRuntime_VERSION
    FAIL_MESSAGE  "ONNX Runtime not found. Run: ./scripts/fetch_onnxruntime.sh"
)

if(ONNXRuntime_FOUND AND NOT TARGET ONNXRuntime::ONNXRuntime)
    add_library(ONNXRuntime::ONNXRuntime UNKNOWN IMPORTED)
    set_target_properties(ONNXRuntime::ONNXRuntime PROPERTIES
        IMPORTED_LOCATION             "${ONNXRuntime_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${ONNXRuntime_INCLUDE_DIR}"
    )
endif()

mark_as_advanced(ONNXRuntime_INCLUDE_DIR ONNXRuntime_LIBRARY)
