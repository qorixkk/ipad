cmake_minimum_required(VERSION 3.20)
project(PadBridgeCpp VERSION 0.4.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_definitions(-DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_WIN32_WINNT=0x0A00)

set(PADBRIDGE_SOURCES
    src/main.cpp
    src/json.cpp
    src/plist.cpp
    src/protocol.cpp
    src/annexb.cpp
    src/usbmux.cpp
    src/mdns.cpp
    src/transport.cpp
    src/capture.cpp
    src/encoder.cpp
    src/virtual_display.cpp
    src/input.cpp
    src/config.cpp
    src/session.cpp
    src/ui.cpp
)

if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/app.rc")
    list(APPEND PADBRIDGE_SOURCES src/app.rc)
endif()

add_executable(PadBridge WIN32 ${PADBRIDGE_SOURCES})

target_include_directories(PadBridge PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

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
