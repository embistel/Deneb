# vcpkg's Windows toolchain with Visual Studio's clang-cl for ARM64 (component "C++ Clang Compiler for Windows").
# See arm64-windows-deneb.cmake for the ports that use it.
if(NOT _DENEB_ARM64_CLANG_CL)
    set(_DENEB_ARM64_CLANG_CL 1)

    file(TO_CMAKE_PATH "$ENV{VCINSTALLDIR}" _deneb_vc)
    find_program(DENEB_CLANG_CL clang-cl HINTS "${_deneb_vc}/Tools/Llvm/x64/bin" "${_deneb_vc}/Tools/Llvm/bin" REQUIRED)
    set(CMAKE_C_COMPILER "${DENEB_CLANG_CL}" CACHE STRING "")
    set(CMAKE_CXX_COMPILER "${DENEB_CLANG_CL}" CACHE STRING "")
    set(CMAKE_ASM_COMPILER "${DENEB_CLANG_CL}" CACHE STRING "")
    list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES DENEB_CLANG_CL)

    # aarch64, not arm64: Meson (dav1d) takes a triple that starts with "arm" for 32-bit ARM.
    # -ffp-contract=off: Clang would fuse a product and a sum written in one expression into one rounding on ARM64,
    # and a float decoder's pixels would differ from the x64 build's. (Code that asks for a fused step gets it.)
    set(_deneb_flags "--target=aarch64-pc-windows-msvc /clang:-ffp-contract=off")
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
    set(CMAKE_ASM_FLAGS "--target=aarch64-pc-windows-msvc" CACHE STRING "")
endif()
