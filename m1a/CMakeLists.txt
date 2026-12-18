cmake_minimum_required(VERSION 3.21)
project(m1a LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
# 给 clangd 用，否则编辑器解析不了 Qt / FFmpeg 的头文件路径。
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# 阶梯 1 只需要 Core/Gui/Widgets。
# 阶梯 3 若走 Qt RHI 路线，届时在这里补 Quick / ShaderTools。
find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets)

find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
    libavformat libavcodec libavutil libswscale)

add_executable(m1a
    src/main.cpp
    src/FrameStats.h    src/FrameStats.cpp
    src/HwBackend.h     src/HwBackend.cpp
    src/VideoSource.h   src/VideoSource.cpp
    src/VideoWidget.h   src/VideoWidget.cpp
)

# 硬件后端按平台编译。
# M1b 只需在这里加一个 WIN32 分支接入 HwBackendD3D11.cpp。
if(APPLE)
    target_sources(m1a PRIVATE
        src/HwBackendVideoToolbox.h
        src/HwBackendVideoToolbox.cpp
    )
endif()

target_include_directories(m1a PRIVATE src)

target_link_libraries(m1a PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets
    PkgConfig::FFMPEG
)

# FFmpeg 7/8 的 swscale 旧接口会报 deprecation 警告，先不屏蔽——
# 警告本身是有用信号，等真的要迁 sws_scale_frame 时再处理。
