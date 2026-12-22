option(G32S105_BT_DISABLE
    "Build the dashboard without starting product Bluetooth" OFF)
if(G32S105_BT_DISABLE)
    target_compile_definitions(${SDK_FIRMWARE_TARGET} PRIVATE
        G32S105_BT_DISABLE=1)
endif()

option(G32S105_AI_SERVICES
    "Build and start the shared-TNPU palm-presence service" ON)

# SDK source/header replacements are shared by V0 and V1 targets. The file
# conditionally selects only the replacements valid for the active core.
include("${CMAKE_CURRENT_LIST_DIR}/sdk_overrides.cmake")

if(CONFIG_BUILD_CORE_V1)
    if(NOT CONFIG_BOARD_G32S105_EVB OR
       NOT CONFIG_DEVICE_LCD_FW070TFT_V40M12 OR
       NOT CONFIG_MIDDLEWARE_FB OR NOT CONFIG_DRIVER_DPU OR
       NOT CONFIG_DRIVER_DSI OR NOT CONFIG_MIDDLEWARE_LVGL OR
       NOT CONFIG_MIDDLEWARE_LVGL_V9)
        message(FATAL_ERROR
            "The G32S105 dashboard requires the LVGL 9 LCD defconfig")
    endif()

    target_sources(${SDK_FIRMWARE_TARGET} PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/src/main.c"
        "${CMAKE_CURRENT_LIST_DIR}/src/app/dashboard_speaker.c"
        "${CMAKE_CURRENT_LIST_DIR}/src/app/dashboard_audio_service.c"
        "${CMAKE_CURRENT_LIST_DIR}/src/app/dashboard_diag.c"
        "${CMAKE_CURRENT_LIST_DIR}/src/app/dashboard_data_paths.c"
        "${CMAKE_CURRENT_LIST_DIR}/src/app/dashboard_power_service.c"
        "${CMAKE_CURRENT_LIST_DIR}/src/app/dashboard_command_service.c"
        "${CMAKE_CURRENT_LIST_DIR}/src/app/dashboard_link.c"
        "${CMAKE_CURRENT_LIST_DIR}/src/ui/ldash_dashboard.c"
        "${CMAKE_CURRENT_LIST_DIR}/src/ui/ldash_assets.c"
        "${CMAKE_CURRENT_LIST_DIR}/src/ui/media_spectrum.c")

    target_include_directories(${SDK_FIRMWARE_TARGET} PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}"
        "${CMAKE_CURRENT_LIST_DIR}/include"
        "${CMAKE_CURRENT_LIST_DIR}/src/ui"
        "${CMAKE_CURRENT_LIST_DIR}/src/platform")
    target_compile_options(${SDK_FIRMWARE_TARGET} PRIVATE
        -Wdouble-promotion)
    if(G32S105_AI_SERVICES)
        target_sources(${SDK_FIRMWARE_TARGET} PRIVATE
            "${CMAKE_CURRENT_LIST_DIR}/src/app/dashboard_tnpu_manager.c"
            "${CMAKE_CURRENT_LIST_DIR}/src/app/dashboard_palm_service.c")
        target_compile_definitions(${SDK_FIRMWARE_TARGET} PRIVATE
            DASHBOARD_HAS_AI_SERVICES=1
            DASHBOARD_HAS_PALM_SERVICE=1)
    endif()


    if(CONFIG_WIRELESS_SKW6621_BT AND NOT G32S105_BT_DISABLE)
        target_sources(${SDK_FIRMWARE_TARGET} PRIVATE
            "${CMAKE_CURRENT_LIST_DIR}/src/app/dashboard_bt_media_service.c"
            "${CMAKE_CURRENT_LIST_DIR}/src/app/dashboard_bt_audio_sink.c")
        target_include_directories(${SDK_FIRMWARE_TARGET} PRIVATE
            "${SDK_ROOT}/components/bt/include"
            "${SDK_ROOT}/code/middleware/net/net_adapter/wireless/bt"
            "${SDK_ROOT}/code/middleware/net/net_adapter/wireless/wifi")
    endif()
endif()

