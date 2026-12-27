cmake_minimum_required(VERSION 3.21)
project(Vk264 LANGUAGES CXX)

find_package(Vulkan REQUIRED COMPONENTS glslc)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/Vk264VulkanRuntime.cmake")

set(shader_dir "${CMAKE_CURRENT_BINARY_DIR}/shaders")
set(shader_dependencies "shaders/layout.glsl" "shaders/parallel_entropy.glsl"
    "shaders/transform.glsl" "shaders/bitstream.glsl" "shaders/deblock_tables.glsl"
    "shaders/macroblock_syntax.glsl" "shaders/deblock_filter.glsl"
    "shaders/cabac.glsl" "shaders/cabac_tables.glsl" "shaders/cabac_rd.glsl" "shaders/cabac_rd_entropy.glsl" "shaders/rdcost.glsl"
    "shaders/trellis.glsl" "shaders/veryfast.glsl" "shaders/faster.glsl" "shaders/parity_cache.glsl"
    "shaders/history.glsl" "shaders/reference_metadata.glsl" "shaders/direct_math.glsl"
    "shaders/b_prediction.glsl" "shaders/fast_search.glsl" "shaders/fast_production.glsl"
    "shaders/intra_rd_scratch.glsl" "shaders/rd_production_scratch.glsl"
    "x264-vulkan/vulkan/cavlc_residual.glsl")
foreach(shader IN ITEMS pyramid halfpel motion spatial older_references residual flat_intra deblock deblock_frame mb_flags mb_entropy entropy cabac slice_offsets slice_bodies scan assemble repack parity_counts b_direct p16_rd)
    set(output "${shader_dir}/${shader}.spv")
    add_custom_command(OUTPUT "${output}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${shader_dir}"
        COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${shader}.comp" -o "${output}"
        DEPENDS "shaders/${shader}.comp" ${shader_dependencies}
        VERBATIM)
    list(APPEND shaders "${output}")
endforeach()

# CABAC RD reuses the verified pixel candidate producer but replaces only the
# CAVLC cost model with the size-only CABAC writer.
set(output "${shader_dir}/p16_rd_cabac.spv")
add_custom_command(OUTPUT "${output}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${shader_dir}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O -DVK264_CABAC_RD=1
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/p16_rd.comp" -o "${output}"
    DEPENDS "shaders/p16_rd.comp" "shaders/cabac_rd.glsl" ${shader_dependencies}
    VERBATIM)
list(APPEND shaders "${output}")

set(output "${shader_dir}/p16_rd_cabac_p.spv")
add_custom_command(OUTPUT "${output}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${shader_dir}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O -DVK264_CABAC_RD=1 -DVK264_CABAC_P_RD=1
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/p16_rd.comp" -o "${output}"
    DEPENDS "shaders/p16_rd.comp" "shaders/cabac_rd.glsl" ${shader_dependencies}
    VERBATIM)
list(APPEND shaders "${output}")

set(output "${shader_dir}/residual_cabac.spv")
add_custom_command(OUTPUT "${output}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${shader_dir}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O -DVK264_CABAC_SERIAL=1
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/residual.comp" -o "${output}"
    DEPENDS "shaders/residual.comp" ${shader_dependencies}
    VERBATIM)
list(APPEND shaders "${output}")

# parity_serial includes the motion and residual implementations as source
# copies with their individual #version directives removed. GLSL permits only
# one #version in the final translation unit; the originals remain unchanged.
set(parity_serial_include_dir "${CMAKE_CURRENT_BINARY_DIR}/parity_serial_include")
add_custom_command(
    OUTPUT "${parity_serial_include_dir}/motion.inc" "${parity_serial_include_dir}/residual.inc"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${parity_serial_include_dir}"
    COMMAND "${CMAKE_COMMAND}"
            "-DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/shaders/motion.comp"
            "-DOUTPUT=${parity_serial_include_dir}/motion.inc"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/StripShaderVersion.cmake"
    COMMAND "${CMAKE_COMMAND}"
            "-DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/shaders/residual.comp"
            "-DOUTPUT=${parity_serial_include_dir}/residual.inc"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/StripShaderVersion.cmake"
    DEPENDS "shaders/motion.comp" "shaders/residual.comp"
            "cmake/StripShaderVersion.cmake"
    VERBATIM)
set(output "${shader_dir}/parity_serial.spv")
add_custom_command(
    OUTPUT "${output}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${shader_dir}"
    COMMAND Vulkan::glslc --target-env=vulkan1.1 -O
            "-I${parity_serial_include_dir}" "-I${CMAKE_CURRENT_SOURCE_DIR}/shaders"
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/parity_serial.comp" -o "${output}"
    DEPENDS "shaders/parity_serial.comp"
            "${parity_serial_include_dir}/motion.inc" "${parity_serial_include_dir}/residual.inc"
            ${shader_dependencies}
    VERBATIM)
list(APPEND shaders "${output}")

foreach(pass RANGE 0 2)
    set(output "${shader_dir}/slice_epb${pass}.spv")
    add_custom_command(OUTPUT "${output}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${shader_dir}"
        COMMAND Vulkan::glslc --target-env=vulkan1.1 -O -DWX_EPB_PASS=${pass}
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/slice_epb.comp" -o "${output}"
        DEPENDS "shaders/slice_epb.comp" ${shader_dependencies}
        VERBATIM)
    list(APPEND shaders "${output}")
endforeach()

