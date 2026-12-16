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
    ipad/virtual_display/virtual_display.cpp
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

add_executable(PadBridge WIN32
    ipad/main.cpp
    ui/ui.cpp
    ui/app.rc
)
target_include_directories(PadBridge PRIVATE ui)
target_link_libraries(PadBridge PRIVATE PadBridgeCore gdiplus comctl32 dwmapi)

if(MINGW)
    target_compile_options(PadBridgeCore PUBLIC -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -O2)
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
    wintrust
    crypt32
)
