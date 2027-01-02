cmake_minimum_required(VERSION 3.25)

# vcpkg (manifest mode): static libs + static CRT, release only. See triplets/x64-windows-deneb.cmake.
# Windows on ARM64 (build.cmd arm64): the same with triplets/arm64-windows-deneb.cmake, by Visual Studio's ARM64 compiler,
# whose command prompt tells it here. Its libraries have a folder of their own: vcpkg removes what the one it is given has
# of another triplet.
if("$ENV{VSCMD_ARG_TGT_ARCH}" STREQUAL "arm64")
    set(VCPKG_TARGET_TRIPLET "arm64-windows-deneb" CACHE STRING "")
endif()
set(VCPKG_TARGET_TRIPLET "x64-windows-deneb" CACHE STRING "")
if(VCPKG_TARGET_TRIPLET MATCHES "^arm64-")
    set(DENEB_ARM64 ON)
    set(DENEB_ARCH arm64)
    set(VCPKG_INSTALLED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/build/vcpkg_installed_arm64" CACHE STRING "")
else()
    set(DENEB_ARM64 OFF)
    set(DENEB_ARCH x64)
endif()
set(VCPKG_HOST_TRIPLET "x64-windows" CACHE STRING "")
set(VCPKG_OVERLAY_TRIPLETS "${CMAKE_CURRENT_SOURCE_DIR}/triplets" CACHE STRING "")
# ports/lunasvg replaces vcpkg's lunasvg (an <image> in an SVG opens no file; no system font scan). It is named in
# vcpkg-configuration.json, not here: a cache variable would be ignored by build folders configured before it.
set(VCPKG_INSTALLED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/build/vcpkg_installed" CACHE STRING "")
if(NOT CMAKE_TOOLCHAIN_FILE AND DEFINED ENV{VCPKG_ROOT})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake" CACHE FILEPATH "")
endif()

# A port of ours changed (a patch, its vcpkg.json): vcpkg run again by the next build, not only by the next configuration.
file(GLOB DENEB_PORT_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ports/*/*" "${CMAKE_CURRENT_SOURCE_DIR}/triplets/*")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${DENEB_PORT_FILES})

project(Deneb VERSION 1.8.10 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")   # vcpkg libs are /MT release
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()
if(DENEB_ARM64 AND NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "ARM64" OR NOT DENEB_ARM64 AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "ARM64")
    message(FATAL_ERROR "The compiler is for ${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}, the libraries for ${VCPKG_TARGET_TRIPLET}: a build folder is for one of the two")
endif()
# What the SIMD code is compiled for: AVX2, or NEON, which is part of ARM64 (src/arch.h).
if(NOT DENEB_ARM64)
    set(DENEB_ARCH_OPTION /arch:AVX2)
    set(DENEB_SHADOW_STACK /CETCOMPAT)  # (x64's own: the linker knows it for no other processor)
endif()

# ---------------------------------------------------------------- codecs
find_package(openjph CONFIG REQUIRED)
find_package(OpenJPEG CONFIG REQUIRED)
# libjxl ships only pkg-config files; link its static libs directly.
foreach(lib jxl jxl_threads jxl_cms hwy brotlidec brotlienc brotlicommon lcms2)
    find_library(DENEB_LIB_${lib} NAMES ${lib} REQUIRED)
    list(APPEND DENEB_JXL_LIBS ${DENEB_LIB_${lib}})
endforeach()
add_library(deneb_jxl INTERFACE)
target_link_libraries(deneb_jxl INTERFACE ${DENEB_JXL_LIBS})
target_compile_definitions(deneb_jxl INTERFACE JXL_STATIC_DEFINE JXL_THREADS_STATIC_DEFINE JXL_CMS_STATIC_DEFINE)
find_package(libavif CONFIG REQUIRED)
find_package(libyuv CONFIG REQUIRED)  # (libavif's: its 4:2:0 conversion called here in bands, codec/yuv420.cpp)
find_package(libheif CONFIG REQUIRED)
find_package(libraw CONFIG REQUIRED)
find_package(WebP CONFIG REQUIRED)
find_package(libjpeg-turbo CONFIG REQUIRED)
find_package(SPNG CONFIG REQUIRED)
find_package(TIFF REQUIRED)
find_package(charls CONFIG REQUIRED)
find_package(tinyexr CONFIG REQUIRED)
find_package(Stb REQUIRED)
find_package(lunasvg CONFIG REQUIRED)
find_package(pugixml CONFIG REQUIRED)
find_package(libdeflate CONFIG REQUIRED)
find_package(zstd CONFIG REQUIRED)
find_package(ZLIB REQUIRED)
find_package(LibLZMA REQUIRED)  # (libtiff's: .7z comic books, codec/archive.cpp)
find_package(lcms2 CONFIG REQUIRED)
find_package(directxtex CONFIG REQUIRED)  # DDS (codec/dds.cpp): its reader and block decoders, no Direct3D

# ---------------------------------------------------------------- nvJPEG2000 (optional GPU HTJ2K/J2K decode)
# (x64 alone: both SDKs looked for here are the x64 ones)
if(NOT DENEB_ARM64)
set(DENEB_NVJPEG2K_ROOT "$ENV{DENEB_NVJPEG2K_ROOT}" CACHE PATH "nvJPEG2000 SDK root (CUDA 13 build)")
if(NOT DENEB_NVJPEG2K_ROOT AND DEFINED ENV{LUCIORA_NVJPEG2K_ROOT})
    set(DENEB_NVJPEG2K_ROOT "$ENV{LUCIORA_NVJPEG2K_ROOT}" CACHE PATH "" FORCE)
endif()
if(NOT DENEB_NVJPEG2K_ROOT AND EXISTS "D:/Dev/nvjpeg2k-0.12.0/libnvjpeg_2k-windows-x86_64-0.12.0.58_cuda13-archive")
    set(DENEB_NVJPEG2K_ROOT "D:/Dev/nvjpeg2k-0.12.0/libnvjpeg_2k-windows-x86_64-0.12.0.58_cuda13-archive" CACHE PATH "" FORCE)
endif()
find_package(CUDAToolkit QUIET)
find_path(NVJPEG2K_INCLUDE_DIR nvjpeg2k.h HINTS "${DENEB_NVJPEG2K_ROOT}/include")
find_library(NVJPEG2K_LIBRARY nvjpeg2k HINTS "${DENEB_NVJPEG2K_ROOT}/lib")
if(CUDAToolkit_FOUND AND NVJPEG2K_INCLUDE_DIR AND NVJPEG2K_LIBRARY)
    set(DENEB_WITH_NVJPEG2K ON)
    message(STATUS "Deneb: nvJPEG2000 GPU decode enabled (${DENEB_NVJPEG2K_ROOT})")
else()
    set(DENEB_WITH_NVJPEG2K OFF)
    message(STATUS "Deneb: nvJPEG2000 not found - JPEG 2000 decodes on the CPU only")
endif()
endif()
# nvJPEG (CUDA Toolkit, GPU JPEG decode) runs on the CUDA session nvJPEG2000 starts: only with it.
set(DENEB_WITH_NVJPEG OFF)
if(DENEB_WITH_NVJPEG2K AND TARGET CUDA::nvjpeg)
    get_filename_component(DENEB_CUDA_BIN "${CUDAToolkit_BIN_DIR}" ABSOLUTE)
    file(GLOB DENEB_NVJPEG_DLL "${DENEB_CUDA_BIN}/nvjpeg64_*.dll" "${DENEB_CUDA_BIN}/x64/nvjpeg64_*.dll")
    if(DENEB_NVJPEG_DLL)
        list(GET DENEB_NVJPEG_DLL 0 DENEB_NVJPEG_DLL)
        get_filename_component(DENEB_NVJPEG_DLL_NAME "${DENEB_NVJPEG_DLL}" NAME)
        find_file(DENEB_CUDA_EULA EULA.txt HINTS "${DENEB_CUDA_BIN}/.." "${DENEB_CUDA_BIN}/../.." NO_DEFAULT_PATH)
        set(DENEB_WITH_NVJPEG ON)
        message(STATUS "Deneb: nvJPEG GPU decode enabled (${DENEB_NVJPEG_DLL})")
    endif()
endif()

# ---------------------------------------------------------------- shaders (compiled offline: no d3dcompiler at runtime)
find_program(FXC fxc HINTS "$ENV{WindowsSdkVerBinPath}/x64" "C:/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64" REQUIRED)
set(SHADER_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/image.hlsl")
set(SHADER_INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/adjust.hlsl" "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/adjust_cs.hlsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/colormap_table.inc" "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/hist_cs.hlsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/stats_cs.hlsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/raw.hlsl" "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/raw_demosaic.inc")
set(SHADER_OUT "${CMAKE_CURRENT_BINARY_DIR}/shaders")
set(SHADER_HEADERS "${SHADER_OUT}/image_vs.h" "${SHADER_OUT}/image_ps.h" "${SHADER_OUT}/image_adjfree_ps.h"
    "${SHADER_OUT}/image_adjexact_ps.h" "${SHADER_OUT}/down_vs.h" "${SHADER_OUT}/down_ps.h" "${SHADER_OUT}/adjust_cs.h"
    "${SHADER_OUT}/hist_cs.h" "${SHADER_OUT}/stats_count_cs.h" "${SHADER_OUT}/stats_sum_cs.h"
    "${SHADER_OUT}/image_raw_ps.h" "${SHADER_OUT}/image_raw_adjfree_ps.h" "${SHADER_OUT}/image_raw_adjexact_ps.h"
    "${SHADER_OUT}/down_raw_ps.h")
# The three pixel shaders come from the same source (see PSMain in image.hlsl): image_ps.h has no brightness /
# contrast code at all — the one nearly every frame is drawn with; the other two are for files that have an
# adjustment, the free one while their pixels are filtered, the exact one while they are not.
# The same three with DENEB_IMAGE_RAW (raw.hlsl: a camera RAW's Bayer mosaic demosaiced per pixel) are for those
# images alone, with down_raw_ps.h (PSDownRaw: their first reduced level), so no other image pays for the code.
add_custom_command(
    OUTPUT ${SHADER_HEADERS}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${SHADER_OUT}"
    COMMAND "${FXC}" /nologo /O3 /T vs_5_0 /E VSMain /Vn g_VSImage /Fh "${SHADER_OUT}/image_vs.h" "${SHADER_SRC}"
    COMMAND "${FXC}" /nologo /O3 /T ps_5_0 /E PSMain /Vn g_PSImage /Fh "${SHADER_OUT}/image_ps.h" "${SHADER_SRC}"
    COMMAND "${FXC}" /nologo /O3 /D DENEB_IMAGE_ADJUST_FREE /T ps_5_0 /E PSMain /Vn g_PSImageAdjustFree /Fh "${SHADER_OUT}/image_adjfree_ps.h" "${SHADER_SRC}"
    COMMAND "${FXC}" /nologo /O3 /D DENEB_IMAGE_ADJUST_EXACT /T ps_5_0 /E PSMain /Vn g_PSImageAdjustExact /Fh "${SHADER_OUT}/image_adjexact_ps.h" "${SHADER_SRC}"
    COMMAND "${FXC}" /nologo /O3 /D DENEB_IMAGE_RAW /T ps_5_0 /E PSMain /Vn g_PSImageRaw /Fh "${SHADER_OUT}/image_raw_ps.h" "${SHADER_SRC}"
    COMMAND "${FXC}" /nologo /O3 /D DENEB_IMAGE_RAW /D DENEB_IMAGE_ADJUST_FREE /T ps_5_0 /E PSMain /Vn g_PSImageRawAdjustFree /Fh "${SHADER_OUT}/image_raw_adjfree_ps.h" "${SHADER_SRC}"
    COMMAND "${FXC}" /nologo /O3 /D DENEB_IMAGE_RAW /D DENEB_IMAGE_ADJUST_EXACT /T ps_5_0 /E PSMain /Vn g_PSImageRawAdjustExact /Fh "${SHADER_OUT}/image_raw_adjexact_ps.h" "${SHADER_SRC}"
    COMMAND "${FXC}" /nologo /O3 /T vs_5_0 /E VSFull /Vn g_VSFull /Fh "${SHADER_OUT}/down_vs.h" "${SHADER_SRC}"
    COMMAND "${FXC}" /nologo /O3 /T ps_5_0 /E PSDown /Vn g_PSDown /Fh "${SHADER_OUT}/down_ps.h" "${SHADER_SRC}"
    COMMAND "${FXC}" /nologo /O3 /D DENEB_IMAGE_RAW /T ps_5_0 /E PSDownRaw /Vn g_PSDownRaw /Fh "${SHADER_OUT}/down_raw_ps.h" "${SHADER_SRC}"
    COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSAdjust /Vn g_CSAdjust /Fh "${SHADER_OUT}/adjust_cs.h" "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/adjust_cs.hlsl"
    COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSHist /Vn g_CSHist /Fh "${SHADER_OUT}/hist_cs.h" "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/hist_cs.hlsl"
    COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSCount /Vn g_CSStatsCount /Fh "${SHADER_OUT}/stats_count_cs.h" "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/stats_cs.hlsl"
    COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSSum /Vn g_CSStatsSum /Fh "${SHADER_OUT}/stats_sum_cs.h" "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/stats_cs.hlsl"
    DEPENDS "${SHADER_SRC}" ${SHADER_INCLUDES}
    COMMENT "Compiling HLSL shaders"
    VERBATIM)
# The image shader's three again for shaded relief and the terrain map (relief.hlsl), of the pictures drawn with either
# alone: made when one is first switched on, so no other frame, the first one least of all, has their code.
set(RELIEF_SHADER_HEADERS "${SHADER_OUT}/image_relief_ps.h" "${SHADER_OUT}/image_relief_adjfree_ps.h" "${SHADER_OUT}/image_relief_adjexact_ps.h")
add_custom_command(
    OUTPUT ${RELIEF_SHADER_HEADERS}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${SHADER_OUT}"
    COMMAND "${FXC}" /nologo /O3 /D DENEB_IMAGE_RELIEF /T ps_5_0 /E PSMain /Vn g_PSImageRelief /Fh "${SHADER_OUT}/image_relief_ps.h" "${SHADER_SRC}"
    COMMAND "${FXC}" /nologo /O3 /D DENEB_IMAGE_RELIEF /D DENEB_IMAGE_ADJUST_FREE /T ps_5_0 /E PSMain /Vn g_PSImageReliefAdjustFree /Fh "${SHADER_OUT}/image_relief_adjfree_ps.h" "${SHADER_SRC}"
    COMMAND "${FXC}" /nologo /O3 /D DENEB_IMAGE_RELIEF /D DENEB_IMAGE_ADJUST_EXACT /T ps_5_0 /E PSMain /Vn g_PSImageReliefAdjustExact /Fh "${SHADER_OUT}/image_relief_adjexact_ps.h" "${SHADER_SRC}"
    DEPENDS "${SHADER_SRC}" ${SHADER_INCLUDES} "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/relief.hlsl" "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/terrain_table.inc"
    COMMENT "Compiling HLSL shaders (relief)"
    VERBATIM)
# The X-Trans develop's compute passes (codec/xtrans_gpu.cpp), one header each, for the core: the CLI develops with
# them too.
set(XTRANS_SHADER_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/xtrans_cs.hlsl")
set(XTRANS_SHADER_HEADERS)
set(XTRANS_SHADER_COMMANDS)
foreach(pass Scale Green Solitary RedBlue GreenBlock Derive Homogeneity Final)
    string(TOLOWER "${pass}" lower)
    list(APPEND XTRANS_SHADER_HEADERS "${SHADER_OUT}/xtrans_${lower}_cs.h")
    list(APPEND XTRANS_SHADER_COMMANDS COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CS${pass} /Vn g_CS${pass}
        /Fh "${SHADER_OUT}/xtrans_${lower}_cs.h" "${XTRANS_SHADER_SRC}")
endforeach()
add_custom_command(
    OUTPUT ${XTRANS_SHADER_HEADERS}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${SHADER_OUT}"
    ${XTRANS_SHADER_COMMANDS}
    DEPENDS "${XTRANS_SHADER_SRC}"
    COMMENT "Compiling the X-Trans compute shaders"
    VERBATIM)
# The lens distortion correction's compute passes (codec/lens_gpu.cpp), on the same device.
set(LENS_SHADER_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/lens_cs.hlsl")
set(LENS_SHADER_HEADERS)
set(LENS_SHADER_COMMANDS)
foreach(pass Demosaic Remosaic WarpRgb WarpRing)
    string(TOLOWER "${pass}" lower)
    list(APPEND LENS_SHADER_HEADERS "${SHADER_OUT}/lens_${lower}_cs.h")
    list(APPEND LENS_SHADER_COMMANDS COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CS${pass} /Vn g_CSLens${pass}
        /Fh "${SHADER_OUT}/lens_${lower}_cs.h" "${LENS_SHADER_SRC}")
endforeach()
add_custom_command(
    OUTPUT ${LENS_SHADER_HEADERS}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${SHADER_OUT}"
    ${LENS_SHADER_COMMANDS}
    DEPENDS "${LENS_SHADER_SRC}" "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/raw_demosaic.inc"
    COMMENT "Compiling the lens correction compute shaders"
    VERBATIM)

# The layers of the upscaling networks (upscale/upscaler.cpp, in DenebUpscale.dll), each at its size: LAYER, NI float4s in, KK taps, NO float4s
# out. A command a header: they compile side by side (the largest take 10 s). One header a network takes them together.
set(UPSCALE_SHADER_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/upscale_cs.hlsl")
set(UPSCALE_SHADER_HEADERS)
# net: float4s of the trunk, of the detail branch, enlarged 2 and 4 times (upscale/net.h)
foreach(net "Fast 32 8 4 2" "Detailed 48 16 8 4")
    separate_arguments(net)
    list(GET net 0 net_name)
    list(GET net 1 trunk)
    list(GET net 2 detail)
    list(GET net 3 up2)
    list(GET net 4 up4)
    string(TOLOWER ${net_name} net_lower)
    set(all "")
    foreach(layer "Head 0 1 9 8" "Half 1 ${detail} 4 8" "Dw 2 1 1 4" "Gate 3 ${trunk} 1 4" "Add 4 ${trunk} 1 8" "Local 5 ${trunk} 9 2"
            "ToFull 6 ${trunk} 1 4" "RepA 5 ${detail} 9 4" "RepB 4 ${detail} 9 4" "Up1 7 ${detail} 9 4" "Up2 7 ${up2} 9 4" "Tail 8 ${up4} 9 1")
        separate_arguments(layer)
        list(GET layer 0 name)
        list(GET layer 1 kind)
        list(GET layer 2 ni)
        list(GET layer 3 kk)
        list(GET layer 4 no)
        string(TOLOWER ${name} lower)
        set(header "${SHADER_OUT}/upscale_${net_lower}_${lower}_cs.h")
        list(APPEND UPSCALE_SHADER_HEADERS "${header}")
        string(APPEND all "#include \"upscale_${net_lower}_${lower}_cs.h\"\n")
        add_custom_command(
            OUTPUT "${header}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${SHADER_OUT}"
            COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSMain /D LAYER=${kind} /D NI=${ni} /D KK=${kk} /D NO=${no} /Vn g_CSUpscale${net_name}${name}
                /Fh "${header}" "${UPSCALE_SHADER_SRC}"
            DEPENDS "${UPSCALE_SHADER_SRC}"
            COMMENT "Compiling the upscaling shader ${net_name} ${name}"
            VERBATIM)
    endforeach()
    file(CONFIGURE OUTPUT "${SHADER_OUT}/upscale_${net_lower}_cs.h" CONTENT "${all}")
endforeach()

# The same networks for an NVIDIA GPU's matrix units (upscale/cuda.cpp), when there is a CUDA Toolkit that knows them all:
# machine code for Turing, Ampere, Ada and Blackwell, and PTX, which the driver compiles for others. Linked with nothing but
# the CUDA runtime, and loaded when it is first used.
set(DENEB_WITH_CUDA_UPSCALE OFF)
set(UPSCALE_CUDA_HEADER)
find_program(DENEB_BIN2C bin2c HINTS "${CUDAToolkit_BIN_DIR}" NO_DEFAULT_PATH)
if(CUDAToolkit_FOUND AND CUDAToolkit_NVCC_EXECUTABLE AND DENEB_BIN2C AND TARGET CUDA::cudart_static AND NOT CUDAToolkit_VERSION VERSION_LESS 12.8)
    set(DENEB_WITH_CUDA_UPSCALE ON)
    message(STATUS "Deneb: upscaling with CUDA enabled (${CUDAToolkit_VERSION})")
    set(UPSCALE_CUDA_HEADER "${SHADER_OUT}/upscale_cuda.h")
    cmake_path(NATIVE_PATH CMAKE_CXX_COMPILER DENEB_NVCC_HOST)
    add_custom_command(
        OUTPUT "${UPSCALE_CUDA_HEADER}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${SHADER_OUT}"
        COMMAND "${CUDAToolkit_NVCC_EXECUTABLE}" -ccbin "${DENEB_NVCC_HOST}" -Xcompiler /utf-8 -fatbin -O3 -std=c++17 -compress-mode=size
            -gencode arch=compute_75,code=[compute_75,sm_75] -gencode arch=compute_86,code=sm_86 -gencode arch=compute_89,code=sm_89
            -gencode arch=compute_120,code=sm_120 -o "${SHADER_OUT}/upscale_cuda.fatbin" "${CMAKE_CURRENT_SOURCE_DIR}/src/upscale/kernels.cu"
        COMMAND ${CMAKE_COMMAND} "-DBIN2C=${DENEB_BIN2C}" -DNAME=g_upscaleCuda "-DIN=${SHADER_OUT}/upscale_cuda.fatbin" "-DOUT=${UPSCALE_CUDA_HEADER}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/bin2c.cmake"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/upscale/kernels.cu" "${CMAKE_CURRENT_SOURCE_DIR}/src/upscale/cuda_args.h"
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/bin2c.cmake"
        COMMENT "Compiling the upscaling kernels (CUDA)"
        VERBATIM)
else()
    message(STATUS "Deneb: no CUDA Toolkit from 12.8 on - upscaling with Direct3D only")
endif()

# The iGPU JPEG engine's YUY2 made into pixels (codec/igpu.cpp).
set(YUY2_SHADER_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/yuy2_cs.hlsl")
set(YUY2_SHADER_HEADERS "${SHADER_OUT}/yuy2_rgba_cs.h" "${SHADER_OUT}/yuy2_gray_cs.h")
add_custom_command(
    OUTPUT ${YUY2_SHADER_HEADERS}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${SHADER_OUT}"
    COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSRgba /Vn g_CSYuy2Rgba /Fh "${SHADER_OUT}/yuy2_rgba_cs.h" "${YUY2_SHADER_SRC}"
    COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSGray /Vn g_CSYuy2Gray /Fh "${SHADER_OUT}/yuy2_gray_cs.h" "${YUY2_SHADER_SRC}"
    DEPENDS "${YUY2_SHADER_SRC}"
    COMMENT "Compiling the iGPU JPEG compute shaders"
    VERBATIM)

# AVIF's AV1 picture, decoded by the iGPU's video block, made into pixels (codec/avifgpu.cpp).
set(NV12_SHADER_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/nv12_cs.hlsl")
set(NV12_SHADER_HEADERS "${SHADER_OUT}/nv12_rgba_cs.h")
add_custom_command(
    OUTPUT ${NV12_SHADER_HEADERS}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${SHADER_OUT}"
    COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSRgba /Vn g_CSNv12Rgba /Fh "${SHADER_OUT}/nv12_rgba_cs.h" "${NV12_SHADER_SRC}"
    DEPENDS "${NV12_SHADER_SRC}"
    COMMENT "Compiling the iGPU AVIF compute shader"
    VERBATIM)

# HEIC's HEVC pictures, decoded by the iGPU's video block, put together and made into pixels (codec/heifgpu.cpp).
set(HEIC_SHADER_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/heic_cs.hlsl")
set(HEIC_SHADER_HEADERS "${SHADER_OUT}/heic_paste_cs.h" "${SHADER_OUT}/heic_rgba_cs.h")
add_custom_command(
    OUTPUT ${HEIC_SHADER_HEADERS}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${SHADER_OUT}"
    COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSPaste /D HEIC_PASTE /Vn g_CSHeicPaste /Fh "${SHADER_OUT}/heic_paste_cs.h" "${HEIC_SHADER_SRC}"
    COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSRgba /Vn g_CSHeicRgba /Fh "${SHADER_OUT}/heic_rgba_cs.h" "${HEIC_SHADER_SRC}"
    DEPENDS "${HEIC_SHADER_SRC}"
    COMMENT "Compiling the iGPU HEIC compute shaders"
    VERBATIM)

# JPEG XL's last steps on the iGPU (codec/jxlgpu.cpp): a recompressed JPEG's IDCT and colour, a lossy image's XYB.
set(JXLGPU_SHADER_HEADERS "${SHADER_OUT}/jxl_idct_cs.h" "${SHADER_OUT}/jxl_fused_cs.h" "${SHADER_OUT}/jxl_xyb_cs.h")
add_custom_command(
    OUTPUT ${JXLGPU_SHADER_HEADERS}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${SHADER_OUT}"
    COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSIdct /Vn g_CSJxlIdct /Fh "${SHADER_OUT}/jxl_idct_cs.h" "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/jxl_jpeg_cs.hlsl"
    COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSFused /Vn g_CSJxlFused /Fh "${SHADER_OUT}/jxl_fused_cs.h" "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/jxl_jpeg_cs.hlsl"
    COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSXyb /Vn g_CSJxlXyb /Fh "${SHADER_OUT}/jxl_xyb_cs.h" "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/jxl_xyb_cs.hlsl"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/jxl_jpeg_cs.hlsl" "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/jxl_xyb_cs.hlsl"
    COMMENT "Compiling the JPEG XL iGPU compute shaders"
    VERBATIM)

# JPEG XL saved with the graphics card (codec/jxlencgpu.cpp): what each block transform costs, a shader for each size
# (width, height, places a group, colour channels at once), one for the three small transforms.
set(JXLACS_SHADER_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/jxl_acs_cs.hlsl")
set(JXLACS_SHADER_HEADERS "${SHADER_OUT}/jxl_small_cs.h")
add_custom_command(
    OUTPUT "${SHADER_OUT}/jxl_small_cs.h"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${SHADER_OUT}"
    COMMAND "${FXC}" /nologo /O3 /D SMALL /T cs_5_0 /E CSSmall /Vn g_CSJxlSmall /Fh "${SHADER_OUT}/jxl_small_cs.h" "${JXLACS_SHADER_SRC}"
    DEPENDS "${JXLACS_SHADER_SRC}"
    COMMENT "Compiling the JPEG XL encoder's compute shaders"
    VERBATIM)
foreach(size "8;8;8;3" "8;16;4;3" "16;8;4;3" "16;16;4;3" "16;32;2;3" "32;16;2;3" "32;32;1;3" "32;64;1;3" "64;32;1;3" "64;64;1;1")
    list(GET size 0 w)
    list(GET size 1 h)
    list(GET size 2 rep)
    list(GET size 3 channels)
    list(APPEND JXLACS_SHADER_HEADERS "${SHADER_OUT}/jxl_dct${w}x${h}_cs.h")
    add_custom_command(  # (one each: the largest takes half a minute)
        OUTPUT "${SHADER_OUT}/jxl_dct${w}x${h}_cs.h"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${SHADER_OUT}"
        COMMAND "${FXC}" /nologo /O3 /D W=${w} /D H=${h} /D REP=${rep} /D CHANNELS=${channels} /T cs_5_0 /E CSDct /Vn g_CSJxlDct${w}x${h}
            /Fh "${SHADER_OUT}/jxl_dct${w}x${h}_cs.h" "${JXLACS_SHADER_SRC}"
        DEPENDS "${JXLACS_SHADER_SRC}"
        COMMENT "Compiling the JPEG XL encoder's compute shader for ${w} x ${h}"
        VERBATIM)
endforeach()

# HTJ2K's wavelet and colour transform on the iGPU (codec/j2kgpu.cpp): a level below the last for each band and LL
# sample size, the last level for 1 or 3 components and each band sample size.
set(J2KGPU_SHADER_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/j2k_idwt_cs.hlsl")
set(J2KGPU_SHADER_HEADERS "${SHADER_OUT}/j2k_level44_cs.h" "${SHADER_OUT}/j2k_level24_cs.h" "${SHADER_OUT}/j2k_level22_cs.h"
    "${SHADER_OUT}/j2k_top144_cs.h" "${SHADER_OUT}/j2k_top124_cs.h" "${SHADER_OUT}/j2k_top344_cs.h" "${SHADER_OUT}/j2k_top324_cs.h")
add_custom_command(
    OUTPUT ${J2KGPU_SHADER_HEADERS}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${SHADER_OUT}"
    COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSLevel /D BANDB=4 /D LLB=4 /Vn g_CSJ2kLevel44 /Fh "${SHADER_OUT}/j2k_level44_cs.h" "${J2KGPU_SHADER_SRC}"
    COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSLevel /D BANDB=2 /D LLB=4 /Vn g_CSJ2kLevel24 /Fh "${SHADER_OUT}/j2k_level24_cs.h" "${J2KGPU_SHADER_SRC}"
    COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSLevel /D BANDB=2 /D LLB=2 /Vn g_CSJ2kLevel22 /Fh "${SHADER_OUT}/j2k_level22_cs.h" "${J2KGPU_SHADER_SRC}"
    COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSTop /D J2K_TOP /D NC=1 /D BANDB=4 /D LLB=4 /Vn g_CSJ2kTop144 /Fh "${SHADER_OUT}/j2k_top144_cs.h" "${J2KGPU_SHADER_SRC}"
    COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSTop /D J2K_TOP /D NC=1 /D BANDB=2 /D LLB=4 /Vn g_CSJ2kTop124 /Fh "${SHADER_OUT}/j2k_top124_cs.h" "${J2KGPU_SHADER_SRC}"
    COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSTop /D J2K_TOP /D NC=3 /D BANDB=4 /D LLB=4 /Vn g_CSJ2kTop344 /Fh "${SHADER_OUT}/j2k_top344_cs.h" "${J2KGPU_SHADER_SRC}"
    COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSTop /D J2K_TOP /D NC=3 /D BANDB=2 /D LLB=4 /Vn g_CSJ2kTop324 /Fh "${SHADER_OUT}/j2k_top324_cs.h" "${J2KGPU_SHADER_SRC}"
    DEPENDS "${J2KGPU_SHADER_SRC}"
    COMMENT "Compiling the HTJ2K iGPU compute shaders"
    VERBATIM)

# OpenEXR's halves to RGBA floats on the iGPU (codec/exrgpu.cpp).
set(EXRGPU_SHADER_HEADERS "${SHADER_OUT}/exr_half_cs.h")
add_custom_command(
    OUTPUT ${EXRGPU_SHADER_HEADERS}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${SHADER_OUT}"
    COMMAND "${FXC}" /nologo /O3 /T cs_5_0 /E CSExrHalf /Vn g_CSExrHalf /Fh "${SHADER_OUT}/exr_half_cs.h" "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/exr_half_cs.hlsl"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/exr_half_cs.hlsl"
    COMMENT "Compiling the OpenEXR iGPU compute shader"
    VERBATIM)

# ---------------------------------------------------------------- core (codecs, shared by the viewer and the CLI)
add_library(deneb_core STATIC
    src/util.cpp
    src/image.cpp
    src/tilefetch.cpp
    src/color.cpp
    src/colorprofile.cpp
    src/cmyk.cpp
    src/adjust.cpp
    src/measure.cpp
    src/light.cpp
    src/geo.cpp
    src/stretch.cpp
    src/dirlist.cpp
    src/codec/codec.cpp
    src/codec/archive.cpp
    src/codec/comic.cpp
    src/codec/decompress.cpp
    src/codec/jpeg2000.cpp
    src/codec/j2ktiles.cpp
    src/codec/nvj2k.cpp
    src/codec/nvjpg.cpp
    src/codec/igpu.cpp
    ${YUY2_SHADER_HEADERS}
    src/codec/gpuload.cpp
    src/codec/jpeg.cpp
    src/codec/jpegtune.cpp
    src/codec/jpegcrop.cpp
    src/codec/jpegtiles.cpp
    src/codec/orient.cpp
    src/codec/png.cpp
    src/codec/tiff.cpp
    src/codec/bandmath.cpp
    src/codec/tiffdir.cpp
    src/codec/tifftiles.cpp
    src/codec/jxl.cpp
    src/codec/jxlgpu.cpp
    src/codec/jxlencgpu.cpp
    ${JXLGPU_SHADER_HEADERS}
    ${JXLACS_SHADER_HEADERS}
    src/codec/j2kgpu.cpp
    ${J2KGPU_SHADER_HEADERS}
    src/codec/exrgpu.cpp
    ${EXRGPU_SHADER_HEADERS}
    src/codec/avif.cpp
    src/codec/yuv420.cpp
    src/codec/avifgpu.cpp
    ${NV12_SHADER_HEADERS}
    src/codec/heifgpu.cpp
    ${HEIC_SHADER_HEADERS}
    src/codec/heif.cpp
    src/codec/raw.cpp
    src/codec/xtrans_gpu.cpp
    ${XTRANS_SHADER_HEADERS}
    src/codec/lens.cpp
    src/codec/rawcolor.cpp
    src/codec/lens_gpu.cpp
    ${LENS_SHADER_HEADERS}
    src/codec/webp.cpp
    src/codec/exr.cpp
    src/codec/bayer.cpp
    src/codec/fits.cpp
    src/codec/dicom.cpp
    src/codec/misc.cpp
    src/codec/psd.cpp
    src/codec/dds.cpp
    src/codec/stb.cpp
    src/codec/svg.cpp
    src/codec/gif.cpp
    src/codec/apng.cpp
    src/codec/anim.cpp
    src/codec/wic.cpp
    src/codec/encode.cpp
    src/codec/meta.cpp
    src/codec/gainmap.cpp
    src/codec/exif.cpp
    src/codec/georef.cpp
    src/xmp.cpp
    src/thumbnail.cpp
    src/thumb/thumbreg.cpp
)
target_include_directories(deneb_core PUBLIC src ${Stb_INCLUDE_DIR})
target_include_directories(deneb_core PRIVATE "${SHADER_OUT}")
target_compile_definitions(deneb_core PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
    DENEB_VERSION="${PROJECT_VERSION}")
target_compile_options(deneb_core PUBLIC /W3 /utf-8 /EHsc /MP /permissive- /Zc:__cplusplus ${DENEB_ARCH_OPTION} /Zi /O2 /Ob3 /GL)
target_link_libraries(deneb_core PUBLIC
    openjph
    openjp2
    deneb_jxl
    avif
    yuv
    heif
    libraw::raw_r
    WebP::webp WebP::webpdemux WebP::libwebpmux
    libjpeg-turbo::turbojpeg-static
    $<IF:$<TARGET_EXISTS:spng::spng_static>,spng::spng_static,spng::spng>
    TIFF::TIFF
    charls
    unofficial::tinyexr::tinyexr
    lunasvg::lunasvg
    $<IF:$<TARGET_EXISTS:pugixml::static>,pugixml::static,pugixml::pugixml>
    $<IF:$<TARGET_EXISTS:libdeflate::libdeflate_static>,libdeflate::libdeflate_static,libdeflate::libdeflate_shared>
    $<IF:$<TARGET_EXISTS:zstd::libzstd_static>,zstd::libzstd_static,zstd::libzstd_shared>
    ZLIB::ZLIB
    LibLZMA::LibLZMA
    lcms2::lcms2
    Microsoft::DirectXTex
    windowscodecs shlwapi shell32 ole32 uuid bcrypt delayimp user32 gdi32
)
if(DENEB_WITH_NVJPEG2K)
    target_compile_definitions(deneb_core PUBLIC DENEB_WITH_NVJPEG2K)
    target_include_directories(deneb_core PUBLIC "${NVJPEG2K_INCLUDE_DIR}")
    target_link_libraries(deneb_core PUBLIC "${NVJPEG2K_LIBRARY}" CUDA::cudart_static)
endif()
if(DENEB_WITH_NVJPEG)
    target_compile_definitions(deneb_core PUBLIC DENEB_WITH_NVJPEG)
    target_link_libraries(deneb_core PUBLIC CUDA::nvjpeg)
endif()

# LibRaw is built with OpenMP (vcpkg.json): Visual C++'s OpenMP runtime goes beside raw_r.dll.
get_filename_component(DENEB_MSVC_BIN "${CMAKE_CXX_COMPILER}" DIRECTORY)  # VC/Tools/MSVC/<version>/bin/Hostx64/x64
# The compiler's own (VCToolsRedistDir), else the newest there: older toolsets installed beside it have theirs in the same
# folder, and a glob sorts by name, the oldest first. Looked for again each time, so no build folder keeps an old one.
file(GLOB DENEB_VCOMP_DIRS "${DENEB_MSVC_BIN}/../../../../../../Redist/MSVC/*/${DENEB_ARCH}/Microsoft.VC*.OpenMP")
list(SORT DENEB_VCOMP_DIRS COMPARE NATURAL ORDER DESCENDING)
if(DEFINED ENV{VCToolsRedistDir})
    file(TO_CMAKE_PATH "$ENV{VCToolsRedistDir}/${DENEB_ARCH}" DENEB_REDIST)
    file(GLOB DENEB_VCOMP_OWN "${DENEB_REDIST}/Microsoft.VC*.OpenMP")
    list(PREPEND DENEB_VCOMP_DIRS ${DENEB_VCOMP_OWN})
endif()
unset(DENEB_VCOMP_DLL CACHE)
find_file(DENEB_VCOMP_DLL vcomp140.dll PATHS ${DENEB_VCOMP_DIRS} NO_DEFAULT_PATH REQUIRED)

# Runtime DLLs next to the executables: libheif/libde265 (LGPL, delay-loaded), LibRaw (LGPL/CDDL, delay-loaded) and
# its OpenMP runtime, nvJPEG2000 (delay-loaded).
function(deneb_runtime target)
    target_link_options(${target} PRIVATE /DEBUG:FULL /OPT:REF /OPT:ICF /LTCG /MANIFEST:NO "/DELAYLOAD:heif.dll" "/DELAYLOAD:raw_r.dll")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin/heif.dll" "$<TARGET_FILE_DIR:${target}>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin/libde265.dll" "$<TARGET_FILE_DIR:${target}>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin/raw_r.dll" "$<TARGET_FILE_DIR:${target}>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${DENEB_VCOMP_DLL}" "$<TARGET_FILE_DIR:${target}>"
        VERBATIM)
    if(DENEB_WITH_NVJPEG2K)
        target_link_options(${target} PRIVATE "/DELAYLOAD:nvjpeg2k_0.dll")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${DENEB_NVJPEG2K_ROOT}/bin/nvjpeg2k_0.dll" "$<TARGET_FILE_DIR:${target}>"
            VERBATIM)
    endif()
    if(DENEB_WITH_NVJPEG)
        target_link_options(${target} PRIVATE "/DELAYLOAD:${DENEB_NVJPEG_DLL_NAME}")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${DENEB_NVJPEG_DLL}" "$<TARGET_FILE_DIR:${target}>"
            VERBATIM)
    endif()
