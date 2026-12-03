cmake_minimum_required(VERSION 3.25)
project(RhythmRack VERSION 0.4.7 LANGUAGES CXX)

set(SMTG_ENABLE_VSTGUI_SUPPORT OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SMTG_CREATE_PLUGIN_LINK OFF CACHE BOOL "" FORCE)
set(SMTG_RUN_VST_VALIDATOR OFF CACHE BOOL "" FORCE)
set(VST3_SDK_DIR "" CACHE PATH "Path to a recursive Steinberg VST3 SDK checkout")
add_subdirectory("${VST3_SDK_DIR}" vst3sdk)

set(WEBVIEW2_SDK_DIR "" CACHE PATH "Microsoft.Web.WebView2 NuGet package directory")
if(NOT WEBVIEW2_SDK_DIR)
    file(GLOB webview2_packages LIST_DIRECTORIES true "$ENV{USERPROFILE}/.nuget/packages/microsoft.web.webview2/*")
    list(SORT webview2_packages COMPARE NATURAL ORDER DESCENDING)
    foreach(package IN LISTS webview2_packages)
        if(EXISTS "${package}/build/native/include/WebView2.h"
           AND EXISTS "${package}/build/native/x64/WebView2LoaderStatic.lib")
            set(WEBVIEW2_SDK_DIR "${package}")
            break()
        endif()
    endforeach()
endif()
if(NOT EXISTS "${WEBVIEW2_SDK_DIR}/build/native/x64/WebView2LoaderStatic.lib")
    message(FATAL_ERROR "Set WEBVIEW2_SDK_DIR to an extracted Microsoft.Web.WebView2 NuGet SDK package.")
endif()

smtg_add_vst3plugin(RhythmRack PACKAGE_NAME "Rhythm Rack" SOURCES_LIST
    src/rhythm_rack.cpp src/editor.cpp src/web_editor.cpp src/performance.cpp shared/insert_effects.cpp
    "${VST3_SDK_DIR}/public.sdk/source/common/memorystream.cpp"
    "${VST3_SDK_DIR}/public.sdk/source/main/dllmain.cpp")
target_compile_features(RhythmRack PRIVATE cxx_std_20)
target_compile_definitions(RhythmRack PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
target_include_directories(RhythmRack PRIVATE shared)
target_include_directories(RhythmRack SYSTEM PRIVATE "${WEBVIEW2_SDK_DIR}/build/native/include")
target_compile_definitions(RhythmRack PRIVATE RIDDM_RACK_VERSION="${PROJECT_VERSION}")
target_link_libraries(RhythmRack PRIVATE sdk user32 gdi32 ole32 oleaut32 shell32 shlwapi version comdlg32
    "${WEBVIEW2_SDK_DIR}/build/native/x64/WebView2LoaderStatic.lib")
add_custom_target(RhythmRackWebAssets
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/assets/WebEditor"
        "$<TARGET_FILE_DIR:RhythmRack>/../Resources/WebEditor"
    SOURCES assets/WebEditor/index.html assets/WebEditor/editor.css assets/WebEditor/editor.js
    VERBATIM)
add_dependencies(RhythmRack RhythmRackWebAssets)
add_custom_target(RhythmRackFactoryPresets
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/assets/Presets"
        "$<TARGET_FILE_DIR:RhythmRack>/../Resources/Presets"
    VERBATIM)
add_dependencies(RhythmRack RhythmRackFactoryPresets)
add_custom_command(TARGET RhythmRack POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/Theatre Rear"
        "$<TARGET_FILE_DIR:RhythmRack>/../Resources/Theatre Rear"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/ImportedCv.grc"
        "$<TARGET_FILE_DIR:RhythmRack>/../Resources/ImportedCv.grc"
    VERBATIM)
if(MSVC)
    target_compile_options(RhythmRack PRIVATE /W4 /utf-8 /fp:strict)
endif()

add_executable(RhythmRackCheck test/host.cpp
    "${VST3_SDK_DIR}/public.sdk/source/vst/hosting/module_win32.cpp"
    "${VST3_SDK_DIR}/public.sdk/source/common/memorystream.cpp")
target_compile_features(RhythmRackCheck PRIVATE cxx_std_20)
target_compile_definitions(RhythmRackCheck PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
target_include_directories(RhythmRackCheck PRIVATE src shared)
target_link_libraries(RhythmRackCheck PRIVATE sdk_hosting sdk user32 gdi32 shlwapi shell32 ole32)
if(MSVC)
    target_compile_options(RhythmRackCheck PRIVATE /Zc:char8_t- /utf-8)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/test/web_editor_host.cpp")
    add_executable(RhythmRackWebCheck test/web_editor_host.cpp
        "${VST3_SDK_DIR}/public.sdk/source/vst/hosting/module_win32.cpp"
        "${VST3_SDK_DIR}/public.sdk/source/common/memorystream.cpp")
    target_compile_features(RhythmRackWebCheck PRIVATE cxx_std_20)
    target_compile_definitions(RhythmRackWebCheck PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_include_directories(RhythmRackWebCheck PRIVATE src shared)
    target_link_libraries(RhythmRackWebCheck PRIVATE sdk_hosting sdk user32 gdi32 shlwapi shell32 ole32)
    if(MSVC)
        target_compile_options(RhythmRackWebCheck PRIVATE /Zc:char8_t- /utf-8)
    endif()
endif()
