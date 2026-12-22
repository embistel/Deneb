# Builds the Microsoft Store package (MSIX) from the release binaries. Run by the "msix" target:
#   cmake -DSRC=<repo> -DLAYOUT=<staging dir> -DOUT=<package.msix> -DVERSION=1.7.11 -DARCH=<x64|arm64>
#         -DNAME=<identity name> -DPUBLISHER=<CN=...> -DPUBLISHER_NAME=<display name>
#         -DMAKEAPPX=<makeappx.exe> -DMAKEPRI=<makepri.exe> "-DFILES=<source>=<name in package>;..."
#         [-DUNVIRTUALIZED=ON] -P msix.cmake
# The layout directory it leaves behind can also be registered unpacked for testing (developer mode):
#   Add-AppxPackage -Register <layout>\AppxManifest.xml
cmake_minimum_required(VERSION 3.20)

foreach(v SRC LAYOUT OUT VERSION ARCH NAME PUBLISHER PUBLISHER_NAME MAKEAPPX MAKEPRI FILES)
    if(NOT DEFINED ${v} OR "${${v}}" STREQUAL "")
        message(FATAL_ERROR "msix.cmake: -D${v}= is required")
    endif()
endforeach()

# The L"..." entries of the kExtensions[] array in a C++ source file.
function(read_extensions file out)
    file(READ "${file}" text)
    string(REGEX MATCH "kExtensions\\[\\] = {[^}]*}" block "${text}")
    string(REGEX MATCHALL "L\"[a-z0-9]+\"" items "${block}")
    list(TRANSFORM items REPLACE "L\"([a-z0-9]+)\"" "\\1")
    if(NOT items)
        message(FATAL_ERROR "msix.cmake: no kExtensions[] list found in ${file}")
    endif()
    set(${out} ${items} PARENT_SCOPE)
endfunction()

function(file_type_association out name display thumb_clsid)
    set(x "        <uap:Extension Category=\"windows.fileTypeAssociation\">\n")
    string(APPEND x "          <uap:FileTypeAssociation Name=\"${name}\">\n")
    string(APPEND x "            <uap:DisplayName>${display}</uap:DisplayName>\n")
    string(APPEND x "            <uap:SupportedFileTypes>\n")
    foreach(ext IN LISTS ARGN)
        string(APPEND x "              <uap:FileType>.${ext}</uap:FileType>\n")
    endforeach()
    string(APPEND x "            </uap:SupportedFileTypes>\n")
    if(thumb_clsid)
        string(APPEND x "            <desktop2:ThumbnailHandler Clsid=\"${thumb_clsid}\"/>\n")
    endif()
    string(APPEND x "          </uap:FileTypeAssociation>\n")
    string(APPEND x "        </uap:Extension>\n")
    set(${out} "${x}" PARENT_SCOPE)
endfunction()

function(run)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE rc OUTPUT_VARIABLE log ERROR_VARIABLE log)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "msix.cmake: command failed (${rc}):\n  ${ARGN}\n${log}")
    endif()
endfunction()

# ---- file types: what the viewer opens (codec/extensions.h) and where DenebThumb.dll draws thumbnails (thumbreg.cpp)
read_extensions("${SRC}/src/codec/extensions.h" open_exts)
read_extensions("${SRC}/src/thumb/thumbreg.cpp" thumb_exts)
file(STRINGS "${SRC}/src/thumb/thumbreg.cpp" clsid_line REGEX "kClsidText = L\"{[0-9A-Fa-f-]+}\"")
string(REGEX REPLACE ".*L\"{([0-9A-Fa-f-]+)}\".*" "\\1" THUMB_CLSID "${clsid_line}")
if(NOT THUMB_CLSID MATCHES "^[0-9A-Fa-f-]+$")
    message(FATAL_ERROR "msix.cmake: thumbnail CLSID not found in thumbreg.cpp")
endif()

