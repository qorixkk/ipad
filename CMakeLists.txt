cmake_minimum_required(VERSION 3.20)
project(PadBridgeCpp VERSION 0.4.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_definitions(-DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_WIN32_WINNT=0x0A00)

set(PADBRIDGE_CORE_SOURCES
    ipad/common/win_text.hpp
    ipad/json/json.cpp
    ipad/plist/plist.cpp
    ipad/protocol/protocol.cpp
    ipad/annexb/annexb.cpp
    ipad/usbmux/usbmux.cpp
    ipad/mdns/mdns.cpp
    ipad/transport/transport.cpp
    ipad/capture/capture.cpp
    ipad/encoder/encoder.cpp
    ipad/encoder/nv12.cpp
    ipad/virtual_disaply/virtual_display.cpp
    ipad/wallpaper/wallpaper.cpp
    ipad/wallpaper/wallpaper_engine.cpp
    ipad/input/input.cpp
    ipad/config/config.cpp
    ipad/session/session.cpp
)

add_library(PadBridgeCore STATIC ${PADBRIDGE_CORE_SOURCES})
foreach(source IN LISTS PADBRIDGE_CORE_SOURCES)
    get_filename_component(source_dir "${source}" DIRECTORY)
    target_include_directories(PadBridgeCore PUBLIC "${source_dir}")
endforeach()

add_executable(PadBridge WIN32 ipad/main.cpp ipad/ui/ui.cpp ipad/ui/dashboard.cpp)
target_include_directories(PadBridge PRIVATE ipad/ui)
target_link_libraries(PadBridge PRIVATE PadBridgeCore)
if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ipad/app.rc")
    target_sources(PadBridge PRIVATE ipad/app.rc)
endif()

if(MINGW)
    target_compile_options(PadBridgeCore PUBLIC -Wall -Wextra -Wno-unused-parameter -O2)
    target_link_options(PadBridgeCore INTERFACE -static -static-libgcc -static-libstdc++)
    target_compile_options(PadBridge PRIVATE -municode)
    target_link_options(PadBridge PRIVATE -municode)
elseif(MSVC)
    target_compile_options(PadBridgeCore PUBLIC /W4 /utf-8 /O2 /EHsc)
endif()

target_link_libraries(PadBridgeCore PRIVATE
    ws2_32
    iphlpapi
    d3d11
    dxgi
    mfplat
    mfuuid
    mf
    ole32
    oleaut32
    uuid
    user32
    gdi32
    shell32
    advapi32
    setupapi
    cfgmgr32
    newdev
    shlwapi
    winhttp
    bcrypt
    wintrust
    crypt32
)
target_link_libraries(PadBridge PRIVATE comctl32 dwmapi)

if(WIN32)
    add_executable(PadBridgeUI WIN32 ui/main.cpp ui/app.rc)
    target_include_directories(PadBridgeUI PRIVATE ui)
    target_link_libraries(PadBridgeUI PRIVATE gdiplus gdi32 user32 shell32 dwmapi ole32 uuid)
    if(MINGW)
        target_compile_options(PadBridgeUI PRIVATE -municode -Wall -Wextra -Wno-missing-field-initializers)
        target_link_options(PadBridgeUI PRIVATE -municode -static)
    elseif(MSVC)
        target_compile_options(PadBridgeUI PRIVATE /utf-8 /EHsc)
    endif()
endif()

option(BUILD_TESTING "Build offline tests" OFF)
if(BUILD_TESTING)
    enable_testing()
    if(WIN32)
        add_executable(panel_tests tests/panel_tests.cpp)
        target_include_directories(panel_tests PRIVATE ui)
        target_link_libraries(panel_tests PRIVATE gdiplus user32 shell32)
        if(MINGW)
            target_link_options(panel_tests PRIVATE -static)
        elseif(MSVC)
            target_compile_options(panel_tests PRIVATE /utf-8 /EHsc)
        endif()
        add_test(NAME panel_choices COMMAND panel_tests)
    endif()
    add_executable(wallpaper_tests tests/wallpaper_tests.cpp)
    target_link_libraries(wallpaper_tests PRIVATE PadBridgeCore)
    add_test(NAME wallpaper COMMAND wallpaper_tests)
    add_executable(display_task_tests tests/display_task_tests.cpp)
    target_link_libraries(display_task_tests PRIVATE PadBridgeCore)
    add_test(NAME display_tasks COMMAND display_task_tests)
    add_executable(video_tests tests/video_tests.cpp ipad/ui/dashboard.cpp)
    target_include_directories(video_tests PRIVATE ipad/ui)
    target_link_libraries(video_tests PRIVATE PadBridgeCore)
    add_test(NAME video COMMAND video_tests)
    add_executable(transport_tests tests/transport_tests.cpp)
    target_link_libraries(transport_tests PRIVATE PadBridgeCore)
    add_test(NAME wifi_loopback COMMAND transport_tests)
    set_tests_properties(wifi_loopback PROPERTIES TIMEOUT 18)
endif()
