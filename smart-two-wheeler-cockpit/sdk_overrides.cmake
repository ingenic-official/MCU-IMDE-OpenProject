# Product-owned overrides for SDK implementation files.
#
# SDK sources remain untouched. Entries here either:
#   * replace a target source with a project-owned copy, or
#   * prepend the project override include path so headers use the product ABI.
#
# `code/` contains ABI/source replacements; `kconfig/` is registered through
# the project Kconfig extension and consumed by IMDE configuration.

set(_g32s105_override_root
    "${CMAKE_CURRENT_LIST_DIR}/sdk_overrides")

function(g32s105_replace_source_raw target_name original replacement description)
    get_target_property(_sources ${target_name} SOURCES)
    if(NOT _sources)
        message(FATAL_ERROR
            "G32S105_OVERRIDE: target ${target_name} has no sources")
    endif()

    set(_normalized)
    foreach(_source IN LISTS _sources)
        get_filename_component(_absolute "${_source}" ABSOLUTE)
        list(APPEND _normalized "${_absolute}")
    endforeach()
    list(FIND _normalized "${original}" _index)
    if(_index EQUAL -1)
        message(FATAL_ERROR
            "G32S105_OVERRIDE: ${target_name} does not contain ${original}")
    endif()
    list(REMOVE_AT _sources ${_index})
    list(INSERT _sources ${_index} "${replacement}")
    set_property(TARGET ${target_name} PROPERTY SOURCES ${_sources})

    foreach(_prop IN ITEMS COMPILE_OPTIONS COMPILE_DEFINITIONS INCLUDE_DIRECTORIES)
        get_property(_value SOURCE "${original}" PROPERTY ${_prop})
        if(NOT _value STREQUAL "NOTFOUND" AND NOT "${_value}" STREQUAL "")
            get_property(_had_prop SOURCE "${replacement}" PROPERTY ${_prop} SET)
            if(_had_prop)
                get_property(_old_value SOURCE "${replacement}" PROPERTY ${_prop})
                list(APPEND _value ${_old_value})
            endif()
            set_property(SOURCE "${replacement}" PROPERTY ${_prop} "${_value}")
        endif()
    endforeach()
    get_filename_component(_original_dir "${original}" DIRECTORY)
    target_include_directories(${target_name} PRIVATE "${_original_dir}")
    message(STATUS "G32S105_OVERRIDE: ${description} <- ${replacement}")
endfunction()

function(g32s105_replace_source target_name relative_path description)
    set(_original "${SDK_ROOT}/${relative_path}")
    set(_replacement "${_g32s105_override_root}/${relative_path}")
    if(NOT EXISTS "${_replacement}")
        message(FATAL_ERROR
            "G32S105_OVERRIDE: missing ${description}: ${_replacement}")
    endif()
    g32s105_replace_source_raw(${target_name} "${_original}" "${_replacement}" "${description}")
endfunction()

function(g32s105_replace_source_optional target_name relative_path description)
    if(NOT TARGET ${target_name})
        message(STATUS
            "G32S105_OVERRIDE: ${target_name} disabled; skip ${description}")
        return()
    endif()
    get_target_property(_sources ${target_name} SOURCES)
    if(NOT _sources)
        message(FATAL_ERROR
            "G32S105_OVERRIDE: target ${target_name} has no sources")
    endif()
    set(_original "${SDK_ROOT}/${relative_path}")
    set(_normalized)
    foreach(_source IN LISTS _sources)
        get_filename_component(_absolute "${_source}" ABSOLUTE)
        list(APPEND _normalized "${_absolute}")
    endforeach()
    list(FIND _normalized "${_original}" _index)
    if(_index EQUAL -1)
        message(STATUS
            "G32S105_OVERRIDE: ${target_name} source disabled; skip ${description}")
        return()
    endif()
    g32s105_replace_source(${target_name} "${relative_path}" "${description}")
endfunction()

# Component overrides use the same path layout as the SDK's ignored
# components checkout. Keep those dependencies in the project tree so a clean
# SDK checkout does not require local edits under components/.
function(g32s105_replace_component_source target_name relative_path description)
    g32s105_replace_sdk_source(
        ${target_name}
        "${SDK_ROOT}/components/${relative_path}"
        "${_g32s105_override_root}/code/components/${relative_path}"
        "${description}")
endfunction()