endfunction()

# ---------------------------------------------------------------- CPU check: the entry point of Deneb.exe and DenebThumb.dll
# deneb_core is compiled for AVX2 (above), and so is every source linked with it. src/cpucheck.cpp is not: it runs
# first, before the C runtime starts (/ENTRY), and on a CPU without AVX2 says so (Deneb.exe) or refuses to load
# (DenebThumb.dll) instead of an illegal instruction exception. No /GS either (the cookie is set up later), no /GL.
# (cl warns D9025 that /arch:SSE2 overrides /arch:AVX2: the source's options come after the target's.)
# Not on ARM64: every such CPU has the NEON its code is compiled for, and the C runtime's own entry points are used.
if(NOT DENEB_ARM64)
    set(DENEB_CPUCHECK src/cpucheck.cpp)
    set_source_files_properties(src/cpucheck.cpp PROPERTIES COMPILE_OPTIONS "/arch:SSE2;/GS-;/GL-")
endif()

# ---------------------------------------------------------------- viewer
add_executable(Deneb WIN32
    ${DENEB_CPUCHECK}
    src/main.cpp
    src/app.cpp
    src/renderer.cpp
    src/adjustgpu.cpp
    src/hud.cpp
    src/hudhelp.cpp
    src/loader.cpp
    src/player.cpp
    src/clipboard.cpp
    src/colormap.cpp
    src/relief.cpp
    src/shell.cpp
    src/gdiview.cpp
    src/settings.cpp
    src/keymap.cpp
    src/browsethumbs.cpp
    src/browse.cpp
    src/pagerow.cpp
    src/slider.cpp
    src/navigator.cpp
    src/strip.cpp
    src/titlebar.cpp
    src/classic.cpp
    src/presets.cpp
    src/controller.cpp
    src/upscaleview.cpp
    src/upscaleimage.cpp
    res/deneb.rc
    ${SHADER_HEADERS}
    ${RELIEF_SHADER_HEADERS}
)
target_include_directories(Deneb PRIVATE "${SHADER_OUT}")
target_link_libraries(Deneb PRIVATE deneb_core d3d11 dxgi d2d1 dwrite dwmapi comdlg32 comctl32 hid)
deneb_runtime(Deneb)
if(DENEB_CPUCHECK)
    target_link_options(Deneb PRIVATE /ENTRY:DenebEntry)  # src/cpucheck.cpp, then wWinMainCRTStartup
