cmake_minimum_required(VERSION 3.21)
project(BubbleLinkVCam LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static CRT: the DLL is loaded into the Frame Server service, which must not depend on
# a VC++ redistributable being installed.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
add_compile_options(/W4 /permissive- /utf-8)

add_library(BubbleLinkVCam SHARED
    vcam/dllmain.cpp
    vcam/Activator.cpp
    vcam/MediaSource.cpp
    vcam/MediaStream.cpp
    vcam/FrameSource.cpp
    vcam/vcam.def)
target_include_directories(BubbleLinkVCam PRIVATE include)
target_link_libraries(BubbleLinkVCam PRIVATE mfplat mfuuid advapi32 ole32)

add_library(BubbleLinkNative SHARED
    media/decoder.cpp
    media/convert.cpp
    media/camera_feed.cpp
    media/virtual_camera.cpp
    media/mdns.cpp)
target_include_directories(BubbleLinkNative PRIVATE include)
target_compile_definitions(BubbleLinkNative PRIVATE BUBBLELINK_NATIVE_EXPORTS)
target_link_libraries(BubbleLinkNative PRIVATE mfplat mfuuid mfsensorgroup wmcodecdspuuid ole32 dnsapi d3d11 dxgi)

add_executable(vcamhost host/vcamhost.cpp)
target_include_directories(vcamhost PRIVATE include)
target_link_libraries(vcamhost PRIVATE mfplat mf mfuuid mfreadwrite mfsensorgroup ole32)
