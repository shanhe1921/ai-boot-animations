# SPDX-License-Identifier: GPL-3.0-only
cmake_minimum_required(VERSION 3.24)
if(CMAKE_HOST_APPLE)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "Minimum target macOS")
endif()
project(CodexAntigravityBootAnimation VERSION 2.0.0 LANGUAGES CXX)
if(APPLE)
    enable_language(OBJCXX)
elseif(NOT WIN32 OR NOT MSVC)
    message(FATAL_ERROR "Build with Apple Clang on macOS or MSVC on Windows.")
endif()

find_package(Qt6 6.11 REQUIRED COMPONENTS Widgets Network Concurrent)
include(GNUInstallDirs)
if(APPLE AND Qt6_VERSION VERSION_GREATER_EQUAL "6.12" AND CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS "14.4")
    message(FATAL_ERROR "Qt 6.12 requires macOS 14.4+. Use Qt 6.11 for macOS 13.")
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
add_subdirectory(workshop)
set(app CodexAntigravityBootAnimation)
qt_add_executable(${app} MANUAL_FINALIZATION
    main.cpp Settings.cpp Playback.cpp Controller.cpp Panels.cpp GlassPane.cpp
    Gallery.cpp GalleryView.cpp VideoLibrary.cpp)
target_link_libraries(${app} PRIVATE Qt6::Widgets Qt6::Network Qt6::Concurrent boot_workshop)
qt_add_resources(${app} app_icons PREFIX "/" BASE "${CMAKE_CURRENT_SOURCE_DIR}" FILES icons/Cat.png)
set(root "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(asset_files "${root}/LICENSE")

if(APPLE)
    set_target_properties(${app} PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in"
        INSTALL_RPATH "@executable_path/../Frameworks"
        OBJCXX_STANDARD 17 OBJCXX_STANDARD_REQUIRED TRUE)
    set_source_files_properties(icons/Cat.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    target_sources(${app} PRIVATE platform/MacMonitor.mm platform/MacVideo.mm
        platform/MacGlass.mm icons/Cat.icns)
    set_property(TARGET ${app} APPEND PROPERTY LINK_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/icons/Cat.icns" "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in")
    target_compile_options(${app} PRIVATE "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>")
    target_link_libraries(${app} PRIVATE "-framework AppKit" "-framework Foundation"
        "-framework AVFoundation" "-framework CoreGraphics" "-framework CoreMedia"
        "-framework CoreServices" "-framework QuartzCore")
    set(assets "$<TARGET_BUNDLE_DIR:${app}>/Contents/Resources")
else()
    set_target_properties(${app} PROPERTIES WIN32_EXECUTABLE TRUE)
    target_sources(${app} PRIVATE platform/WindowsMonitor.cpp platform/WindowsVideo.cpp icons/Cat.rc)
    target_include_directories(${app} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/icons")
    set_source_files_properties(icons/Cat.rc PROPERTIES OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/icons/Cat.ico")
    target_compile_options(${app} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/utf-8;/permissive-;/Zc:__cplusplus>")
    target_compile_definitions(${app} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
        WINVER=0x0A00 _WIN32_WINNT=0x0A00)
    target_link_libraries(${app} PRIVATE windowsapp user32 dwmapi CoreMessaging wtsapi32 uuid)
    set(assets "$<TARGET_FILE_DIR:${app}>/assets")
    list(APPEND asset_files "${root}/codex/windows/assets/LibreBodoni-Italic.ttf"
        "${root}/codex/windows/assets/LibreBodoni-OFL.txt")
endif()

# An incremental build may still contain copies from the former bundled videos.
# Only remove those generated files, never the source clips or the user's library.
set_property(TARGET ${app} APPEND PROPERTY LINK_DEPENDS "${asset_files}")
add_custom_command(TARGET ${app} POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${assets}"
    COMMAND "${CMAKE_COMMAND}" -E rm -f
        "${assets}/codex/intro.mp4" "${assets}/codex/loop.mp4"
        "${assets}/antigravity/intro.mp4" "${assets}/antigravity/loop.mp4"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${asset_files} "${assets}/" VERBATIM)
boot_bundle_workshop(${app})
qt_finalize_target(${app})
if(APPLE)
    add_custom_command(TARGET ${app} POST_BUILD
        COMMAND codesign --force --sign - "$<TARGET_BUNDLE_DIR:${app}>" VERBATIM)
endif()

# The install tree is self-contained. Keep the development Qt prefix out of releases.
install(TARGETS ${app} BUNDLE DESTINATION . RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
if(WIN32)
    install(FILES ${asset_files} DESTINATION ${CMAKE_INSTALL_BINDIR}/assets)
else()
    set(deploy_options DEPLOY_TOOL_OPTIONS -codesign=-)
endif()
qt_generate_deploy_app_script(TARGET ${app} OUTPUT_SCRIPT deploy_script
    NO_TRANSLATIONS ${deploy_options})
install(SCRIPT ${deploy_script})