# Header overrides are included ahead of SDK include paths because the
# product uses ABI extensions in these headers. Source-directory includes still
# take precedence in GCC; when a header is consumed from its own SDK directory
# the source must also be replaced (done below).
if(CONFIG_BUILD_CORE_V1)
    set(_g32s105_override_includes
        "${_g32s105_override_root}/code/middleware/lvgl/lvgl9"
        "${_g32s105_override_root}/code/components/bt/include"
        "${_g32s105_override_root}/code/third_party/af_resample"
        "${_g32s105_override_root}/code/middleware/lvgl"
        "${_g32s105_override_root}/code/middleware/fb/include"
        "${_g32s105_override_root}/code/middleware/msc/include"
        "${_g32s105_override_root}/code/middleware/mtd/include"
        "${_g32s105_override_root}/code/middleware/sfc/include"
        "${_g32s105_override_root}/code/middleware/net/net_adapter/wireless/bt"
        "${_g32s105_override_root}/code/devices/wireless/skw6621/bt_demo/bt_demo/app"
        "${_g32s105_override_root}/code/include"
        "${_g32s105_override_root}/code/bsp/g32s10/g32s105_evb/include")
    target_include_directories(${SDK_FIRMWARE_TARGET} BEFORE PRIVATE
        ${_g32s105_override_includes})
    if(TARGET imde_flags_v1)
        target_include_directories(imde_flags_v1 BEFORE INTERFACE
            ${_g32s105_override_includes})
    endif()
    # Component targets add their own include directories directly. Put the
    # ABI-matching overrides before those directories on every registered
    # V1 component so no original header can shadow a replacement header.
    get_property(_g32s105_v1_components GLOBAL PROPERTY IMDE_COMPONENT_v1_LIBS)
    foreach(_component IN LISTS _g32s105_v1_components)
        if(TARGET ${_component})
            get_target_property(_component_type ${_component} TYPE)
            if(_component_type STREQUAL "INTERFACE_LIBRARY")
                target_include_directories(${_component} BEFORE INTERFACE
                    ${_g32s105_override_includes})
            else()
                target_include_directories(${_component} BEFORE PRIVATE
                    ${_g32s105_override_includes})
            endif()
        endif()
    endforeach()
endif()

# The clean SDK currently registers the GPIO I2C driver only for the V1
# component. V0 uses the MPU6050 software I2C path, so register the same
# driver for the V0 component when the SDK did not do so. If a future SDK
# begins registering the V0 target itself, the guard below avoids a duplicate.
if(CONFIG_BUILD_CORE_V0 AND CONFIG_DRIVER_GPIO_I2C AND
   NOT TARGET imde_imsis_gpio_i2c_v0)
    imde_component_register_v0(NAME imsis_gpio_i2c
        SRCS "${SDK_ROOT}/code/drivers/imsis/i2c/gpio_i2c/im_gpio_i2c.c")
elseif(CONFIG_BUILD_CORE_V0 AND CONFIG_DRIVER_GPIO_I2C)
    message(STATUS "G32S105_OVERRIDE: SDK already registered V0 GPIO I2C")
endif()

# V0 core init is conditionally built when console is disabled. Keep the
# product-owned copy in the same source graph used by the SDK build.
if(CONFIG_BUILD_CORE_V0 AND TARGET ${SDK_V0_IMAGE_TARGET})
    g32s105_replace_source_raw(
        ${SDK_V0_IMAGE_TARGET}
        "${SDK_ROOT}/main/core_v0/init.c"
        "${_g32s105_override_root}/code/main/core_v0/init.c"
        "G32S105 V0 core initialization")
endif()

# New product-owned board sources are not present in the clean SDK BSP.
# Keep them in the override tree and register them with the BSP component so
# their archive/link placement matches the SDK BSP integration.
if(CONFIG_BUILD_CORE_V1)
    if(NOT TARGET imde_bsp_g32s10_g32s105_evb_v1)
        message(FATAL_ERROR
            "G32S105_OVERRIDE: required BSP target imde_bsp_g32s10_g32s105_evb_v1 is missing")
    endif()
    target_sources(imde_bsp_g32s10_g32s105_evb_v1 PRIVATE
        "${_g32s105_override_root}/code/bsp/g32s10/g32s105_evb/board_wifi.c")
    # The SDK's im_msc component keeps its public headers private. Keep the
    # board-layer SDIO registration header visible without replacing the SDK
    # MSC source.
    target_include_directories(imde_bsp_g32s10_g32s105_evb_v1 PRIVATE
        "${SDK_ROOT}/code/middleware/msc/include")
