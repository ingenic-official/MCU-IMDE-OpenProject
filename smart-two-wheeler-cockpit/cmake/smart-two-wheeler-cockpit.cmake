# SDK integration entry for platform builds that do not inject SDK_APP_DIR.
#
# The standard IMDE flow selects this file through SDK_APP_DIR:
#
#   -D SDK_APP_DIR=smart-two-wheeler-cockpit
#
# Keep this file safe to include repeatedly.
if(NOT DEFINED SDK_ROOT)
    message(FATAL_ERROR "smart-two-wheeler-cockpit.cmake requires SDK_ROOT")
endif()
if(NOT EXISTS "${SDK_ROOT}/smart-two-wheeler-cockpit/CMakeLists.txt")
    message(FATAL_ERROR
        "smart-two-wheeler-cockpit must be placed directly under the SDK root")
endif()
include("${SDK_ROOT}/smart-two-wheeler-cockpit/CMakeLists.txt")
