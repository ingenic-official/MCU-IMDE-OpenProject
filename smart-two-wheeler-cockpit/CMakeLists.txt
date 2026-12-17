option(G32S105_BT_DISABLE
    "Build the dashboard without starting product Bluetooth" OFF)
if(G32S105_BT_DISABLE)
    target_compile_definitions(${SDK_FIRMWARE_TARGET} PRIVATE
        G32S105_BT_DISABLE=1)
endif()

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
        "${CMAKE_CURRENT_LIST_DIR}/main.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/dashboard_speaker.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/dashboard_audio_service.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/dashboard_diag.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/dashboard_link.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/ldash_dashboard.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/dashboard_theme_sd.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/dashboard_bg_1024x600_argb8888.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/ldash_glow_left_a8.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/ldash_glow_right_a8.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/needle_user_cropped.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/temp_digits_a8.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/ldash_status_icons_a8.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/ldash_warning_masks_a8.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/ldash_christmas_masks_a8.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/media_font_14.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/media_font_20.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/media_icons_a8.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/media_cover_placeholder.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/media_ui_12.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/media_ui_14.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/media_ui_20.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/hack_17.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/hack_34.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/hack_72.c")

    target_include_directories(${SDK_FIRMWARE_TARGET} PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/include"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src"
        "${CMAKE_CURRENT_LIST_DIR}/platform")
    target_compile_options(${SDK_FIRMWARE_TARGET} PRIVATE
        -Wdouble-promotion)

    if(CONFIG_WIRELESS_SKW6621_BT AND NOT G32S105_BT_DISABLE)
        target_sources(${SDK_FIRMWARE_TARGET} PRIVATE
            "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/dashboard_bt_media_service.c"
            "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/dashboard_bt_audio_sink.c")
        target_include_directories(${SDK_FIRMWARE_TARGET} PRIVATE
            "${SDK_ROOT}/components/bt/include"
            "${SDK_ROOT}/code/middleware/net/net_adapter/wireless/bt"
            "${SDK_ROOT}/code/middleware/net/net_adapter/wireless/wifi")
    endif()
endif()

if(CONFIG_BUILD_CORE_V0 AND TARGET ${SDK_V0_IMAGE_TARGET})
    target_sources(${SDK_V0_IMAGE_TARGET} PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/dashboard_link.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/dashboard_mpu6050.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/dashboard_mpu_motion.c")
    target_include_directories(${SDK_V0_IMAGE_TARGET} PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard")
    set(SDK_V0_APP_SOURCE
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/dashboard_link_v0_main.c")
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
        "${CMAKE_CURRENT_LIST_DIR}/platform/lv_port_i2d.c")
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
           "(^|/)(code/third_party/lvgl9|code/middleware/lvgl|smart-two-wheeler-cockpit/(platform|project/Dashboard))/.*\\.c$" AND
           NOT _source MATCHES
           "(^|/)(dashboard_bg_1024x600_argb8888|ldash_glow_left_a8|ldash_glow_right_a8|needle_user_cropped|temp_digits_a8|ldash_status_icons_a8|hack_(34|72))\\.c$")
            list(APPEND _g32s105_selected "${_source}")
        endif()
    endforeach()

    if(NOT _g32s105_selected)
        message(FATAL_ERROR
            "No LVGL sources selected")
    endif()

    set(${selected_out} "${_g32s105_selected}" PARENT_SCOPE)
endfunction()

option(G32S105_SD_RESOURCE_STORAGE
    "Enable optional microSD cold storage for themes and diagnostics" ON)
if(G32S105_SD_RESOURCE_STORAGE)
    if(NOT CONFIG_DRIVER_MSC OR NOT CONFIG_MIDDLEWARE_MSC OR
       NOT CONFIG_DFS OR NOT CONFIG_DFS_ELMFAT)
        message(FATAL_ERROR
            "G32S105_SD_RESOURCE_STORAGE requires MSC and ElmFat")
    endif()
    target_sources(${SDK_FIRMWARE_TARGET} PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/dashboard_sd.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/dashboard_fs_sd.c"
        "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/dashboard_splash.c")
    message(STATUS "G32S105 SD resource storage and LVGL filesystem enabled")
endif()

target_compile_definitions(${SDK_FIRMWARE_TARGET} PRIVATE
    G32S105_SD_RESOURCE_STORAGE=$<BOOL:${G32S105_SD_RESOURCE_STORAGE}>)

# O2 and LTO place the file-scope runtime descriptors in a 4-byte-aligned
# section. Keep them in ordinary data so the bitfield ABI remains visible to
# the prelink and final link stages.
set_source_files_properties(
    "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/dashboard_bg_1024x600_argb8888.c"
    "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/ldash_glow_left_a8.c"
    "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/ldash_glow_right_a8.c"
    "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/needle_user_cropped.c"
    "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/temp_digits_a8.c"
    "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/ldash_status_icons_a8.c"
    "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/ldash_warning_masks_a8.c"
    "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/hack_17.c"
    "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/hack_34.c"
    "${CMAKE_CURRENT_LIST_DIR}/project/Dashboard/ldash/src/hack_72.c"
    PROPERTIES COMPILE_OPTIONS "-fno-lto;-O2")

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
