cmake_minimum_required(VERSION 3.16)
project(eka_vita VERSION 0.1 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)

get_filename_component(SRC "${CMAKE_CURRENT_SOURCE_DIR}/../src" ABSOLUTE)
set(CPU "${SRC}/emu/cpu")
set(DLL "${SRC}/patch/vibractrl/group/vibractrl_v81a.dll")

# Reuse the two checked-in images without committing generated C arrays.
function(embed_image path name)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
    file(READ "${path}" data HEX)
    string(REGEX REPLACE "([a-f0-9][a-f0-9])" "0x\\1," data "${data}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/${name}.inc" "${data}\n")
endfunction()
embed_image("${DLL}" vibra)
embed_image("${CMAKE_CURRENT_SOURCE_DIR}/guest/sky.e32" sky)

# Standalone target. Do not pull in Qt, Capstone, the JIT or desktop submodules.
add_library(dyncom STATIC
    ${CPU}/src/dyncom/arm_dyncom.cpp
    ${CPU}/src/dyncom/arm_dyncom_dec.cpp
    ${CPU}/src/dyncom/arm_dyncom_interpreter.cpp
    ${CPU}/src/dyncom/arm_dyncom_thumb.cpp
    ${CPU}/src/dyncom/arm_dyncom_trans.cpp
    ${CPU}/src/dyncom/armstate.cpp
    ${CPU}/src/dyncom/armsupp.cpp
    ${CPU}/src/dyncom/vfp/vfp.cpp
    ${CPU}/src/dyncom/vfp/vfpdouble.cpp
    ${CPU}/src/dyncom/vfp/vfpsingle.cpp
    ${CPU}/src/12l1r/common.cpp
    ${CPU}/src/12l1r/exclusive_monitor.cpp
    ${SRC}/emu/common/src/bytes.cpp)
target_include_directories(dyncom PUBLIC inc ${CPU}/include ${SRC}/emu/common/include ${SRC}/emu/loader/include)
target_compile_options(dyncom PUBLIC -O2 -ffunction-sections -fdata-sections -fno-strict-aliasing -fwrapv)
target_compile_options(dyncom PRIVATE -include cstdint)
target_compile_definitions(dyncom PUBLIC EKA2L1_VITA_DEMO=1 EKA2L1_DYNCOM_DISABLE_VFP_TRACE=1 EKA2L1_CPU_DYNCOM_ONLY_BUILD=1)

add_library(machine STATIC src/machine.cpp src/dll.cpp src/display.cpp src/e32_header.cpp)
target_include_directories(machine PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(machine PUBLIC dyncom)
if(NOT CMAKE_CROSSCOMPILING)
    add_executable(check_guest src/test.cpp)
    target_link_libraries(check_guest PRIVATE machine)
    target_compile_definitions(check_guest PRIVATE DLL_FIXTURE="${DLL}")
    enable_testing()
    add_test(NAME guest COMMAND check_guest)
    add_executable(preview src/preview.cpp)
    target_link_libraries(preview PRIVATE machine)
else()
    include("${VITASDK}/share/vita.cmake" REQUIRED)
    add_executable(eka src/vita.cpp)
    target_link_libraries(eka PRIVATE machine SceDisplay_stub SceCtrl_stub SceSysmem_stub
        SceProcessmgr_stub SceIofilemgr_stub SceLibKernel_stub)
    target_link_options(eka PRIVATE -Wl,--gc-sections)
    vita_create_self(eboot.bin eka)
    vita_create_vpk(EKA2L1-Vita-0.1.vpk LKEK00001 eboot.bin
        VERSION 00.10 NAME "EKA2L1 Vita Demo"
        FILE assets/icon0.png sce_sys/icon0.png
        FILE assets/bg.png sce_sys/livearea/contents/bg.png
        FILE assets/start.png sce_sys/livearea/contents/start.png
        FILE assets/template.xml sce_sys/livearea/contents/template.xml)
endif()
