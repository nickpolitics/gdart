cmake_minimum_required(VERSION 3.29)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(gdart VERSION 3.1.0)

add_library(${PROJECT_NAME} SHARED src/main.cpp src/ImportPopup.cpp src/GalleryPopup.cpp src/Saved.cpp src/SelectPopup.cpp src/ResizeBar.cpp src/Logo.cpp src/Place.cpp src/Spread.cpp src/Converter.cpp src/Shapes.cpp src/Work.cpp src/PixelArt.cpp src/Load.cpp src/WebP.cpp src/Video.cpp)
target_compile_definitions(${PROJECT_NAME} PRIVATE NOMINMAX)
# RelWithDebInfo comes with /Ob1, which leaves small functions out of line. That makes the converter much slower.
if (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU")
    set(FAST_BUILD -O2)  # clang++, which GitHub builds with, does not know the other names
else()
    set(FAST_BUILD /O2 /Ob2)
endif()
target_compile_options(${PROJECT_NAME} PRIVATE ${FAST_BUILD})

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "GEODE_SDK is not set. Install the Geode SDK first: https://docs.geode-sdk.org/getting-started/")
endif()

add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)
setup_geode_mod(${PROJECT_NAME})
# Google's decoder for WebM (VP8 and VP9), version 1.17.0, without the encoder. See third_party/libvpx/LICENSE.
enable_language(C)
add_library(vpxdec STATIC
    third_party/libvpx/vp8/common/alloccommon.c
    third_party/libvpx/vp8/common/blockd.c
    third_party/libvpx/vp8/common/dequantize.c
    third_party/libvpx/vp8/common/entropy.c
    third_party/libvpx/vp8/common/entropymode.c
    third_party/libvpx/vp8/common/entropymv.c
    third_party/libvpx/vp8/common/extend.c
    third_party/libvpx/vp8/common/filter.c
    third_party/libvpx/vp8/common/findnearmv.c
    third_party/libvpx/vp8/common/generic/systemdependent.c
    third_party/libvpx/vp8/common/idct_blk.c
    third_party/libvpx/vp8/common/idctllm.c
    third_party/libvpx/vp8/common/loopfilter_filters.c
    third_party/libvpx/vp8/common/mbpitch.c
    third_party/libvpx/vp8/common/modecont.c
    third_party/libvpx/vp8/common/quant_common.c
    third_party/libvpx/vp8/common/reconinter.c
    third_party/libvpx/vp8/common/reconintra.c
    third_party/libvpx/vp8/common/reconintra4x4.c
    third_party/libvpx/vp8/common/rtcd.c
    third_party/libvpx/vp8/common/setupintrarecon.c
    third_party/libvpx/vp8/common/swapyv12buffer.c
    third_party/libvpx/vp8/common/treecoder.c
    third_party/libvpx/vp8/common/vp8_loopfilter.c
    third_party/libvpx/vp8/decoder/dboolhuff.c
    third_party/libvpx/vp8/decoder/decodeframe.c
    third_party/libvpx/vp8/decoder/decodemv.c
    third_party/libvpx/vp8/decoder/detokenize.c
    third_party/libvpx/vp8/decoder/onyxd_if.c
    third_party/libvpx/vp8/decoder/threading.c
    third_party/libvpx/vp8/vp8_dx_iface.c
    third_party/libvpx/vp9/common/vp9_alloccommon.c
    third_party/libvpx/vp9/common/vp9_blockd.c
    third_party/libvpx/vp9/common/vp9_common_data.c
    third_party/libvpx/vp9/common/vp9_entropy.c
    third_party/libvpx/vp9/common/vp9_entropymode.c
    third_party/libvpx/vp9/common/vp9_entropymv.c
    third_party/libvpx/vp9/common/vp9_filter.c
    third_party/libvpx/vp9/common/vp9_frame_buffers.c
    third_party/libvpx/vp9/common/vp9_idct.c
    third_party/libvpx/vp9/common/vp9_loopfilter.c
    third_party/libvpx/vp9/common/vp9_mvref_common.c
    third_party/libvpx/vp9/common/vp9_pred_common.c
    third_party/libvpx/vp9/common/vp9_quant_common.c
    third_party/libvpx/vp9/common/vp9_reconinter.c
    third_party/libvpx/vp9/common/vp9_reconintra.c
    third_party/libvpx/vp9/common/vp9_rtcd.c
    third_party/libvpx/vp9/common/vp9_scale.c
    third_party/libvpx/vp9/common/vp9_scan.c
    third_party/libvpx/vp9/common/vp9_seg_common.c
    third_party/libvpx/vp9/common/vp9_thread_common.c
    third_party/libvpx/vp9/common/vp9_tile_common.c
    third_party/libvpx/vp9/decoder/vp9_decodeframe.c
    third_party/libvpx/vp9/decoder/vp9_decodemv.c
    third_party/libvpx/vp9/decoder/vp9_decoder.c
    third_party/libvpx/vp9/decoder/vp9_detokenize.c
    third_party/libvpx/vp9/decoder/vp9_dsubexp.c
    third_party/libvpx/vp9/decoder/vp9_job_queue.c
    third_party/libvpx/vp9/vp9_dx_iface.c
    third_party/libvpx/vp9/vp9_iface_common.c
    third_party/libvpx/vpx/src/vpx_codec.c
    third_party/libvpx/vpx/src/vpx_decoder.c
    third_party/libvpx/vpx/src/vpx_encoder.c
    third_party/libvpx/vpx/src/vpx_image.c
    third_party/libvpx/vpx_dsp/bitreader.c
    third_party/libvpx/vpx_dsp/bitreader_buffer.c
    third_party/libvpx/vpx_dsp/intrapred.c
    third_party/libvpx/vpx_dsp/inv_txfm.c
    third_party/libvpx/vpx_dsp/loopfilter.c
    third_party/libvpx/vpx_dsp/prob.c
    third_party/libvpx/vpx_dsp/skin_detection.c
    third_party/libvpx/vpx_dsp/vpx_convolve.c
    third_party/libvpx/vpx_dsp/vpx_dsp_rtcd.c
    third_party/libvpx/vpx_mem/vpx_mem.c
    third_party/libvpx/vpx_scale/generic/gen_scalers.c
    third_party/libvpx/vpx_scale/generic/vpx_scale.c
    third_party/libvpx/vpx_scale/generic/yv12config.c
    third_party/libvpx/vpx_scale/generic/yv12extend.c
    third_party/libvpx/vpx_scale/vpx_scale_rtcd.c
    third_party/libvpx/vpx_util/vpx_thread.c
    third_party/libvpx/vpx_util/vpx_write_yuv_frame.c
    third_party/libvpx/vpx_config.c
)
target_include_directories(vpxdec PUBLIC third_party/libvpx PRIVATE third_party/libvpx/vp8 third_party/libvpx/vp9)
if (CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "GNU")
    target_compile_options(vpxdec PRIVATE -O2 -w)