endif()

# Board integration established by the G32S105 EVB V1.1 schematic.
if(CONFIG_BUILD_CORE_V1)
    g32s105_replace_source_optional(
        imde_bsp_g32s10_g32s105_evb_v1
        "code/bsp/g32s10/g32s105_evb/board_sfc.c"
        "G32S105 board SFC timing")
    g32s105_replace_source_optional(
        imde_bsp_g32s10_g32s105_evb_v1
        "code/bsp/g32s10/g32s105_evb/board_pinmux.c"
        "G32S105 board pinmux")
endif()

function(g32s105_replace_sdk_source target_name original replacement description)
    if(NOT EXISTS "${replacement}")
        message(FATAL_ERROR "G32S105_OVERRIDE: missing ${description}: ${replacement}")
    endif()
    g32s105_replace_source_raw(${target_name} "${original}" "${replacement}" "${description}")
endfunction()



# Driver and middleware behavior required by the product.
if(CONFIG_BUILD_CORE_V1)
    # The SDK LVGL CMake globs demo sources unconditionally even though the
    # product sets LV_BUILD_DEMOS=0. Remove them from the target: they add no
    # runtime value and the SDK demo copy may depend on port-private symbols.
    get_target_property(_g32s105_lvgl_sources
        ${SDK_FIRMWARE_TARGET} SOURCES)
    if(_g32s105_lvgl_sources)
        set(_g32s105_lvgl_without_demos)
        foreach(_source IN LISTS _g32s105_lvgl_sources)
            get_filename_component(_absolute "${_source}" ABSOLUTE)
            if(_absolute MATCHES
               "/code/third_party/lvgl9/demos/")
                message(STATUS
                    "G32S105_OVERRIDE: remove disabled LVGL demo ${_absolute}")
            else()
                list(APPEND _g32s105_lvgl_without_demos "${_source}")
            endif()
        endforeach()
        set_property(TARGET ${SDK_FIRMWARE_TARGET} PROPERTY SOURCES
            ${_g32s105_lvgl_without_demos})
    endif()

    # The SDK LVGL CMake has already appended its stock LV_CONF_PATH to the
    # target. Replace that exact property entry before generation.
    get_target_property(_g32s105_defs ${SDK_FIRMWARE_TARGET} COMPILE_DEFINITIONS)
    set(_g32s105_defs_replaced)
    set(_g32s105_lv_conf_replaced FALSE)
    foreach(_def IN LISTS _g32s105_defs)
        if(_def MATCHES "^LV_CONF_PATH=")
            list(APPEND _g32s105_defs_replaced
                "LV_CONF_PATH=\"${_g32s105_override_root}/code/middleware/lvgl/lvgl9/lv_conf.h\"")
            set(_g32s105_lv_conf_replaced TRUE)
        else()
            list(APPEND _g32s105_defs_replaced "${_def}")
        endif()
    endforeach()
    if(NOT _g32s105_lv_conf_replaced)
        message(FATAL_ERROR
            "G32S105_OVERRIDE: SDK did not provide LV_CONF_PATH on ${SDK_FIRMWARE_TARGET}")
    endif()
    set_property(TARGET ${SDK_FIRMWARE_TARGET} PROPERTY
        COMPILE_DEFINITIONS ${_g32s105_defs_replaced})
    g32s105_replace_source_optional(
        imde_tp_af_resample_v1
        "code/third_party/af_resample/src/af_resample.c"
        "single-precision AF resampler")
    g32s105_replace_source_optional(
        imde_im_fb_v1
        "code/middleware/fb/src/fb.c"
        "framebuffer core")
    g32s105_replace_source_optional(
        imde_im_fb_v1
        "code/middleware/fb/src/fb_dpu_g32s10.c"
        "G32S105 direct-DPU framebuffer backend")
    g32s105_replace_source_optional(
        imde_dfs_v1
        "code/middleware/filesystem/dfs/core/filesystem_init.c"
        "DFS initialization")
    g32s105_replace_source_optional(
        imde_dfs_yaffs_v1
        "code/middleware/filesystem/dfs/backends/yaffs/dfs_yaffs.c"
        "read-only YAFFS mount policy")
    g32s105_replace_source_optional(
        imde_dfs_yaffs_v1
        "code/middleware/filesystem/dfs/backends/yaffs/yaffs_osglue.c"
        "skip background GC on read-only YAFFS volumes")
    g32s105_replace_source_optional(
        imde_dfs_yaffs_v1
        "code/middleware/filesystem/dfs/backends/yaffs/yaffs_flashif.c"
        "YAFFS raw NAND ECC status propagation")
    g32s105_replace_source_optional(
        imde_im_mtd_v1
        "code/middleware/mtd/src/im_mtd_raw.c"
        "raw NAND ECC status accessor")
    if(TARGET imde_tp_yaffs_v1)
        g32s105_replace_source_optional(
            imde_tp_yaffs_v1
            "code/third_party/yaffs/direct/yaffsfs.c"
            "read-only YAFFS filesystem lifecycle guards")
        g32s105_replace_source_optional(
            imde_tp_yaffs_v1
            "code/third_party/yaffs/yaffs_guts.c"
            "read-only YAFFS allocator and GC guards")
        # yaffs_guts.c is replaced at the same relative path, so quoted
        # includes of yaffs_guts.h resolve to the override copy first. Keep
        # the directory ahead of the SDK include path for direct/yaffsfs.c as
        # well; its public flush-result declaration must match the override
        # implementation.
        target_include_directories(imde_tp_yaffs_v1 BEFORE PRIVATE
            "${_g32s105_override_root}/code/third_party/yaffs")
        g32s105_replace_source_optional(
            imde_tp_yaffs_v1
            "code/third_party/yaffs/yaffs_yaffs2.c"
            "YAFFS2 scanner object-list initialization and read-only guards")
        g32s105_replace_source_optional(
            imde_tp_yaffs_v1
            "code/third_party/yaffs/yaffs_tagsmarshall.c"
            "YAFFS2 deterministic tag-read failure handling")
    endif()
    g32s105_replace_source_optional(
        imde_im_sfc_v1
        "code/middleware/sfc/src/im_sfc_nand.c"
        "all-partition normalization and NAND failure diagnostics")
    g32s105_replace_source_optional(
        imde_im_sfc_v1
        "code/middleware/sfc/src/nand_devices/im_sfc_nand_foresee.c"
        "FS35SQA001G on-die ECC configuration")