set(plain_exts ${open_exts})
list(REMOVE_ITEM plain_exts ${thumb_exts})
set(thumbed_exts ${thumb_exts})
list(REMOVE_ITEM thumbed_exts gz)
# One association per thumbnail behaviour: a ThumbnailHandler applies to every type in its association.
# .gz is only an image when it holds one (Luciora frames); it gets its own name in Explorer.
file_type_association(a "deneb.image" "Deneb image" "" ${plain_exts})
file_type_association(b "deneb.image.thumb" "Deneb image" "${THUMB_CLSID}" ${thumbed_exts})
set(FILE_TYPES "${a}${b}")
if("gz" IN_LIST thumb_exts)
    file_type_association(c "deneb.gz" "Compressed image (gzip)" "${THUMB_CLSID}" gz)
    string(APPEND FILE_TYPES "${c}")
endif()
string(REGEX REPLACE "\n$" "" FILE_TYPES "${FILE_TYPES}")

# ---- manifest + logos -> resources.pri, then the binaries, then the package
set(MSIX_NAME "${NAME}")
set(MSIX_PUBLISHER "${PUBLISHER}")
set(MSIX_PUBLISHER_NAME "${PUBLISHER_NAME}")
set(MSIX_ARCH "${ARCH}")
set(MSIX_VERSION "${VERSION}.0")  # the Store requires the fourth part to be 0
# Write virtualization off: launches through the package take ~100 ms more than an unpackaged start instead of
# ~290 ms (packaging/msix/README.md). Costs the restricted capability unvirtualizedResources (Store approval).
set(MSIX_VIRTUALIZATION "")
set(MSIX_EXTRA_CAPABILITIES "")
if(UNVIRTUALIZED)
    string(APPEND MSIX_VIRTUALIZATION
        "\n    <desktop6:RegistryWriteVirtualization>disabled</desktop6:RegistryWriteVirtualization>"
        "\n    <desktop6:FileSystemWriteVirtualization>disabled</desktop6:FileSystemWriteVirtualization>")
    set(MSIX_EXTRA_CAPABILITIES "\n    <rescap:Capability Name=\"unvirtualizedResources\"/>")
endif()
file(REMOVE_RECURSE "${LAYOUT}")
file(MAKE_DIRECTORY "${LAYOUT}")
configure_file("${SRC}/packaging/msix/AppxManifest.xml.in" "${LAYOUT}/AppxManifest.xml" @ONLY)
file(COPY "${SRC}/packaging/msix/Assets" DESTINATION "${LAYOUT}")

# resources.pri indexes only the logos (the binaries are copied in afterwards). One .pri for everything: the
# default config splits scales into resource packs, which only a bundle (.msixbundle) carries.
get_filename_component(work "${LAYOUT}" DIRECTORY)
set(priconfig "${work}/msix-priconfig.xml")
run("${MAKEPRI}" createconfig /cf "${priconfig}" /dq lang-en-US /pv 10.0.0 /o)
file(READ "${priconfig}" cfg)
string(REGEX REPLACE "[ \t]*<packaging>.*</packaging>[ \t]*\r?\n" "" cfg "${cfg}")
file(WRITE "${priconfig}" "${cfg}")
run("${MAKEPRI}" new /pr "${LAYOUT}" /cf "${priconfig}" /mn "${LAYOUT}/AppxManifest.xml" /of "${LAYOUT}/resources.pri" /o)

foreach(entry IN LISTS FILES)
    string(FIND "${entry}" "=" eq REVERSE)
    string(SUBSTRING "${entry}" 0 ${eq} from)
    math(EXPR eq "${eq} + 1")
    string(SUBSTRING "${entry}" ${eq} -1 to)
    if(NOT EXISTS "${from}")
        message(FATAL_ERROR "msix.cmake: missing ${from}")
    endif()
    file(COPY_FILE "${from}" "${LAYOUT}/${to}")
endforeach()

file(REMOVE "${OUT}")
run("${MAKEAPPX}" pack /d "${LAYOUT}" /p "${OUT}" /h SHA256 /o)
list(LENGTH plain_exts n1)
list(LENGTH thumbed_exts n2)
if(UNVIRTUALIZED)
    set(virt "write virtualization off")
else()
    set(virt "write virtualization on")
endif()
message(STATUS "Packed ${OUT} (${MSIX_NAME} ${MSIX_VERSION}; ${n1} file types, ${n2} with thumbnails, plus .gz; ${virt})")