add_custom_target(vk264_shaders DEPENDS ${shaders})
add_executable(vk264 src/main.cpp src/gpu.cpp
    src/encode_loop.hpp src/frame_source.hpp src/schedule.hpp src/twopass.hpp)
add_dependencies(vk264 vk264_shaders)
target_link_libraries(vk264 PRIVATE Vulkan::Vulkan)
vk264_deploy_vulkan_runtime(vk264)
target_compile_features(vk264 PRIVATE cxx_std_17)
target_compile_definitions(vk264 PRIVATE WX_SHADER_DIR="${shader_dir}"
    WX_RING)
if(MSVC)
    target_compile_options(vk264 PRIVATE /W4)
else()
    target_compile_options(vk264 PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
add_subdirectory(x264-vulkan/vulkan)
target_link_libraries(vk264 PRIVATE x264_vulkan_backend)

option(WX_REQUIRE_TESTS "Fail configuration when test prerequisites are missing instead of silently registering no reconstruction tests" OFF)

if(BUILD_TESTING)
    # CLI smoke tests need no GPU, Python, or FFmpeg: they guard argument
    # handling and preset reporting on machines that cannot run the full
    # reconstruction suite (e.g. headless CI). They exit before Vulkan init.
    add_test(NAME cli_help COMMAND $<TARGET_FILE:vk264> --help)
    add_test(NAME cli_list_presets COMMAND $<TARGET_FILE:vk264> --list-presets)

    # GPU-free unit tests for the pure host modules (schedule, two-pass
    # planner, frame source). They exercise CPU-side logic on any machine.
    add_executable(vk264_unit_tests tests/unit_tests.cpp)
    target_compile_features(vk264_unit_tests PRIVATE cxx_std_17)
    add_test(NAME unit_tests COMMAND $<TARGET_FILE:vk264_unit_tests>
             WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_FOUND)
        add_test(NAME parity_stream_comparator
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/harness/parity_selftest.py")
    endif()
    find_program(FFMPEG ffmpeg)
    find_program(FFPROBE ffprobe)
    if(NOT Python3_FOUND OR NOT FFMPEG OR NOT FFPROBE)
        # Previously this silently registered zero reconstruction tests, so
        # `ctest` passed vacuously on any machine missing the tools.
        if(WX_REQUIRE_TESTS)
            message(FATAL_ERROR "BUILD_TESTING is on but Python/FFmpeg/FFprobe were not found; install them or set WX_REQUIRE_TESTS=OFF")
        endif()
        message(WARNING "Python3/FFmpeg/FFprobe not all found: reconstruction tests (shader_reconstruction, vulkan_encoder_reconstruction, vulkan_cavlc_reconstruction) will NOT be registered. Set WX_REQUIRE_TESTS=ON to make this fatal.")
    endif()
    if(Python3_FOUND AND FFMPEG AND FFPROBE)
        add_test(NAME shader_reconstruction
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/harness/check.py"
                    --encoder $<TARGET_FILE:vk264> --ffmpeg "${FFMPEG}" --ffprobe "${FFPROBE}")
        add_test(NAME vulkan_encoder_reconstruction
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/harness/check.py"
                    --encoder $<TARGET_FILE:vk264> --ffmpeg "${FFMPEG}" --ffprobe "${FFPROBE}" --vulkan)
        add_test(NAME vulkan_cavlc_reconstruction
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/harness/check.py"
                    --encoder $<TARGET_FILE:vk264> --ffmpeg "${FFMPEG}" --ffprobe "${FFPROBE}" --vulkan --entropy cavlc)
        add_test(NAME color_signalling
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/harness/color_check.py"
                    --encoder $<TARGET_FILE:vk264> --ffmpeg "${FFMPEG}" --ffprobe "${FFPROBE}")
        add_test(NAME deterministic_output
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/harness/determinism_check.py"
                    --encoder $<TARGET_FILE:vk264> --ffmpeg "${FFMPEG}" --ffprobe "${FFPROBE}")
        add_test(NAME parity_serial_golden
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/harness/parity_serial_golden.py"
                    --encoder $<TARGET_FILE:vk264> --ffmpeg "${FFMPEG}" --ffprobe "${FFPROBE}")
        set_tests_properties(parity_serial_golden PROPERTIES ENVIRONMENT "VK264_PARITY_SERIAL=1")
        add_test(NAME parity_wave_golden
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/harness/parity_serial_golden.py"
                    --encoder $<TARGET_FILE:vk264> --ffmpeg "${FFMPEG}" --ffprobe "${FFPROBE}")
        set_tests_properties(parity_wave_golden PROPERTIES ENVIRONMENT "VK264_PARITY_SERIAL=")
        add_test(NAME p16_rd_checkpoint
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/harness/p16_rd_checkpoint.py"
                    --encoder $<TARGET_FILE:vk264> --ffmpeg "${FFMPEG}" --ffprobe "${FFPROBE}")
        add_test(NAME cabac_rd_checkpoint
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/harness/cabac_rd_checkpoint.py"
                    --encoder $<TARGET_FILE:vk264> --ffmpeg "${FFMPEG}" --ffprobe "${FFPROBE}")
    endif()
endif()

option(WX_BUILD_OBS "Build the Windows x64 OBS encoder plugin" OFF)
if(WX_BUILD_OBS)
    enable_language(C)
    if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
        message(FATAL_ERROR "The OBS preview target requires a Windows x64 MSVC build")
    endif()
    add_subdirectory(obs)
endif()
