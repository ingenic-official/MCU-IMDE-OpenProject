# SDK integration entry for platform builds that do not inject SDK_APP_DIR.
#
# The standard IMDE flow selects this file through SDK_APP_DIR:
#
#   -D SDK_APP_DIR=ai-camera-hub
#
# Keep this file safe to include repeatedly.
if(NOT DEFINED SDK_ROOT)
    message(FATAL_ERROR "ai-camera-hub.cmake requires SDK_ROOT")
endif()
if(NOT EXISTS "${SDK_ROOT}/ai-camera-hub/CMakeLists.txt")
    message(FATAL_ERROR
        "ai-camera-hub must be placed at ${SDK_ROOT}/ai-camera-hub")
endif()
include("${SDK_ROOT}/ai-camera-hub/CMakeLists.txt")
