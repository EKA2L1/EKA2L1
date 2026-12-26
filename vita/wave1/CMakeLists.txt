cmake_minimum_required(VERSION 3.16)
project(eka_vita_core LANGUAGES C CXX)

set(FLUXGL_ROOT "$ENV{HOME}/FluxGL" CACHE PATH "FluxGL source directory")

if(NOT EXISTS "${FLUXGL_ROOT}/libvitaGL.a")
    message(FATAL_ERROR "FluxGL library not found")
endif()

add_library(fluxgl_vita STATIC IMPORTED GLOBAL)

set_target_properties(fluxgl_vita PROPERTIES
    IMPORTED_LOCATION "${FLUXGL_ROOT}/libvitaGL.a"
    INTERFACE_INCLUDE_DIRECTORIES "${FLUXGL_ROOT}/source"
)

include_directories(BEFORE "${FLUXGL_ROOT}/source")


# Vita relocation compatibility
set(CMAKE_POSITION_INDEPENDENT_CODE OFF)
add_compile_options(-fno-pic -fno-pie)
add_link_options(-no-pie)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)
add_compile_definitions(_POSIX_C_SOURCE=200809L _DEFAULT_SOURCE _GNU_SOURCE)
add_compile_options(-fno-short-enums)

set(EKA2L1_VITA ON CACHE BOOL "" FORCE)
set(EKA2L1_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(EKA2L1_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(EKA2L1_BUILD_VULKAN_BACKEND OFF CACHE BOOL "" FORCE)
set(EKA2L1_ENABLE_QT_CAMERA OFF CACHE BOOL "" FORCE)
set(EKA2L1_ENABLE_SCRIPTING_ABILITY OFF CACHE BOOL "" FORCE)
set(EKA2L1_SCRIPTING_LUA OFF CACHE BOOL "" FORCE)
set(EKA2L1_ENABLE_DISCORD_RICH_PRESENCE OFF CACHE BOOL "" FORCE)

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(FMT_TEST OFF CACHE BOOL "" FORCE)
set(FMT_DOC OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_EXAMPLE OFF CACHE BOOL "" FORCE)
set(SPDLOG_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(SPDLOG_FMT_EXTERNAL ON CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_CONTRIB OFF CACHE BOOL "" FORCE)
set(LUNASVG_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)

get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(EXT "${ROOT}/src/external")
set(EMU "${ROOT}/src/emu")
set(YAML_INCLUDE_DIR "${EXT}/yaml-cpp/include")

include_directories(
    "${ROOT}/vita/compat"
    "${EXT}/capstone/include"
    "${EXT}"
    "${EXT}/thread-pool/include"
    "${EMU}/gdbstub/include"
    "${EMU}/j2me/include"
    "${EMU}/cpu/include"
    "${EMU}/vfs/include"
    "${EMU}/mem/include"
    "${EMU}/loader/include"
    "${EMU}/utils/include"
    "${EMU}/bridge/include"
    "${EMU}/ldd/include"
    "${EMU}/kernel/include"
    "${EMU}/dispatch/include"
    "${EMU}/drivers/include"
    "${EMU}/services/include"
    "${EMU}/system/include"
    "${EMU}/disasm/include"
    "${EMU}/package/include"
    "${EMU}/config/include"
)

add_subdirectory("${EXT}/fmt" "${CMAKE_BINARY_DIR}/ext_fmt")
add_subdirectory("${EXT}/spdlog" "${CMAKE_BINARY_DIR}/ext_spdlog")
add_subdirectory("${EXT}/glm" "${CMAKE_BINARY_DIR}/ext_glm")
add_subdirectory("${EXT}/pugixml" "${CMAKE_BINARY_DIR}/ext_pugixml")
add_subdirectory("${EXT}/yaml-cpp" "${CMAKE_BINARY_DIR}/ext_yaml")
add_subdirectory("${EXT}/RectangleBinPack" "${CMAKE_BINARY_DIR}/ext_rbp")
add_subdirectory("${EXT}/libfat" "${CMAKE_BINARY_DIR}/ext_fat")
add_subdirectory("${EXT}/lunasvg" "${CMAKE_BINARY_DIR}/ext_lunasvg")
add_subdirectory("${EXT}/freetype" "${CMAKE_BINARY_DIR}/ext_freetype")

add_library(stb INTERFACE)
target_include_directories(stb INTERFACE "${EXT}/stb")

add_library(xxHash STATIC "${EXT}/xxHash/xxhash.c")
target_include_directories(xxHash PUBLIC "${EXT}/xxHash")

add_library(sqlite3 STATIC "${EXT}/sqlite3/sqlite3.c")
target_include_directories(sqlite3 PUBLIC "${EXT}/sqlite3")
target_compile_definitions(sqlite3 PRIVATE SQLITE_MAX_MMAP_SIZE=0 SQLITE_OMIT_LOAD_EXTENSION=1 HAVE_MMAN_H=0)

add_library(libtess2 STATIC
    "${EXT}/libtess2/Source/bucketalloc.c"
    "${EXT}/libtess2/Source/dict.c"
    "${EXT}/libtess2/Source/geom.c"
    "${EXT}/libtess2/Source/mesh.c"
    "${EXT}/libtess2/Source/priorityq.c"
    "${EXT}/libtess2/Source/sweep.c"
    "${EXT}/libtess2/Source/tess.c")
target_include_directories(libtess2 PUBLIC "${EXT}/libtess2/Include")

add_library(thread-pool INTERFACE)
target_include_directories(thread-pool INTERFACE "${EXT}/thread-pool/include"
    "${EMU}/gdbstub/include")

add_library(zlibstatic INTERFACE)
target_link_libraries(zlibstatic INTERFACE z)

# Real libarchive for PS Vita
set(HAVE_PIPE 0 CACHE INTERNAL "" FORCE)

# PS Vita does not support POSIX child processes
set(HAVE_FORK 0 CACHE INTERNAL "" FORCE)
set(HAVE_VFORK 0 CACHE INTERNAL "" FORCE)
set(HAVE_POSIX_SPAWNP 0 CACHE INTERNAL "" FORCE)

set(POSIX_REGEX_LIB "NONE" CACHE STRING "" FORCE)
set(ENABLE_PCREPOSIX OFF CACHE BOOL "" FORCE)
set(ENABLE_PCRE2POSIX OFF CACHE BOOL "" FORCE)
set(ENABLE_CNG OFF CACHE BOOL "" FORCE)
set(ENABLE_WIN32_XMLLITE OFF CACHE BOOL "" FORCE)

foreach(feature
    MBEDTLS NETTLE OPENSSL LIBB2
    LZ4 LZO ZSTD BZip2 LIBXML2 EXPAT
    PCRE PCRE2 LIBGCC LZMA
    TAR CPIO CAT UNZIP TEST INSTALL WERROR
    ACL XATTR ICONV
)
    set(ENABLE_${feature} OFF CACHE BOOL "" FORCE)
endforeach()

set(ENABLE_ZLIB ON CACHE BOOL "" FORCE)
set(ZLIB_LIBRARY "${VITASDK}/arm-vita-eabi/lib/libz.a"
    CACHE FILEPATH "" FORCE)
set(ZLIB_INCLUDE_DIR "${VITASDK}/arm-vita-eabi/include"
    CACHE PATH "" FORCE)

add_subdirectory("${EXT}/libarchive"
    "${CMAKE_BINARY_DIR}/ext_archive"
    EXCLUDE_FROM_ALL)

target_compile_definitions(archive_static
    INTERFACE LIBARCHIVE_STATIC)

add_library(miniupnpc::miniupnpc INTERFACE IMPORTED)
# Real RE2 for PS Vita
set(RE2_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

add_subdirectory(
    "${EXT}/re2"
    "${CMAKE_BINARY_DIR}/ext_re2"
    EXCLUDE_FROM_ALL
)
foreach(_stub mbedcrypto mbedtls uv_a uvw uvlooper)
    add_library(${_stub} INTERFACE)
endforeach()

add_subdirectory("${EMU}/common" "${CMAKE_BINARY_DIR}/emu_common")
add_subdirectory("${EMU}/config" "${CMAKE_BINARY_DIR}/emu_config")
add_subdirectory("${EMU}/utils" "${CMAKE_BINARY_DIR}/emu_utils")
add_subdirectory("${EMU}/mem" "${CMAKE_BINARY_DIR}/emu_mem")
add_subdirectory("${EMU}/loader" "${CMAKE_BINARY_DIR}/emu_loader")
add_subdirectory("${EMU}/package" "${CMAKE_BINARY_DIR}/emu_package")
add_subdirectory("${EMU}/vfs" "${CMAKE_BINARY_DIR}/emu_vfs")
add_subdirectory("${EMU}/ldd" "${CMAKE_BINARY_DIR}/emu_ldd")
add_subdirectory("${EMU}/bridge" "${CMAKE_BINARY_DIR}/emu_bridge")
add_subdirectory("${EMU}/kernel" "${CMAKE_BINARY_DIR}/emu_kernel")
add_subdirectory("${EMU}/dispatch" "${CMAKE_BINARY_DIR}/emu_dispatch")
add_subdirectory("${EMU}/system" "${CMAKE_BINARY_DIR}/emu_system")

add_subdirectory("${EMU}/services" "${CMAKE_BINARY_DIR}/emu_services")

add_subdirectory("${EMU}/drivers" "${CMAKE_BINARY_DIR}/emu_drivers")

# PS Vita CPU backend

set(ARCHITECTURE_ARM32 ON)
set(EKA2L1_CPU_DYNCOM_ONLY OFF CACHE BOOL "" FORCE)


# Real Capstone for PS Vita
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)

set(CAPSTONE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(CAPSTONE_BUILD_CSTOOL OFF CACHE BOOL "" FORCE)
set(CAPSTONE_BUILD_CSTEST OFF CACHE BOOL "" FORCE)
set(CAPSTONE_BUILD_DIET OFF CACHE BOOL "" FORCE)
set(CAPSTONE_INSTALL OFF CACHE BOOL "" FORCE)

set(CAPSTONE_ARCHITECTURE_DEFAULT OFF CACHE BOOL "" FORCE)
set(CAPSTONE_ARM_SUPPORT ON CACHE BOOL "" FORCE)

set(CAPSTONE_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/../../src/external/capstone")

add_subdirectory(
    "${CAPSTONE_DIR}"
    "${CMAKE_BINARY_DIR}/external_capstone"
    EXCLUDE_FROM_ALL
)

set(capstone_INCLUDE_DIRS "${CAPSTONE_DIR}/include")

add_subdirectory("${EMU}/cpu" "${CMAKE_BINARY_DIR}/emu_cpu")

# Real disassembler
add_subdirectory("${EMU}/disasm" "${CMAKE_BINARY_DIR}/emu_disasm")

# Real GDB stub
add_subdirectory("${EMU}/gdbstub"
    "${CMAKE_BINARY_DIR}/emu_gdbstub")

# PS Vita core executable
add_executable(eka_vita_core
    "${ROOT}/vita/src/core_main.cpp"
)

set_target_properties(eka_vita_core PROPERTIES
    SUFFIX ".elf"
)

target_link_libraries(eka_vita_core PRIVATE
    epoc
    cpu
    disasm
    gdbstub
    drivers
    config
    common
    pthread
    SceDisplay_stub
    SceCtrl_stub
    SceTouch_stub
    SceSysmem_stub
    SceProcessmgr_stub
    SceIofilemgr_stub
    SceLibKernel_stub
    SceGxm_stub
    SceRtc_stub
    SceNet_stub
    SceNetCtl_stub
    SceAppMgr_stub
    SceAudio_stub
    m
    z
)

# Real J2ME support
add_subdirectory("${EMU}/j2me"
    "${CMAKE_BINARY_DIR}/emu_j2me")

# Vita graphics dependencies
target_link_libraries(drivers PRIVATE
    fluxgl_vita
    SceGxm_stub
    SceDisplay_stub
    SceSysmem_stub
    SceLibKernel_stub
    SceRtc_stub
    m
)

# VitaGL extra dependencies
target_link_libraries(drivers PRIVATE
    vitashark
    mathneon
    SceShaccCgExt
    SceShaccCg_stub
    SceKernelDmacMgr_stub
    SceCommonDialog_stub
    SceAppMgr_stub
    pthread
    m
)

# Vita Wave 20 dependencies
target_link_libraries(drivers PRIVATE taihen_stub)
target_link_libraries(sqlite3 PRIVATE pthread)


# Temporary offline Vita TLS backend
target_sources(drivers PRIVATE "${ROOT}/vita/src/tls_vita.cpp")

# Vita Wave 23 offline platform backend
target_sources(eka_vita_core PRIVATE
    "${ROOT}/vita/src/platform_vita.cpp"
    "${ROOT}/vita/src/archive_process_vita.c"
)

# Libarchive headers for Vita compatibility backend
target_include_directories(eka_vita_core PRIVATE
    "${EXT}/libarchive/libarchive"
)

# Libarchive headers for Vita compatibility backend
target_include_directories(eka_vita_core PRIVATE
    "${EXT}/libarchive/libarchive"
)


# Vita ELF segment alignment
target_link_options(eka_vita_core PRIVATE
    "-Wl,-z,max-page-size=0x10000"
    "-Wl,-z,common-page-size=0x10000"
)

# Reserve space for Vita SCE metadata
target_link_options(eka_vita_core PRIVATE
    "-Wl,--defsym=__sce_headroom=0x10000"
)

# Vita pthread symbol retention
target_link_options(eka_vita_core PRIVATE
    "-Wl,--undefined=pthread_create"
    "-Wl,--undefined=pthread_join"
    "-Wl,--undefined=pthread_cancel"
    "-Wl,--undefined=pthread_once"
    "-Wl,--undefined=pthread_key_create"
    "-Wl,--undefined=pthread_mutex_lock"
    "-Wl,--undefined=pthread_mutex_unlock"
    "-Wl,--undefined=pthread_setup"
)

# Wave 56.1: FluxGL display dependencies
target_link_libraries(fluxgl_vita INTERFACE
    SceDisplay_stub
    SceGxm_stub
    SceCommonDialog_stub
    SceAppMgr_stub
    SceSysmem_stub
    SceKernelDmacMgr_stub
)