if(CONFIG_BUILD_CORE_V0 AND TARGET ${SDK_V0_IMAGE_TARGET})
    target_sources(${SDK_V0_IMAGE_TARGET} PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/src/app/dashboard_link.c")
    if(CONFIG_DRIVER_GPIO_I2C)
        target_sources(${SDK_V0_IMAGE_TARGET} PRIVATE
            "${CMAKE_CURRENT_LIST_DIR}/src/app/dashboard_mpu6050.c"
            "${CMAKE_CURRENT_LIST_DIR}/src/app/dashboard_mpu_motion.c")
    endif()
    target_include_directories(${SDK_V0_IMAGE_TARGET} PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/include"
        "${CMAKE_CURRENT_LIST_DIR}/src/app")
    set(SDK_V0_APP_SOURCE
        "${CMAKE_CURRENT_LIST_DIR}/src/app/dashboard_link_v0_main.c")
endif()

# The following sources and linker options belong to the V1 display image.
# The V0-only pass builds a small telemetry producer for the 64 KiB V0 SRAM.
if(CONFIG_BUILD_CORE_V1)
option(G32S105_LOW_NOISE
    "Suppress routine serial diagnostics in the production display image" ON)
if(G32S105_LOW_NOISE)
    target_compile_definitions(${SDK_FIRMWARE_TARGET} PRIVATE
        G32S105_LOW_NOISE=1)
endif()

option(G32S105_LVGL_I2D
    "Use I2D for LVGL DIRECT double-buffer synchronization instead of CPU memcpy" ON)
set(G32S105_I2D_OUTSTANDING_LIMIT 1 CACHE STRING
    "G32S10 I2D AXI read outstanding limit (1..255)")
if(G32S105_LVGL_I2D)
    if(NOT CONFIG_DRIVER_I2D OR NOT CONFIG_MIDDLEWARE_I2D)
        message(FATAL_ERROR
            "G32S105_LVGL_I2D requires CONFIG_DRIVER_I2D and CONFIG_MIDDLEWARE_I2D")
    endif()
    if(NOT G32S105_I2D_OUTSTANDING_LIMIT MATCHES "^[0-9]+$")
        message(FATAL_ERROR
            "G32S105_I2D_OUTSTANDING_LIMIT must be an integer from 1 to 255")
    endif()
    math(EXPR _g32s105_i2d_outstanding
        "${G32S105_I2D_OUTSTANDING_LIMIT} + 0")
    if(_g32s105_i2d_outstanding LESS 1 OR
       _g32s105_i2d_outstanding GREATER 255)
        message(FATAL_ERROR
            "G32S105_I2D_OUTSTANDING_LIMIT must be an integer from 1 to 255")
    endif()
    target_sources(${SDK_FIRMWARE_TARGET} PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/src/platform/lv_port_i2d.c")
    target_compile_definitions(${SDK_FIRMWARE_TARGET} PRIVATE
        G32S105_LVGL_I2D=1
        G32S105_I2D_OUTSTANDING_LIMIT=${_g32s105_i2d_outstanding}
        G32S105_I2D_OUTSTANDING_TEXT="${_g32s105_i2d_outstanding}")
endif()

# ARGB8888 is the scanout and LVGL composition target because it preserves
# real alpha for translucent cards, shadows, gradients, and antialiased edges.
option(G32S105_DPU_QOS_HIGH
    "Raise the DPU read-channel AXI QoS to protect scanout from PSRAM contention" ON)
if(G32S105_DPU_QOS_HIGH)
    target_compile_definitions(${SDK_FIRMWARE_TARGET} PRIVATE
        G32S105_DPU_QOS_HIGH=1)
endif()

set(G32S105_PANEL_REFRESH_HZ 50 CACHE STRING
    "FW070TFT panel rate for integration; use 60 Hz on EVB CON5")
if(NOT G32S105_PANEL_REFRESH_HZ MATCHES "^[0-9]+$")
    message(FATAL_ERROR "G32S105_PANEL_REFRESH_HZ must be an integer")
endif()
math(EXPR _g32s105_panel_refresh_hz
    "${G32S105_PANEL_REFRESH_HZ} + 0")
if(_g32s105_panel_refresh_hz LESS 50 OR
   _g32s105_panel_refresh_hz GREATER 60)
    message(FATAL_ERROR
        "G32S105_PANEL_REFRESH_HZ must be between 50 and 60")
endif()
target_compile_definitions(${SDK_FIRMWARE_TARGET} PRIVATE
    G32S105_PANEL_REFRESH_HZ=${_g32s105_panel_refresh_hz})

# Keep application code at the default optimization level while allowing the
# large LVGL runtime and its G32S105 display/input adaptations to benefit from
# the production O2 setting. LTO is intentionally outside the frozen path.
option(G32S105_LVGL_O2
    "Compile LVGL and its G32S105 adapters at -O2 instead of SDK -Os" ON)


# SDK_TARGET_OPTIMIZATION_FLAG is attached by the shared interface library.
# A source-level -O2 would otherwise result in "-Os -O2"; the later option
# happens to win with the current GCC, but relying on that ordering makes LTO
# and non-LTO measurements ambiguous. Strip the SDK file-level flag only for
# the selected LVGL source set before adding the requested optimization.
function(g32s105_get_lvgl_sources source_list selected_out)
    set(_g32s105_sources ${${source_list}})
    set(_g32s105_selected)

    foreach(_source IN LISTS _g32s105_sources)
        if(_source MATCHES
           "(^|/)(code/third_party/lvgl9|code/middleware/lvgl|smart-two-wheeler-cockpit/(src/(app|ui|platform)))/.*\\.c$")
            list(APPEND _g32s105_selected "${_source}")
        endif()
    endforeach()

    if(NOT _g32s105_selected)
        message(FATAL_ERROR
            "No LVGL sources selected")
    endif()

    set(${selected_out} "${_g32s105_selected}" PARENT_SCOPE)
endfunction()

option(G32S105_FS_DATA_STORAGE
    "Enable filesystem-backed /data resources for themes, splash and audio" ON)
if(G32S105_FS_DATA_STORAGE)
    if(NOT CONFIG_DFS OR NOT CONFIG_DFS_YAFFS OR
       NOT CONFIG_MIDDLEWARE_SFC_NAND)
        message(FATAL_ERROR
            "G32S105_FS_DATA_STORAGE requires DFS YAFFS2 on SFC NAND")
    endif()
    target_sources(${SDK_FIRMWARE_TARGET} PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/src/app/dashboard_splash.c")
    message(STATUS "G32S105 /data resource filesystem enabled")
endif()
target_compile_definitions(${SDK_FIRMWARE_TARGET} PRIVATE
    G32S105_FS_DATA_STORAGE=$<BOOL:${G32S105_FS_DATA_STORAGE}>)

# Runtime resources are split along the same contract as the SDK app
# workflow: read-only UI and audio payloads live on fs, while mutable
# configuration and writable runtime directories live on data.
set(_dashboard_data_root "${CMAKE_CURRENT_LIST_DIR}/data")
file(GLOB_RECURSE _dashboard_data_sources CONFIGURE_DEPENDS
    LIST_DIRECTORIES false
    "${_dashboard_data_root}/*")
set(_dashboard_fs_stage "${CMAKE_BINARY_DIR}/fs_image")
set(_dashboard_fs_image "${CMAKE_BINARY_DIR}/artifacts/fs.yaffs2")
set(_dashboard_data_stage "${CMAKE_BINARY_DIR}/data_image")
set(_dashboard_data_image "${CMAKE_BINARY_DIR}/artifacts/data.yaffs2")
set(_dashboard_sdk_palm_model
    "${SDK_ROOT}/components/algorithm/g32s10/TNPU/multi_obj_det/model/s10_multi_person_ges_reid.mgk")
function(g32s105_require_runtime_file path description)
    if(NOT EXISTS "${path}" OR IS_DIRECTORY "${path}")
        message(FATAL_ERROR
            "G32S105 ${description} is missing: ${path}")
    endif()
    file(SIZE "${path}" _g32s105_runtime_file_size)
    if(_g32s105_runtime_file_size EQUAL 0)
        message(FATAL_ERROR
            "G32S105 ${description} is empty: ${path}")
    endif()
endfunction()
g32s105_require_runtime_file(
    "${_dashboard_data_root}/config/bt_config.json"
    "first-boot Bluetooth configuration")
if(G32S105_AI_SERVICES)
    g32s105_require_runtime_file(
        "${_dashboard_sdk_palm_model}"
        "palm/gesture detection model")
endif()
set(_dashboard_imde_python "${SDK_ROOT}/tools/imde/imde.py")
set(_dashboard_imde_cmake_cache "${CMAKE_BINARY_DIR}/CMakeCache.txt")
set(_dashboard_imde_extension
    "${CMAKE_CURRENT_LIST_DIR}/imde-extension.json")
add_custom_command(
    OUTPUT "${_dashboard_fs_image}"
    COMMAND "${CMAKE_COMMAND}" -E remove_directory
            "${_dashboard_fs_stage}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory
            "${_dashboard_fs_stage}/RAS"
    COMMAND "${CMAKE_COMMAND}" -E make_directory
            "${_dashboard_fs_stage}/models"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${_dashboard_data_root}/RAS"
            "${_dashboard_fs_stage}/RAS"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${_dashboard_data_root}/CARD_VERSION.txt"
            "${_dashboard_fs_stage}/CARD_VERSION.txt"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${_dashboard_data_root}/SHA256SUMS.txt"
            "${_dashboard_fs_stage}/SHA256SUMS.txt"
    COMMAND "${CMAKE_COMMAND}" -E copy
            "${_dashboard_sdk_palm_model}"
            "${_dashboard_fs_stage}/models/s10_multi_person_ges_reid.mgk"
    COMMAND "${Python3_EXECUTABLE}" -B "${_dashboard_imde_python}"
            --extension "${_dashboard_imde_extension}"
            --build-dir "${CMAKE_BINARY_DIR}"
            --no-preset
            fs build --type yaffs2
            --source "${_dashboard_fs_stage}"
            --output "${_dashboard_fs_image}"
            --page-size 2048 --force
    DEPENDS
        ${_dashboard_data_sources}
        "${_dashboard_sdk_palm_model}"
        "${_dashboard_imde_python}"
        "${_dashboard_imde_extension}"
        "${_dashboard_imde_cmake_cache}"
    COMMENT "Staging and packing Smart Two-Wheeler Cockpit fs YAFFS2 image"
    VERBATIM)
add_custom_command(
    OUTPUT "${_dashboard_data_image}"
    COMMAND "${CMAKE_COMMAND}" -E remove_directory
            "${_dashboard_data_stage}"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${_dashboard_data_root}/config"
            "${_dashboard_data_stage}/config"
    COMMAND "${CMAKE_COMMAND}" -E make_directory
            "${_dashboard_data_stage}/RAS/logs"
    COMMAND "${CMAKE_COMMAND}" -E make_directory
            "${_dashboard_data_stage}/RAS/screenshots"
    COMMAND "${Python3_EXECUTABLE}" -B "${_dashboard_imde_python}"
            --extension "${_dashboard_imde_extension}"
            --build-dir "${CMAKE_BINARY_DIR}"
            --no-preset
            fs build --type yaffs2
            --source "${_dashboard_data_stage}"
            --output "${_dashboard_data_image}"
            --page-size 2048 --force
    DEPENDS
        ${_dashboard_data_sources}
        "${_dashboard_imde_python}"
        "${_dashboard_imde_extension}"
        "${_dashboard_imde_cmake_cache}"
    COMMENT "Staging and packing Smart Two-Wheeler Cockpit data YAFFS2 image"
    VERBATIM)
add_custom_target(g32s105_data_resources ALL
    DEPENDS "${_dashboard_fs_image}" "${_dashboard_data_image}")
if(TARGET fs_image)
    add_dependencies(fs_image g32s105_data_resources)
endif()
if(TARGET data_image)
    add_dependencies(data_image g32s105_data_resources)
endif()

# O2 and LTO place the file-scope runtime descriptors in a 4-byte-aligned
# section. Keep them in ordinary data so the bitfield ABI remains visible to
# the prelink and final link stages.
if(G32S105_LVGL_O2)
    get_target_property(_g32s105_sources ${SDK_FIRMWARE_TARGET} SOURCES)
    g32s105_get_lvgl_sources(_g32s105_sources _g32s105_lvgl_o2_sources)
    set_property(SOURCE ${_g32s105_lvgl_o2_sources}
        APPEND PROPERTY COMPILE_OPTIONS -O2)
    list(LENGTH _g32s105_lvgl_o2_sources _g32s105_lvgl_o2_source_count)
    message(STATUS
        "G32S105 LVGL O2 enabled for ${_g32s105_lvgl_o2_source_count} sources")
endif()

endif()
