cmake_minimum_required(VERSION 3.20)
project(PadBridgeCpp VERSION 0.4.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_definitions(-DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_WIN32_WINNT=0x0A00)

set(PADBRIDGE_SOURCES
    ipad/main.cpp
    ipad/json/json.cpp
    ipad/plist/plist.cpp
    ipad/protocol/protocol.cpp
    ipad/annexb/annexb.cpp
    ipad/usbmux/usbmux.cpp
    ipad/mdns/mdns.cpp
    ipad/transport/transport.cpp
    ipad/capture/capture.cpp
    ipad/encoder/encoder.cpp
    ipad/virtual_disaply/virtual_display.cpp
    ipad/input/input.cpp
    ipad/config/config.cpp
    ipad/session/session.cpp
    ipad/ui/ui.cpp
)

if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ipad/app.rc")
    list(APPEND PADBRIDGE_SOURCES ipad/app.rc)
endif()

add_executable(PadBridge WIN32 ${PADBRIDGE_SOURCES})

foreach(source IN LISTS PADBRIDGE_SOURCES)
    get_filename_component(source_dir "${source}" DIRECTORY)
    target_include_directories(PadBridge PRIVATE "${source_dir}")
endforeach()

if(MINGW)
    target_compile_options(PadBridge PRIVATE -Wall -Wextra -Wno-unused-parameter -O2 -municode)
    target_link_options(PadBridge PRIVATE -static -static-libgcc -static-libstdc++ -municode)
elseif(MSVC)
    target_compile_options(PadBridge PRIVATE /W4 /utf-8 /O2 /EHsc)
endif()

target_link_libraries(PadBridge PRIVATE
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
    comctl32
    advapi32
    setupapi
    cfgmgr32
    newdev
    dwmapi
    shlwapi
    winhttp
    bcrypt
)
