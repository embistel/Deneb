# vcpkg's Windows toolchain with Visual Studio's clang-cl for x64 (component "C++ Clang Compiler for Windows"). The
# portfile takes it where that part is installed. (ARM64: triplets/arm64-clang-cl.toolchain.cmake.)
if(NOT _DENEB_X64_CLANG_CL)
    set(_DENEB_X64_CLANG_CL 1)

    file(TO_CMAKE_PATH "$ENV{VCINSTALLDIR}" _deneb_vc)
    find_program(DENEB_CLANG_CL clang-cl HINTS "${_deneb_vc}/Tools/Llvm/x64/bin" REQUIRED)
    set(CMAKE_C_COMPILER "${DENEB_CLANG_CL}" CACHE STRING "")
    set(CMAKE_CXX_COMPILER "${DENEB_CLANG_CL}" CACHE STRING "")
    list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES DENEB_CLANG_CL)

    # -ffp-contract=off: a product and a sum in one expression stay two roundings, as Visual C++ does them.
    # HWY_DISABLED_TARGETS: Highway leaves AVX-512 out for Visual C++, and so for Clang here: no such CPU has run this
    # build. (libjxl's own JPEGXL_ENABLE_AVX512 does not reach a compiler that takes cl's options.)
    set(_deneb_flags "/clang:-ffp-contract=off \"/DHWY_DISABLED_TARGETS=(HWY_AVX3|(HWY_AVX3-1))\"")
    set(VCPKG_C_FLAGS "${_deneb_flags} ${VCPKG_C_FLAGS}")
    set(VCPKG_CXX_FLAGS "${_deneb_flags} ${VCPKG_CXX_FLAGS}")

    # vcpkg's own toolchain, found from the root it configures the port with (kept for CMake's compiler checks).
    if(NOT DENEB_VCPKG_ROOT)
        foreach(_deneb_root "${_VCPKG_ROOT_DIR}" "${Z_VCPKG_ROOT_DIR}" "$ENV{VCPKG_ROOT}")
            if(EXISTS "${_deneb_root}/scripts/toolchains/windows.cmake")
                set(DENEB_VCPKG_ROOT "${_deneb_root}" CACHE INTERNAL "")
                break()
            endif()
        endforeach()
    endif()
    list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES DENEB_VCPKG_ROOT)
    include("${DENEB_VCPKG_ROOT}/scripts/toolchains/windows.cmake")
endif()
