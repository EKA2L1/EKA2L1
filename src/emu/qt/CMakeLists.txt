set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

if(ANDROID)
    set(ANDROID_PACKAGE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/android")
    if (ANDROID_ABI STREQUAL "armeabi-v7a")
        set(ANDROID_EXTRA_LIBS
            ${CMAKE_CURRENT_SOURCE_DIR}/path/to/libcrypto.so
            ${CMAKE_CURRENT_SOURCE_DIR}/path/to/libssl.so)
    endif()
endif()

find_package(QT NAMES Qt6 Qt5 COMPONENTS Widgets LinguistTools Gui REQUIRED)

if(${QT_VERSION_MAJOR} GREATER_EQUAL 6)
    set(EXCLUSIVE_QT_COMPONENTS OpenGLWidgets)
else()
    set(EXCLUSIVE_QT_COMPONENTS OpenGL)
endif()

find_package(Qt${QT_VERSION_MAJOR} COMPONENTS Widgets LinguistTools Svg Network ${EXCLUSIVE_QT_COMPONENTS} REQUIRED)

# displaywidget.cpp includes <qpa/qplatformnativeinterface.h> on X11/Wayland.
# Some distributions expose those private headers only through Qt6::GuiPrivate,
# others through Qt6::Gui and ship no such package -- so ask, but do not require.
# Qt warns that private headers tie the binary to the exact Qt build it was
# compiled against. That comes with including qpa headers at all, so the warning adds nothing.
if (NOT WIN32 AND NOT APPLE AND NOT CMAKE_SYSTEM_NAME STREQUAL "Haiku"
        AND ${QT_VERSION_MAJOR} GREATER_EQUAL 6)
    set(QT_NO_PRIVATE_MODULE_WARNING ON)
    find_package(Qt${QT_VERSION_MAJOR} QUIET COMPONENTS GuiPrivate)
endif()

# Make list of TS files, and add them to resources. Credits from Yuzu CMakeLists
set(TS_FOLDER translations)

file(GLOB_RECURSE TS_FILES ${TS_FOLDER}/*.ts)
list(REMOVE_ITEM TS_FILES ${TS_FOLDER}/eka2l1.ts)

if(${QT_VERSION_MAJOR} GREATER_EQUAL 6)
    qt_create_translation(QM_FILES ${CMAKE_CURRENT_SOURCE_DIR} ${TS_FILES})
else()
    qt5_create_translation(QM_FILES ${CMAKE_CURRENT_SOURCE_DIR} ${TS_FILES})
endif()

set(LANGUAGE_QRC_FILE ${CMAKE_CURRENT_BINARY_DIR}/languages.qrc)
file(WRITE ${LANGUAGE_QRC_FILE} "<RCC><qresource prefix=\"languages\">\n")
foreach (QM ${QM_FILES})
    get_filename_component(QM_FILE ${QM} NAME)
    file(APPEND ${LANGUAGE_QRC_FILE} "<file>${QM_FILE}</file>\n")
endforeach (QM)
file(APPEND ${LANGUAGE_QRC_FILE} "</qresource></RCC>")

set(RESOURCE_FILES eka2l1.qrc assets/themes/dark/style.qrc ${CMAKE_CURRENT_BINARY_DIR}/languages.qrc)

if (WIN32)
    set(RESOURCE_FILES ${RESOURCE_FILES} eka2l1.rc)
endif()

set(PROJECT_SOURCES
        include/qt/btnmap/aim.h
        include/qt/btnmap/base.h
        include/qt/btnmap/editor.h
        include/qt/btnmap/editor_widget.h
        include/qt/btnmap/executor.h
        include/qt/btnmap/joystick.h
        include/qt/btnmap/singletouch.h
        include/qt/aboutdialog.h
        include/qt/applistwidget.h
        include/qt/btnetplay_friends_dialog.h
        include/qt/btnet_dialog.h
        include/qt/cmdhandler.h
        include/qt/custom_question_dialog.h
        include/qt/device_install_dialog.h
        include/qt/discord_rpc.h
        include/qt/displaywidget.h
        include/qt/dialog_driver.h
        include/qt/launch_process_dialog.h
        include/qt/mainwindow.h
        include/qt/package_manager_dialog.h
        include/qt/seh_handler.h
        include/qt/settings_dialog.h
        include/qt/host_overrides.h
        include/qt/state.h
        include/qt/symbian_input_dialog.h
        include/qt/thread.h
        include/qt/update_dialog.h
        include/qt/update_notice_dialog.h
        include/qt/utils.h
        src/btnmap/aim.cpp
        src/btnmap/base.cpp
        src/btnmap/editor.cpp
        src/btnmap/editor_widget.cpp
        src/btnmap/editor_widget.ui
        src/btnmap/executor.cpp
        src/btnmap/joystick.cpp
        src/btnmap/singletouch.cpp
        src/aboutdialog.cpp
        src/aboutdialog.ui
        src/applistwidget.cpp
        src/btnetplay_friends_dialog.cpp
        src/btnet_dialog.cpp
        src/btnet_dialog.ui
        src/cmdhandler.cpp
        src/common_library_plugin.cpp
        src/custom_question_dialog.cpp
        src/device_install_dialog.cpp
        src/device_install_dialog.ui
        src/discord_rpc.cpp
        src/displaywidget.cpp
        src/dialog_driver.cpp
        src/launch_process_dialog.cpp
        src/launch_process_dialog.ui
        src/main.cpp
        src/mainwindow.cpp
        src/mainwindow.ui
        src/package_manager_dialog.cpp
        src/package_manager_dialog.ui
        src/seh_handler.cpp
        src/settings_dialog.cpp
        src/host_overrides.cpp
        src/settings_dialog.ui
        src/state.cpp
        src/symbian_input_dialog.cpp
        src/symbian_input_dialog.ui
        src/thread.cpp
        src/update_dialog.cpp
        src/update_dialog.ui
        src/update_notice_dialog.cpp
        src/update_notice_dialog.ui
        src/utils.cpp
        EKA2L1.def
        ${RESOURCE_FILES}
        src/links.h
)

set(UPDATE_SOURCES
        src/updater.cpp
        src/updater.ui
        ${RESOURCE_FILES}
)

if(${QT_VERSION_MAJOR} GREATER_EQUAL 6)
    qt_add_executable(eka2l1_qt
        MANUAL_FINALIZATION
        ${PROJECT_SOURCES}
    )

    if (WIN32)
        qt_add_executable(updater
            WIN32
            MANUAL_FINALIZATION
            ${UPDATE_SOURCES}
        )
    endif()
else()
    if(ANDROID)
        add_library(eka2l1_qt SHARED
            ${PROJECT_SOURCES}
        )
    else()
        add_executable(eka2l1_qt
            ${PROJECT_SOURCES}
        )
        if (WIN32)
            add_executable(updater
                WIN32
                ${UPDATE_SOURCES}
            )
        endif()
    endif()
endif()

target_include_directories(eka2l1_qt PUBLIC include)

if (${QT_VERSION_MAJOR} EQUAL 6)
    target_include_directories(eka2l1_qt PRIVATE ${Qt6Gui_PRIVATE_INCLUDE_DIRS})
    if (WIN32)
        target_include_directories(updater PRIVATE ${Qt6Gui_PRIVATE_INCLUDE_DIRS})
    endif()
else()
    target_include_directories(eka2l1_qt PRIVATE ${Qt5Gui_PRIVATE_INCLUDE_DIRS})
    if (WIN32)
        target_include_directories(updater PRIVATE ${Qt5Gui_PRIVATE_INCLUDE_DIRS})
    endif()
endif()

if(${QT_VERSION_MAJOR} GREATER_EQUAL 6)
    set(EXCLUSIVE_QT_LIBRARIES
        Qt${QT_VERSION_MAJOR}::OpenGLWidgets)
else()
    set(EXCLUSIVE_QT_LIBRARIES
        Qt${QT_VERSION_MAJOR}::OpenGL)
endif()

if (TARGET Qt${QT_VERSION_MAJOR}::GuiPrivate)
    list(APPEND EXCLUSIVE_QT_LIBRARIES Qt${QT_VERSION_MAJOR}::GuiPrivate)
endif()

target_link_libraries(eka2l1_qt PRIVATE
    Qt${QT_VERSION_MAJOR}::Svg
    Qt${QT_VERSION_MAJOR}::Widgets
    Qt${QT_VERSION_MAJOR}::Network
    ${EXCLUSIVE_QT_LIBRARIES}
    common
    config
    drivers
    epoc
    epocservs
    epockern
    epocpkg
    gdbstub
    uvw
    j2me
    stb
    yaml-cpp)

if (ENABLE_DISCORD_RICH_PRESENCE)
    target_link_libraries(eka2l1_qt PRIVATE discord-rpc)
endif()

set_target_properties(eka2l1_qt PROPERTIES OUTPUT_NAME eka2l1_qt
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/bin"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin"
        RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_BINARY_DIR}/bin")

if (WIN32)
    target_link_libraries(updater PRIVATE
        Qt${QT_VERSION_MAJOR}::Widgets
        common)

    set_target_properties(updater PROPERTIES OUTPUT_NAME updater
            ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/updater"
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/updater"
            RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/bin/updater"
            RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin/updater"
            RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_BINARY_DIR}/bin/updater")
endif()

add_dependencies(eka2l1_qt
    audiooutputrouting
    avkonfep
    ecam
    scdv
    mediaclientaudio
    mediaclientaudiostream
    mediaclientvideo
    vibractrl
    backlightctrl
    postingsurfacefactory
    goommonitor
    ssl
    commdb)

set_property(TARGET eka2l1_qt APPEND PROPERTY LINK_DEPENDS
    "${PROJECT_SOURCE_DIR}/src/patch/ssl/group/ssl_general.dll"
    "${PROJECT_SOURCE_DIR}/src/patch/ssl/group/ssl.dll.map"
    "${PROJECT_SOURCE_DIR}/src/patch/commdb/group/commdb_v6.dll"
    "${PROJECT_SOURCE_DIR}/src/patch/commdb/group/commdb.dll.map")

add_custom_command(
        TARGET eka2l1_qt
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:eka2l1_qt>/scripts"
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:eka2l1_qt>/scripts/disabled"
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:eka2l1_qt>/resources"
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:eka2l1_qt>/resources/upscale"
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:eka2l1_qt>/resources/bootstrap"
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:eka2l1_qt>/compat"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/miscs/panic/panic.json" "$<TARGET_FILE_DIR:eka2l1_qt>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/miscs/utils/leavehook.py" "$<TARGET_FILE_DIR:eka2l1_qt>/scripts/disabled/"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/src/scripts/" "$<TARGET_FILE_DIR:eka2l1_qt>/scripts/"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/src/emu/drivers/resources/gl/" "$<TARGET_FILE_DIR:eka2l1_qt>/resources/"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/src/emu/drivers/resources/upscale/" "$<TARGET_FILE_DIR:eka2l1_qt>/resources/upscale/"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/src/emu/system/resources/bootstrap/" "$<TARGET_FILE_DIR:eka2l1_qt>/resources/bootstrap/"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/src/emu/drivers/resources/defaultbank.hsb" "$<TARGET_FILE_DIR:eka2l1_qt>/resources/"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/src/emu/drivers/resources/defaultbank.sf2" "$<TARGET_FILE_DIR:eka2l1_qt>/resources/"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/miscs/compat/" "$<TARGET_FILE_DIR:eka2l1_qt>/compat/"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/src/external/SDL_GameControllerDB/gamecontrollerdb.txt" "$<TARGET_FILE_DIR:eka2l1_qt>/resources/"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/src/emu/qt/resources/" "$<TARGET_FILE_DIR:eka2l1_qt>/resources/"
    )

if (EKA2L1_ENABLE_SCRIPTING_ABILITY AND EKA2L1_SCRIPTING_LUA)
    # Stage the Lua runtime with the frontend as well as with the scripting
    # library. Packaging may remove bin/ after a successful build; an
    # incremental rebuild does not relink the unchanged static library and
    # therefore would not rerun that target's asset-copy command.
    add_custom_command(
            TARGET eka2l1_qt
            POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:eka2l1_qt>/scripts/eka2l1"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/src/emu/scripting/lua/eka2l1/" "$<TARGET_FILE_DIR:eka2l1_qt>/scripts/eka2l1/"
        )
endif ()

if (EKA2L1_ENABLE_SCRIPTING_ABILITY)
    if (LUA_DLL_PATH)
        add_custom_command(
                TARGET eka2l1_qt
                POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${LUA_DLL_PATH}" "$<TARGET_FILE_DIR:eka2l1_qt>"
        )
    endif()

    set_target_properties(eka2l1_qt PROPERTIES ENABLE_EXPORTS 1)

    if (APPLE)
        target_link_libraries(eka2l1_qt PRIVATE -Wl,-force_load,$<TARGET_FILE:scripting>)
    elseif(UNIX AND (CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU"))
        target_link_libraries(eka2l1_qt PRIVATE -Wl,--whole-archive $<TARGET_FILE:scripting> -Wl,--no-whole-archive)
    elseif(MSVC)
        set_target_properties(eka2l1_qt PROPERTIES LINK_FLAGS /WHOLEARCHIVE:scripting.lib)
    else()
        target_link_libraries(eka2l1_qt PRIVATE scripting)
    endif()
endif()

get_target_property(QMAKE_EXE Qt${QT_VERSION_MAJOR}::qmake IMPORTED_LOCATION)
get_filename_component(QT_BIN_DIR "${QMAKE_EXE}" DIRECTORY)

if(APPLE)
    set_target_properties(eka2l1_qt PROPERTIES
       MACOSX_BUNDLE True
       MACOSX_BUNDLE_GUI_IDENTIFIER my.github.eka2l1
       MACOSX_BUNDLE_BUNDLE_VERSION 0.0.4.2
       MACOSX_BUNDLE_SHORT_VERSION_STRING 0.0.4.2
       MACOSX_BUNDLE_ICON_FILE duck.icns
       MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/macos/Info.plist.in"
       XCODE_ATTRIBUTE_CODE_SIGN_ENTITLEMENTS "${CMAKE_CURRENT_SOURCE_DIR}/EKA2L1.entitlements"
       XCODE_ATTRIBUTE_OTHER_CODE_SIGN_FLAGS "--deep --options=runtime"
       OUTPUT_NAME EKA2L1
    )

    # Copy Qt plugins into the bundle. Without the platform plugin the app exits
    # at startup with "no Qt platform plugin could be initialized"; qt6's
    # qt_finalize_executable only deploys on install, not into the build tree.
    get_target_property(qtcocoa_location Qt${QT_VERSION_MAJOR}::QCocoaIntegrationPlugin LOCATION)
    target_sources(eka2l1_qt PRIVATE "${qtcocoa_location}")
    set_source_files_properties("${qtcocoa_location}" PROPERTIES MACOSX_PACKAGE_LOCATION MacOS/platforms)

    get_target_property(qtmacstyle_location Qt${QT_VERSION_MAJOR}::QMacStylePlugin LOCATION)
    target_sources(eka2l1_qt PRIVATE "${qtmacstyle_location}")
    set_source_files_properties("${qtmacstyle_location}" PROPERTIES MACOSX_PACKAGE_LOCATION MacOS/styles)

    # Two more plugins the camera backend does not work without.
    if (Qt6Multimedia_FOUND)
        # Without a media backend plugin QtMultimedia enumerates no camera at
        # all. Prefer the native one: Qt's FFmpeg backend links Qt's own FFmpeg
        # dylibs, which do not belong in this bundle.
        set(media_plugins ${QT_ALL_PLUGINS_FOUND_BY_FIND_PACKAGE_multimedia})
        if ("QDarwinMediaPlugin" IN_LIST media_plugins)
            set(media_plugins QDarwinMediaPlugin)
        endif ()

        foreach (media_plugin IN LISTS media_plugins)
            set(media_plugin_target "Qt${QT_VERSION_MAJOR}::${media_plugin}")
            if (TARGET ${media_plugin_target})
                get_target_property(media_plugin_location ${media_plugin_target} LOCATION)
                target_sources(eka2l1_qt PRIVATE "${media_plugin_location}")
                set_source_files_properties("${media_plugin_location}" PROPERTIES MACOSX_PACKAGE_LOCATION MacOS/multimedia)
            endif ()
        endforeach ()

        # A still reaches the guest as JPEG, a plugin rather than one of
        # QtGui's built-in formats: without it QImage::save fails.
        get_target_property(qtjpeg_location Qt${QT_VERSION_MAJOR}::QJpegPlugin LOCATION)
        target_sources(eka2l1_qt PRIVATE "${qtjpeg_location}")
        set_source_files_properties("${qtjpeg_location}" PROPERTIES MACOSX_PACKAGE_LOCATION MacOS/imageformats)
    endif ()

    # Copy icon into the bundle
    target_sources(eka2l1_qt PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/duck.icns")
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/duck.icns" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)

    add_custom_command(
        TARGET eka2l1_qt
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:eka2l1_qt>/patch"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_BINARY_DIR}/bin/patch/" "$<TARGET_FILE_DIR:eka2l1_qt>/patch/")

    # Update library references to make the bundle portable
    include(DolphinPostprocessBundle)
    dolphin_postprocess_bundle(eka2l1_qt)
    # Fix rpath
    add_custom_command(TARGET eka2l1_qt
       POST_BUILD COMMAND
       ${CMAKE_INSTALL_NAME_TOOL} -add_rpath "@executable_path/../Frameworks/"
       $<TARGET_FILE:eka2l1_qt>)

    # Everything above rewrites Mach-O headers, which invalidates the signature
    # the linker produced. Apple Silicon refuses to run an unsigned binary at
    # all -- the app is killed on launch with a code signature error -- so sign
    # the bundle again once it is in its final shape.
    add_custom_command(TARGET eka2l1_qt
       POST_BUILD COMMAND
       codesign --force --deep --sign - "$<TARGET_BUNDLE_DIR:eka2l1_qt>")

    if (EKA2L1_DEPLOY_DMG)
        find_program(MACDEPLOYQT_EXECUTABLE macdeployqt HINTS "${QT_BIN_DIR}")

        add_custom_command(TARGET eka2l1_qt POST_BUILD
            COMMAND "${MACDEPLOYQT_EXECUTABLE}"
                "$<TARGET_FILE_DIR:eka2l1_qt>/../.."
                -dmg
                -always-overwrite
                -codesign=-)
    endif()
endif()

if(QT_VERSION_MAJOR EQUAL 6)
    qt_finalize_executable(eka2l1_qt)
    if (WIN32)
        qt_finalize_executable(updater)
    endif()
endif()

if (WIN32)
    set_property(TARGET eka2l1_qt PROPERTY WIN32_EXECUTABLE true)
    find_program(WINDEPLOYQT_EXECUTABLE windeployqt HINTS "${QT_BIN_DIR}")

    add_custom_command(
        TARGET eka2l1_qt
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/qt.conf.win" "$<TARGET_FILE_DIR:eka2l1_qt>/qt.conf"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/src/external/sdl2/Windows/lib/x64/SDL2.dll" "$<TARGET_FILE_DIR:eka2l1_qt>")

    if(CMAKE_BUILD_TYPE MATCHES Release OR (CMAKE_BUILD_TYPE MATCHES RelWithDebInfo AND MSVC))
        set(DEPLOY_BUILD_CONFIG_ARG "--release")
    else()
        set(DEPLOY_BUILD_CONFIG_ARG "--debug")
    endif()

    add_custom_command(
        TARGET eka2l1_qt
        POST_BUILD
        COMMAND "${WINDEPLOYQT_EXECUTABLE}" --no-compiler-runtime --no-opengl-sw --no-quick --plugindir "$<TARGET_FILE_DIR:eka2l1_qt>/qt/plugins" ${DEPLOY_BUILD_CONFIG_ARG} "$<TARGET_FILE:eka2l1_qt>")

    set_property(TARGET updater PROPERTY WIN32_EXECUTABLE true)

    add_custom_command(
        TARGET updater
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/qt.conf.win" "$<TARGET_FILE_DIR:updater>/qt.conf")

    add_custom_command(
        TARGET updater
        POST_BUILD
        COMMAND "${WINDEPLOYQT_EXECUTABLE}" --no-compiler-runtime --no-opengl-sw --no-quick --plugindir "$<TARGET_FILE_DIR:updater>/qt/plugins" ${DEPLOY_BUILD_CONFIG_ARG} "$<TARGET_FILE:updater>")

    if (MINGW)
        find_file(LIBGCC_DLL_PATH "libgcc_s_seh-1.dll" HINTS ENV PATH NO_CACHE)
        find_file(LIBSTDCPP_DLL_PATH "libstdc++-6.dll" HINTS ENV PATH NO_CACHE)

        add_custom_command(
            TARGET eka2l1_qt
            POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${LIBGCC_DLL_PATH}" "$<TARGET_FILE_DIR:eka2l1_qt>"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${LIBSTDCPP_DLL_PATH}" "$<TARGET_FILE_DIR:eka2l1_qt>")
    endif()
endif()

# This code is taken and modified from RPCS3
if (UNIX AND NOT APPLE)
    add_custom_command(
        TARGET eka2l1_qt
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/eka2l1.desktop" "$<TARGET_FILE_DIR:eka2l1_qt>/eka2l1.desktop")

    add_custom_command(
        TARGET eka2l1_qt
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/assets/duck_tank.png" "$<TARGET_FILE_DIR:eka2l1_qt>/duck_tank.png")

    add_custom_command(
        TARGET eka2l1_qt
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/assets/duck_tank_fedora.png" "$<TARGET_FILE_DIR:eka2l1_qt>/duck_tank_fedora.png")
endif()

target_link_libraries(eka2l1_qt PRIVATE control_native)