else()
    target_compile_options(vpxdec PRIVATE ${FAST_BUILD} /w)
endif()

# Media Foundation decodes MP4. Some Windows editions lack it, so it is only loaded when a video is opened.
set(VIDEO_LIBS vpxdec windowscodecs ole32 mfplat mfreadwrite mfuuid propsys delayimp)
target_link_libraries(${PROJECT_NAME} ${VIDEO_LIBS})
target_link_options(${PROJECT_NAME} PRIVATE LINKER:/DELAYLOAD:mfplat.dll LINKER:/DELAYLOAD:mfreadwrite.dll)

# The converter on its own, for testing without the game: configure with -DPIXTEST=ON.
option(PIXTEST "Build the converter test program" OFF)
if (PIXTEST)
    add_library(converter STATIC src/Converter.cpp src/Shapes.cpp src/Work.cpp src/PixelArt.cpp src/Load.cpp src/WebP.cpp src/Video.cpp)
    target_compile_definitions(converter PUBLIC NOMINMAX _CRT_SECURE_NO_WARNINGS)
    target_compile_options(converter PRIVATE ${FAST_BUILD})
    target_link_libraries(converter PUBLIC ${VIDEO_LIBS})

    add_executable(pixtest test/main.cpp)
    target_link_libraries(pixtest converter)

    # Experiments, to find out whether an idea is worth it. Each one says at its top how to use it.
    foreach (name motion scale shapes tracks triggers)
        add_executable(${name}test test/${name}.cpp)
        target_link_libraries(${name}test converter)
    endforeach()

    add_executable(spreadtest test/spread.cpp src/Spread.cpp)
    target_compile_definitions(spreadtest PRIVATE NOMINMAX)
    add_executable(etatest test/eta.cpp)
    add_executable(savedtest test/saved.cpp src/Saved.cpp)
    target_link_libraries(savedtest converter)
endif()