endif()

# Component source replacements for the product BT and IMAF services. These
# files live under sdk_overrides/code/components/ with the same relative paths
# as the ignored SDK components checkout.
if(CONFIG_BUILD_CORE_V1)
    if(TARGET imde_bt_service_v1)
        g32s105_replace_component_source(
            imde_bt_service_v1
            "bt/src/im_bt_config.c"
            "BT configuration persistence")
        g32s105_replace_component_source(
            imde_bt_service_v1
            "bt/src/im_bt_link_key_store_file.c"
            "BT link-key storage")
        g32s105_replace_component_source(
            imde_bt_service_v1
            "bt/src/im_bt_service.c"
            "BT service lifecycle")
    endif()
    if(TARGET imde_imaf_v1)
        g32s105_replace_component_source(
            imde_imaf_v1
            "imaf/common/src/im_af_device.c"
            "IMAF device lifecycle")
        g32s105_replace_component_source(
            imde_imaf_v1
            "imaf/player/src/mix/im_af_player_mix_runtime.c"
            "IMAF mixer runtime")
    endif()
endif()

# The generated LVGL source list is known at configure time. Replace the
# upstream implementation units whose product behavior is customized while
# leaving the rest of upstream LVGL untouched.
if(CONFIG_BUILD_CORE_V1)
    # These port implementations are product-owned and live in project
    # platform/, not under sdk_overrides/. Keep their replacements in the same
    # manifest as all other SDK source overrides.
    g32s105_replace_sdk_source(
        ${SDK_FIRMWARE_TARGET}
        "${SDK_ROOT}/code/middleware/lvgl/lvgl9/lv_port_disp.c"
        "${CMAKE_CURRENT_LIST_DIR}/src/platform/lv_port_disp.c"
        "G32S105 direct-DPU LVGL display port")
    g32s105_replace_sdk_source(
        ${SDK_FIRMWARE_TARGET}
        "${SDK_ROOT}/code/middleware/lvgl/lv_port_panel.c"
        "${CMAKE_CURRENT_LIST_DIR}/src/platform/lv_port_panel.c"
        "G32S105 direct-DPU panel port")
    # This product build has no touch controller. The SDK LVGL CMake adds the
    # generic input adapters unconditionally, so remove them from the target
    # when touch/input support is disabled in the product defconfig.
    if(NOT CONFIG_DEVICE_TOUCH_GT9XX AND NOT CONFIG_MIDDLEWARE_INPUT)
        get_target_property(_g32s105_lvgl_sources
            ${SDK_FIRMWARE_TARGET} SOURCES)
        set(_g32s105_lvgl_without_touch)
        foreach(_source IN LISTS _g32s105_lvgl_sources)
            get_filename_component(_absolute "${_source}" ABSOLUTE)
            if(_absolute MATCHES
               "/code/middleware/lvgl/(lv_port_touch|lvgl9/lv_port_indev)\\.c$")
                message(STATUS
                    "G32S105_OVERRIDE: remove disabled touch source ${_absolute}")
            else()
                list(APPEND _g32s105_lvgl_without_touch "${_source}")
            endif()
        endforeach()
        set_property(TARGET ${SDK_FIRMWARE_TARGET} PROPERTY SOURCES
            ${_g32s105_lvgl_without_touch})
    endif()

    # The stock POSIX adapter targets host libc's stdio/errno ABI. The SDK's
    # DFS exposes a POSIX-like API with a different handle layout, so use the
    # project bridge when file-backed LVGL resources are enabled.
    g32s105_replace_sdk_source(
        ${SDK_FIRMWARE_TARGET}
        "${SDK_ROOT}/code/third_party/lvgl9/src/libs/fsdrv/lv_fs_posix.c"
        "${_g32s105_override_root}/code/middleware/lvgl/lvgl9/lv_fs_posix.c"
        "SDK DFS-backed LVGL POSIX filesystem driver")

    # Header-only product extensions do not need a source swap.
    foreach(_header IN ITEMS
        "code/middleware/fb/include/fb.h"
        "code/middleware/fb/include/fb_dpu.h"
        "code/middleware/lvgl/lv_port_disp.h"
        "code/middleware/lvgl/lv_port_panel.h"
        "code/middleware/net/net_adapter/wireless/bt/im_bt.h"
        "code/devices/wireless/skw6621/bt_demo/bt_demo/app/demo/a2dp_sink/swtbt_stack_a2dp_sink.h"
        "code/devices/wireless/skw6621/bt_demo/bt_demo/app/demo/avrcp/swtbt_stack_avrcp.h"
        "code/components/bt/include/im_bt_config.h"
        "code/components/bt/src/im_bt_link_key_store_file.h")
        if(NOT EXISTS "${_g32s105_override_root}/${_header}")
            message(FATAL_ERROR
                "G32S105_OVERRIDE: missing header override ${_header}")
        endif()
    endforeach()

    # Bluetooth sources are added to the image by the SKW6621 component CMake.
    # Their target is the main firmware target, so replace by exact source path.
    foreach(_relative IN ITEMS
        "code/devices/wireless/skw6621/bt_demo/bt_demo/app/demo/a2dp_sink/swtbt_stack_a2dp_sink.c"
        "code/devices/wireless/skw6621/bt_demo/bt_demo/app/demo/a2dp_sink/swtbt_stack_sbc_decode.c"
        "code/devices/wireless/skw6621/bt_demo/bt_demo/app/demo/avrcp/swtbt_stack_avrcp.c"
        "code/devices/wireless/skw6621/bt_demo/bt_demo/app/demo/classic/swtbt_stack_classic.c"
        "code/devices/wireless/skw6621/bt_demo/bt_demo/app/demo/swtbt_stack_demos.c"
        "code/devices/wireless/skw6621/bt_demo/bt_demo/app/swtbt_stack_host.c"
        "code/devices/wireless/skw6621/im_bt_skw6621.c"
        "code/middleware/net/net_adapter/wireless/bt/im_bt.c")
        g32s105_replace_sdk_source(
            ${SDK_FIRMWARE_TARGET}
            "${SDK_ROOT}/${_relative}"
            "${_g32s105_override_root}/${_relative}"
            "product source")
    endforeach()
endif()