endif()
# Start-up: only kernel32/user32/gdi32 load before wWinMain; the rest maps when first used
# (d3d11/dxgi on the device thread, shell32/ole32 for dialogs and drag & drop, comctl32 for the delete question, ...).
foreach(dll d3d11 dxgi d2d1 dwrite dwmapi comdlg32 comctl32 shell32 ole32 oleaut32 windowscodecs shlwapi hid)
    target_link_options(Deneb PRIVATE "/DELAYLOAD:${dll}.dll")
endforeach()

# ---------------------------------------------------------------- upscaling: DenebUpscale.dll
# All there is to upscaling but its place on screen (src/upscaleview.cpp) and in a file (src/upscaleimage.cpp): Deneb.exe is not linked with it and does not name
# it in its imports, but loads it itself when a view is first upscaled (src/upscale/api.h), so that it has no part in the
# start. It is a part the user chooses in the setup: without the DLL Deneb runs as ever and shows nothing of upscaling.
add_library(DenebUpscale SHARED src/upscale/engine.cpp src/upscale/upscaler.cpp src/upscale/cuda.cpp src/upscale/net.cpp src/util.cpp res/upscale.rc
    ${UPSCALE_SHADER_HEADERS} ${UPSCALE_CUDA_HEADER})
target_include_directories(DenebUpscale PRIVATE src "${SHADER_OUT}")
target_compile_definitions(DenebUpscale PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
target_compile_options(DenebUpscale PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W3 /utf-8 /EHsc /permissive- /Zc:__cplusplus ${DENEB_ARCH_OPTION} /O2 /GL /Zi>)
target_link_libraries(DenebUpscale PRIVATE d3d11 dxgi)
if(DENEB_WITH_CUDA_UPSCALE)
    target_compile_definitions(DenebUpscale PRIVATE DENEB_WITH_CUDA_UPSCALE)
    target_link_libraries(DenebUpscale PRIVATE CUDA::cudart_static)
endif()
target_link_options(DenebUpscale PRIVATE /DEBUG:FULL /OPT:REF /OPT:ICF /LTCG /MANIFEST:NO)
set_source_files_properties(res/upscale.rc PROPERTIES OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/res/upscale_fast.bin;${CMAKE_CURRENT_SOURCE_DIR}/res/upscale_detailed.bin")
add_dependencies(Deneb DenebUpscale)  # (beside it, though it is not linked)

# ---------------------------------------------------------------- settings: deneb_config.exe
# Deneb.ini and deneb_keys.ini in a window of pages (Direct2D), beside Deneb.exe (its menu's Settings ... starts it).
# Not linked with deneb_core (every codec): only the files that read and write the settings as Deneb does are compiled in,
# the game controllers' reader for their axes shown live, and the file associations (File types) with the thumbnails'
# refresh that follows them.
add_executable(deneb_config WIN32 src/config/config.cpp src/settings.cpp src/keymap.cpp src/util.cpp src/controller.cpp
    src/shell.cpp src/thumb/thumbreg.cpp res/config.rc)
target_include_directories(deneb_config PRIVATE src res)
target_compile_definitions(deneb_config PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
    DENEB_VERSION="${PROJECT_VERSION}")
set_source_files_properties(res/config.rc res/thumb.rc res/upscale.rc installer/uninstall.rc PROPERTIES COMPILE_DEFINITIONS
    "DENEB_VERSION_RC=${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0;DENEB_VERSION_STR=\"${PROJECT_VERSION}\"")
target_compile_options(deneb_config PRIVATE /W3 /utf-8 /EHsc /permissive- /Zc:__cplusplus /O1 /Zi)
target_link_libraries(deneb_config PRIVATE comctl32 comdlg32 imm32 user32 gdi32 shell32 shlwapi ole32 d2d1 dwrite dwmapi hid)
# Control Flow Guard and shadow stacks, as the setup and Uninstall.exe have them: without them Defender's cloud stopped that of
# 1.8.3 as a trojan (docs/dev/release.md). Without /GL and /LTCG, as those two are too: it stopped that of 1.8.4 again.
target_compile_options(deneb_config PRIVATE /guard:cf)
target_link_options(deneb_config PRIVATE /DEBUG:FULL /OPT:REF /OPT:ICF /MANIFEST:NO /guard:cf ${DENEB_SHADOW_STACK})

# ---------------------------------------------------------------- Explorer thumbnail provider (COM in-proc server)
add_library(DenebThumb SHARED ${DENEB_CPUCHECK} src/thumb/thumbdll.cpp src/thumb/badge.cpp src/thumb/thumbdll.def res/thumb.rc)
target_link_libraries(DenebThumb PRIVATE deneb_core ole32 shell32 gdi32)
deneb_runtime(DenebThumb)
target_compile_definitions(DenebThumb PRIVATE DENEB_CPUCHECK_DLL)
if(DENEB_CPUCHECK)
    target_link_options(DenebThumb PRIVATE /ENTRY:DenebDllEntry)  # src/cpucheck.cpp, then _DllMainCRTStartup
endif()

# ---------------------------------------------------------------- command line (tests, benchmarks)
# The GPU side of brightness / contrast (renderer.cpp, adjustgpu.cpp) is tested here too: `deneb-cli adjust`.
add_executable(deneb-cli src/cli.cpp src/gpucaps.cpp src/gdiview.cpp src/renderer.cpp src/adjustgpu.cpp src/colormap.cpp src/relief.cpp src/thumb/badge.cpp ${SHADER_HEADERS}
    ${RELIEF_SHADER_HEADERS})
target_include_directories(deneb-cli PRIVATE "${SHADER_OUT}")
target_link_libraries(deneb-cli PRIVATE deneb_core ole32 shell32 gdi32 d3d11 dxgi)
target_link_options(deneb-cli PRIVATE /MANIFEST:NO)
deneb_runtime(deneb-cli)

# ---------------------------------------------------------------- the SIMD code on x64 against ARM64 (tools/simdtest/README.md)
# Built when named: ops prints a hash for each intrinsic src/avx2neon.h has, kernels writes the pixels src/'s kernels make.
add_executable(deneb-simdops EXCLUDE_FROM_ALL tools/simdtest/ops.cpp)
target_compile_options(deneb-simdops PRIVATE /utf-8 /EHsc ${DENEB_ARCH_OPTION} /O2)
add_executable(deneb-simdtest EXCLUDE_FROM_ALL tools/simdtest/kernels.cpp src/gdiview.cpp src/clipboard.cpp src/colormap.cpp src/relief.cpp src/upscale/net.cpp)
target_include_directories(deneb-simdtest PRIVATE "${SHADER_OUT}")
target_link_libraries(deneb-simdtest PRIVATE deneb_core ole32 shell32 gdi32 user32)
target_link_options(deneb-simdtest PRIVATE /MANIFEST:NO)
deneb_runtime(deneb-simdtest)

# ---------------------------------------------------------------- nvJPEG2000 encoder tool (Luciora-identical .jph test files)
if(DENEB_WITH_NVJPEG2K)
    add_executable(deneb-mkjph tools/mkjph.cpp)
    target_link_libraries(deneb-mkjph PRIVATE deneb_core)
    target_link_options(deneb-mkjph PRIVATE /MANIFEST:NO)
    deneb_runtime(deneb-mkjph)
endif()

# ---------------------------------------------------------------- installer: DenebSetup-<version>.exe
# A small per-user setup stub + a zstd payload deneb-pack adds as its resource (no external installer tools needed).
add_executable(DenebSetupStub WIN32 installer/setup.cpp installer/setup.rc)
target_compile_definitions(DenebSetupStub PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(DenebSetupStub PRIVATE /W3 /utf-8 /EHsc /O1)
target_link_libraries(DenebSetupStub PRIVATE
    $<IF:$<TARGET_EXISTS:zstd::libzstd_static>,zstd::libzstd_static,zstd::libzstd_shared>
    comctl32 shell32 shlwapi ole32 advapi32 uuid rstrtmgr)
target_link_options(DenebSetupStub PRIVATE /MANIFEST:NO)

# Uninstall.exe, a program of its own among the files the setup installs (until the first 1.8.1 it was the setup's stub).
add_executable(DenebUninstall WIN32 installer/uninstall.cpp installer/uninstall.rc)
target_compile_definitions(DenebUninstall PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(DenebUninstall PRIVATE /W3 /utf-8 /EHsc /O1)
target_link_libraries(DenebUninstall PRIVATE shell32 shlwapi ole32 advapi32 uuid rstrtmgr)
target_link_options(DenebUninstall PRIVATE /MANIFEST:NO)

# Both write files and start programs: Control Flow Guard and shadow stacks, as Windows' own programs have them.
foreach(_t DenebSetupStub DenebUninstall)
    target_compile_options(${_t} PRIVATE /guard:cf)
    target_link_options(${_t} PRIVATE /guard:cf ${DENEB_SHADOW_STACK})
endforeach()

if(DENEB_ARM64)  # it runs in the build: the one build.cmd made for this PC first (installer/host)
    find_program(DENEB_HOST_PACK deneb-pack HINTS "${CMAKE_CURRENT_SOURCE_DIR}/build/host" NO_DEFAULT_PATH REQUIRED)
    add_executable(deneb-pack IMPORTED)
    set_target_properties(deneb-pack PROPERTIES IMPORTED_LOCATION "${DENEB_HOST_PACK}")
else()
    add_executable(deneb-pack installer/pack.cpp)
    target_compile_options(deneb-pack PRIVATE /utf-8 /EHsc)
    target_link_libraries(deneb-pack PRIVATE $<IF:$<TARGET_EXISTS:zstd::libzstd_static>,zstd::libzstd_static,zstd::libzstd_shared> imagehlp)
endif()

# The checksum in the header of everything that ships (an empty one is one more thing scanners count against a program).
foreach(_t Deneb DenebThumb DenebUpscale deneb_config DenebSetupStub DenebUninstall)
    target_link_options(${_t} PRIVATE /RELEASE)
endforeach()

set(DENEB_NOTICES "${CMAKE_BINARY_DIR}/THIRD_PARTY_NOTICES.txt")
# Made again when a port comes or goes (vcpkg installs at configure time, so the glob sees every copyright file).
file(GLOB DENEB_COPYRIGHTS "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/share/*/copyright")
add_custom_command(OUTPUT "${DENEB_NOTICES}"
    COMMAND ${CMAKE_COMMAND} "-DOUT=${DENEB_NOTICES}" "-DSHARE=${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/share"
            "-DNVJ2K=${DENEB_NVJPEG2K_ROOT}/LICENSE" "-DNVJPEG=$<$<BOOL:${DENEB_WITH_NVJPEG}>:${DENEB_CUDA_EULA}>"
            "-DNVJPEG_DLL=${DENEB_NVJPEG_DLL_NAME}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/notices.cmake"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/notices.cmake" "${CMAKE_CURRENT_SOURCE_DIR}/vcpkg.json" ${DENEB_COPYRIGHTS}
    VERBATIM)
set(DENEB_SETUP "${CMAKE_BINARY_DIR}/DenebSetup-${PROJECT_VERSION}.exe")
if(DENEB_ARM64)
    set(DENEB_SETUP "${CMAKE_BINARY_DIR}/DenebSetup-${PROJECT_VERSION}-arm64.exe")
endif()
set(DENEB_BIN "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin")
# What the viewer needs at run time (installer and Store package); the installer adds the READMEs.
set(DENEB_RUNTIME_FILES
    "$<TARGET_FILE:Deneb>=Deneb.exe"
    "$<TARGET_FILE:DenebThumb>=DenebThumb.dll"
    "$<TARGET_FILE:deneb_config>=deneb_config.exe"
    "${DENEB_BIN}/heif.dll=heif.dll"
    "${DENEB_BIN}/libde265.dll=libde265.dll"
    "${DENEB_BIN}/raw_r.dll=raw_r.dll"
    "${DENEB_VCOMP_DLL}=vcomp140.dll"
    "${DENEB_NOTICES}=THIRD_PARTY_NOTICES.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE=LICENSE.txt")
if(DENEB_WITH_NVJPEG2K)
    list(APPEND DENEB_RUNTIME_FILES "${DENEB_NVJPEG2K_ROOT}/bin/nvjpeg2k_0.dll=nvjpeg2k_0.dll")
endif()
if(DENEB_WITH_NVJPEG)
    list(APPEND DENEB_RUNTIME_FILES "${DENEB_NVJPEG_DLL}=${DENEB_NVJPEG_DLL_NAME}")
endif()
set(DENEB_PAYLOAD ${DENEB_RUNTIME_FILES}
    "$<TARGET_FILE:DenebUninstall>=Uninstall.exe"
    # Upscaling, installed only when the user ticks it (installer/setup.cpp). Not in the Store package, which offers no choice.
    "$<TARGET_FILE:DenebUpscale>=DenebUpscale.dll"
    "${CMAKE_CURRENT_SOURCE_DIR}/res/DenebUpscale-LICENSE.txt=DenebUpscale-LICENSE.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/README.md=README.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/README.ko.md=README.ko.md")
add_custom_command(OUTPUT "${DENEB_SETUP}"
    COMMAND deneb-pack "$<TARGET_FILE:DenebSetupStub>" "${DENEB_SETUP}" "${PROJECT_VERSION}" ${DENEB_PAYLOAD}
    DEPENDS Deneb DenebThumb DenebUpscale deneb_config DenebSetupStub DenebUninstall deneb-pack "${DENEB_NOTICES}" "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
            "${CMAKE_CURRENT_SOURCE_DIR}/README.ko.md" "${CMAKE_CURRENT_SOURCE_DIR}/res/DenebUpscale-LICENSE.txt"
            "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
    COMMENT "Packing ${DENEB_SETUP}"
    VERBATIM)
add_custom_target(installer ALL DEPENDS "${DENEB_SETUP}")

# ---------------------------------------------------------------- portable: Deneb-<version>-portable.zip (-arm64-portable)
# "build.cmd portable": what the installer installs, in a folder Deneb, without Uninstall.exe and AI upscaling.
set(DENEB_PORTABLE "${CMAKE_BINARY_DIR}/Deneb-${PROJECT_VERSION}-portable.zip")
if(DENEB_ARM64)
    set(DENEB_PORTABLE "${CMAKE_BINARY_DIR}/Deneb-${PROJECT_VERSION}-arm64-portable.zip")
endif()
set(DENEB_PORTABLE_FILES ${DENEB_PAYLOAD})
list(FILTER DENEB_PORTABLE_FILES EXCLUDE REGEX "=(Uninstall\\.exe|DenebUpscale.*)$")
add_custom_target(portable
    COMMAND ${CMAKE_COMMAND} "-DSTAGE=${CMAKE_BINARY_DIR}/portable" "-DOUT=${DENEB_PORTABLE}" "-DFILES=${DENEB_PORTABLE_FILES}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/portable.cmake"
    DEPENDS "${DENEB_SETUP}"
    COMMENT "Packing ${DENEB_PORTABLE}"
    VERBATIM)

# ---------------------------------------------------------------- Microsoft Store package: Deneb-<version>-x64.msix (-arm64)
# Not part of the default build: "build.cmd msix" or "cmake --build build\release --target msix".
# Unsigned (the Store signs it). The identity is the one Partner Center > Product identity gives the reserved
# name Deneb (Store ID 9NQHWDGNBTGL, package family Luciora.Deneb_5qaxatkbgnvby). See packaging/msix/README.md.
set(DENEB_MSIX_NAME "Luciora.Deneb" CACHE STRING "MSIX Package/Identity/Name (Partner Center > Product identity)")
set(DENEB_MSIX_PUBLISHER "CN=218A62DC-082E-4329-97EE-29DC9F313E00" CACHE STRING "MSIX Package/Identity/Publisher (Partner Center > Product identity)")
set(DENEB_MSIX_PUBLISHER_NAME "Luciora" CACHE STRING "MSIX Package/Properties/PublisherDisplayName (Partner Center)")
set(_pf86 "ProgramFiles(x86)")
file(GLOB _sdk_bins LIST_DIRECTORIES true "$ENV{${_pf86}}/Windows Kits/10/bin/10.*/x64")
list(SORT _sdk_bins COMPARE NATURAL ORDER DESCENDING)
find_program(DENEB_MAKEAPPX makeappx HINTS "$ENV{WindowsSdkVerBinPath}x64" ${_sdk_bins})
find_program(DENEB_MAKEPRI makepri HINTS "$ENV{WindowsSdkVerBinPath}x64" ${_sdk_bins})
if(DENEB_MAKEAPPX AND DENEB_MAKEPRI)
    set(DENEB_MSIX "${CMAKE_BINARY_DIR}/Deneb-${PROJECT_VERSION}-${DENEB_ARCH}.msix")
    file(GLOB DENEB_MSIX_ASSETS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/msix/Assets/*.png")
    add_custom_command(OUTPUT "${DENEB_MSIX}"
        COMMAND ${CMAKE_COMMAND} "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}" "-DLAYOUT=${CMAKE_BINARY_DIR}/msix"
                "-DOUT=${DENEB_MSIX}" "-DVERSION=${PROJECT_VERSION}" "-DARCH=${DENEB_ARCH}" "-DNAME=${DENEB_MSIX_NAME}"
                "-DPUBLISHER=${DENEB_MSIX_PUBLISHER}" "-DPUBLISHER_NAME=${DENEB_MSIX_PUBLISHER_NAME}"
                "-DMAKEAPPX=${DENEB_MAKEAPPX}" "-DMAKEPRI=${DENEB_MAKEPRI}" "-DFILES=${DENEB_RUNTIME_FILES}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/msix.cmake"
        DEPENDS Deneb DenebThumb deneb_config "${DENEB_NOTICES}" "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
                "${CMAKE_CURRENT_SOURCE_DIR}/cmake/msix.cmake"
                "${CMAKE_CURRENT_SOURCE_DIR}/packaging/msix/AppxManifest.xml.in"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/codec/extensions.h"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/thumb/thumbreg.cpp"
                ${DENEB_MSIX_ASSETS}
        COMMENT "Packing ${DENEB_MSIX}"
        VERBATIM)
    add_custom_target(msix DEPENDS "${DENEB_MSIX}")
else()
    message(STATUS "makeappx/makepri not found (Windows SDK): no msix target")
endif()

# ---------------------------------------------------------------- batch converter: Luciora frames -> lossless .jph (nvJPEG2000)
if(DENEB_WITH_NVJPEG2K)
    add_executable(deneb-tojph tools/tojph.cpp)
    target_link_libraries(deneb-tojph PRIVATE deneb_core)
    target_link_options(deneb-tojph PRIVATE /MANIFEST:NO)
    deneb_runtime(deneb-tojph)
endif()

# ---------------------------------------------------------------- SVG bench: lunasvg alone, whole and in bands, next to Direct2D
# Not part of the default build ("cmake --build build\release --target deneb-svgbench"). Test set: tools/make_svgset.py.
add_executable(deneb-svgbench EXCLUDE_FROM_ALL tools/svgbench.cpp)
target_compile_definitions(deneb-svgbench PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
target_compile_options(deneb-svgbench PRIVATE /W3 /utf-8 /EHsc ${DENEB_ARCH_OPTION} /O2 /Ob3 /GL)
target_link_libraries(deneb-svgbench PRIVATE lunasvg::lunasvg)
target_link_options(deneb-svgbench PRIVATE /OPT:REF /OPT:ICF /LTCG /MANIFEST:NO)

# ---------------------------------------------------------------- viewer benchmark harness (screen-timed open/next, tools/viewbench.py)
add_executable(deneb-viewbench tools/viewbench.cpp)
target_compile_definitions(deneb-viewbench PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(deneb-viewbench PRIVATE /W3 /utf-8 /EHsc)
target_link_libraries(deneb-viewbench PRIVATE d3d11 dxgi ole32 shell32 user32)
target_link_options(deneb-viewbench PRIVATE /MANIFEST:NO)
