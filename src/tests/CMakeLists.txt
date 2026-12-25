include(FileUtils)

add_subdirectory(epoc)
add_subdirectory(common)

add_executable(ekatests 
	tests.cpp
    control.cpp
    cpu.cpp
    platform.cpp
    ${COMMON_TEST_FILES}
    ${CORE_TEST_FILES})


target_link_libraries(ekatests PRIVATE
    Catch2
    control_native
    glm
    common
    config
    j2me
    epoc
    epocio
    epockern
    epocloader
    epocpkg
    epocservs
    epocdispatch
    drivers
    gdbstub
    mbedtls
    libtess2
    lunasvg)

if (WIN32)
    target_compile_definitions(ekatests PRIVATE NOMINMAX)
endif()

if (EKA2L1_HAVE_FFMPEG)
    target_link_libraries(ekatests PRIVATE ffmpeg)
    target_compile_definitions(ekatests PRIVATE EKA2L1_HAS_FFMPEG=1)
endif()

# The fixtures are copied next to the executable, and the tests open them by a
# relative path. Multi-config generators put the executable in a per-config
# subdirectory, which is not where CTest would otherwise run it from.
add_test(
  NAME ekatests
  COMMAND ekatests
  WORKING_DIRECTORY $<TARGET_FILE_DIR:ekatests>
)

# Discovery owns the default libuv loop on a worker thread for this process.
add_test(
  NAME bluetooth_netplay
  COMMAND ekatests "[.btinet]"
  WORKING_DIRECTORY $<TARGET_FILE_DIR:ekatests>
)
set_tests_properties(bluetooth_netplay PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)

add_test(
  NAME internet_connect
  COMMAND ekatests "[.inetconnect]"
  WORKING_DIRECTORY $<TARGET_FILE_DIR:ekatests>
)
set_tests_properties(internet_connect PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)

# A wrong command line has to end the frontend, even when no device is installed.
# The frontend keeps its data under the home folder, so give it an empty one.
# On Windows the data goes next to the executable instead, so skip it there.
# It only runs when ctest gets a configuration (-C), because a build of just the
# unit tests, like the sanitisers job, has no frontend to start.
if (TARGET eka2l1_qt AND UNIX)
    set(FRONTEND_TEST_HOME "${CMAKE_CURRENT_BINARY_DIR}/frontend_home")
    file(MAKE_DIRECTORY "${FRONTEND_TEST_HOME}")

    add_test(
      NAME frontend_command_line_error
      COMMAND eka2l1_qt --device no-such-device
      CONFIGURATIONS Debug Release RelWithDebInfo MinSizeRel
    )
    set_tests_properties(frontend_command_line_error PROPERTIES
        TIMEOUT 30
        PASS_REGULAR_EXPRESSION "No installed device has the firmware code: no-such-device"
        ENVIRONMENT "HOME=${FRONTEND_TEST_HOME};CFFIXED_USER_HOME=${FRONTEND_TEST_HOME};XDG_DATA_HOME=${FRONTEND_TEST_HOME};XDG_CONFIG_HOME=${FRONTEND_TEST_HOME}")

    if (APPLE)
        # The bundle has its own Qt, so its plugins must not come from another one.
        set_property(TEST frontend_command_line_error APPEND PROPERTY ENVIRONMENT "QT_PLUGIN_PATH=")
    else()
        set_property(TEST frontend_command_line_error APPEND PROPERTY ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()
endif()

if (WIN32)
    # SDL2 and the other runtime DLLs are copied next to the frontend, which is
    # not where the test executable is built, so the loader has to be told.
    file(TO_NATIVE_PATH "${CMAKE_BINARY_DIR}/bin" EKATESTS_RUNTIME_DLL_DIR)
    set_tests_properties(ekatests bluetooth_netplay internet_connect PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${EKATESTS_RUNTIME_DLL_DIR}")
endif()

set(EPOC_LOADER_ASSETS_PATH "${CMAKE_CURRENT_SOURCE_DIR}/epoc/loader/assets/")
add_assets(ekatests ${EPOC_LOADER_ASSETS_PATH} "loaderassets")

set(COMMON_ASSETS_PATH "${CMAKE_CURRENT_SOURCE_DIR}/common/assets/")
add_assets(ekatests ${COMMON_ASSETS_PATH} "commonassets")

set(SERVICES_CENTRALREPO_ASSETS_PATH "${CMAKE_CURRENT_SOURCE_DIR}/epoc/services/centralrepo/assets/")
add_assets(ekatests ${SERVICES_CENTRALREPO_ASSETS_PATH} "centralrepoassets")

set(SERVICES_APPLIST_ASSETS_PATH "${CMAKE_CURRENT_SOURCE_DIR}/epoc/services/applist/assets/")
add_assets(ekatests ${SERVICES_APPLIST_ASSETS_PATH} "applistassets")

set(PACKAGE_ASSETS_PATH "${CMAKE_CURRENT_SOURCE_DIR}/epoc/package/assets/")
add_assets(ekatests ${PACKAGE_ASSETS_PATH} "packageassets")

set(SYSTEM_ASSETS_PATH "${CMAKE_CURRENT_SOURCE_DIR}/epoc/system/assets/")
add_assets(ekatests ${SYSTEM_ASSETS_PATH} "systemassets")

add_assets(ekatests "${CMAKE_CURRENT_SOURCE_DIR}/epoc/services/internet/tlsassets/" "tlsassets")

add_assets(ekatests "${CMAKE_CURRENT_SOURCE_DIR}/epoc/drivers/assets/" "audioassets")

add_assets(ekatests "${CMAKE_CURRENT_SOURCE_DIR}/epoc/drivers/videoassets/" "videoassets")

add_custom_command(TARGET ekatests POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:ekatests>/fontassets"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${PROJECT_SOURCE_DIR}/src/emu/qt/resources/overlay_font.ttf"
        "$<TARGET_FILE_DIR:ekatests>/fontassets/")
