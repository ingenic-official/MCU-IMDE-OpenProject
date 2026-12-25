set(AI_CAMERA_HUB_ROOT "${CMAKE_CURRENT_LIST_DIR}")
set(AI_CAMERA_HUB_SRC "${AI_CAMERA_HUB_ROOT}/src")
set(AI_CAMERA_HUB_INCLUDE "${AI_CAMERA_HUB_ROOT}/include")

if(NOT CONFIG_AI_CAMERA_HUB)
    return()
endif()

if(NOT CONFIG_COMPONENT_ALGORITHM_MULTI_OBJ OR
   NOT CONFIG_COMPONENT_ALGORITHM_TTS OR
   NOT CONFIG_MIDDLEWARE_TNPU OR
   NOT CONFIG_IMVF OR
   NOT CONFIG_IMVF_ENABLE_CAMERA OR
   NOT CONFIG_IMVF_ENABLE_JPEGE OR
   NOT CONFIG_IMVF_ENABLE_OSD OR
   NOT CONFIG_DEVICE_SENSOR_GC0308_DVP OR
   NOT CONFIG_DEVICE_SENSOR_SC035_MIPI)
    message(FATAL_ERROR
        "AI Camera Hub requires IMVF camera/JPEGE/OSD, "
        "multi-object detection, TTS, and the GC0308 and SC035HGS sensors")
endif()

if(NOT CONFIG_BOARD_G32S103_EVB)
    message(FATAL_ERROR
        "AI Camera Hub requires CONFIG_BOARD_G32S103_EVB=y")
endif()

set(_hub_sources
    "${AI_CAMERA_HUB_SRC}/main.c"
    "${AI_CAMERA_HUB_SRC}/ogc_camera.c"
    "${AI_CAMERA_HUB_SRC}/ogc_fill_light.c"
    "${AI_CAMERA_HUB_SRC}/ogc_gesture_service.c"
    "${AI_CAMERA_HUB_SRC}/ogc_uvc_service.c")
set(_hub_include_dirs
    "${AI_CAMERA_HUB_INCLUDE}"
    "${SDK_ROOT}/code/middleware/filesystem/include"
    "${SDK_ROOT}/code/middleware/audio/include"
    "${SDK_ROOT}/components/imvf/include"
    "${SDK_ROOT}/components/algorithm/g32s10/TNPU/public/include"
    "${SDK_ROOT}/components/algorithm/g32s10/TNPU/multi_obj_det/include"
    "${SDK_ROOT}/components/algorithm/g32s10/TNPU/tts/include")

set(_hub_combined_model
    "${SDK_ROOT}/components/algorithm/g32s10/TNPU/multi_obj_det/model/s10_multi_person_ges_reid.mgk")
if(NOT EXISTS "${_hub_combined_model}")
    message(FATAL_ERROR
        "AI Camera Hub combined multi-object model not found: "
        "${_hub_combined_model}")
endif()
if(NOT CONFIG_MIDDLEWARE_SFC_NAND_PARAM_OFFSET)
    message(FATAL_ERROR
        "AI Camera Hub requires CONFIG_MIDDLEWARE_SFC_NAND_PARAM_OFFSET")
endif()

target_sources(${SDK_FIRMWARE_TARGET} PRIVATE ${_hub_sources})
target_include_directories(${SDK_FIRMWARE_TARGET} PRIVATE ${_hub_include_dirs})
target_compile_definitions(${SDK_FIRMWARE_TARGET} PRIVATE
    "OGC_COMBINED_MODEL_MGK=\"${_hub_combined_model}\"")
target_compile_options(${SDK_FIRMWARE_TARGET} PRIVATE -flto -g0)
target_link_options(${SDK_FIRMWARE_TARGET} PRIVATE -flto -g0)

set(_hub_partition_config
    "${AI_CAMERA_HUB_ROOT}/config/nand_partitions.cfg")
set(_hub_partition_generator
    "${AI_CAMERA_HUB_ROOT}/tools/generate_nand_partitions.py")
set(_hub_partition_table
    "${SDK_TARGET_ARTIFACT_DIR}/nand_partitions.bin")
set(_hub_boot_packer
    "${AI_CAMERA_HUB_ROOT}/tools/package_nand_boot.py")
set(_hub_boot_image
    "${SDK_TARGET_ARTIFACT_DIR}/ai_camera_hub_boot.bin")

add_custom_command(
    OUTPUT "${_hub_partition_table}"
    COMMAND ${Python3_EXECUTABLE}
            "${_hub_partition_generator}"
            --config "${_hub_partition_config}"
            --output "${_hub_partition_table}"
    DEPENDS
        "${_hub_partition_generator}"
        "${_hub_partition_config}"
    VERBATIM)

add_custom_target(ai_camera_hub_nand_partitions ALL
    DEPENDS "${_hub_partition_table}")

add_custom_command(
    OUTPUT "${_hub_boot_image}"
    COMMAND ${Python3_EXECUTABLE} "${_hub_boot_packer}"
            "${SDK_TARGET_PACKED_BIN}"
            "${_hub_partition_table}"
            "${_hub_boot_image}"
            --boot-size "0x800000"
            --parameter-offset "${CONFIG_MIDDLEWARE_SFC_NAND_PARAM_OFFSET}"
    DEPENDS
        "${_hub_boot_packer}"
        "${_hub_partition_table}"
        "${SDK_TARGET_PACKED_BIN}"
    VERBATIM)

add_custom_target(ai_camera_hub_boot ALL
    DEPENDS "${_hub_boot_image}")
if(TARGET ${SDK_FIRMWARE_PACK_TARGET})
    add_dependencies(ai_camera_hub_boot ${SDK_FIRMWARE_PACK_TARGET})
endif()
if(TARGET ${SDK_FIRMWARE_ARTIFACTS_TARGET})
    add_dependencies(${SDK_FIRMWARE_ARTIFACTS_TARGET} ai_camera_hub_boot)
endif()
