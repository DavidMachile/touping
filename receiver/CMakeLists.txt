cmake_minimum_required(VERSION 3.21)
project(touping-receiver LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Network)

# 源码里全是 UTF-8 的中文字符串字面量（[recv] 正在监听... 之类）。
# MSVC 默认按系统代码页（中文 Windows 是 GBK/936）解析无 BOM 的源码，
# 会把 UTF-8 字节读成乱码 → 报 C2001「常量中有换行符」或 C4819 警告。
# /utf-8 明确告诉 MSVC 源码和执行字符集都是 UTF-8，必须加。
if(MSVC)
    add_compile_options(/utf-8)
endif()

# ─────────────────────────────────────────────────────────────────────
# FFmpeg 的定位方式在两个平台上完全不同：
#   macOS / Linux  pkg-config（Homebrew 的 ffmpeg 带 .pc 文件）
#   Windows        Windows 的 FFmpeg 发行包**不带** .pc 文件，pkg-config 一般
#                  也没装，所以只能手工找头文件和库。
# 两条路都收敛到一个 TouPingFFmpeg 目标上，下面的代码就不用关心平台差异了。
# ─────────────────────────────────────────────────────────────────────
if(WIN32)
    set(FFMPEG_ROOT "$ENV{FFMPEG_ROOT}" CACHE PATH
        "FFmpeg 根目录（解压 dev 包后得到，里面应有 include/ 和 lib/）")

    find_path(FFMPEG_INCLUDE_DIR
        NAMES libavcodec/avcodec.h
        HINTS "${FFMPEG_ROOT}/include"
        REQUIRED)

    find_library(FFMPEG_AVFORMAT_LIB NAMES avformat HINTS "${FFMPEG_ROOT}/lib" REQUIRED)
    find_library(FFMPEG_AVCODEC_LIB  NAMES avcodec  HINTS "${FFMPEG_ROOT}/lib" REQUIRED)
    find_library(FFMPEG_AVUTIL_LIB   NAMES avutil   HINTS "${FFMPEG_ROOT}/lib" REQUIRED)
    find_library(FFMPEG_SWSCALE_LIB  NAMES swscale  HINTS "${FFMPEG_ROOT}/lib" REQUIRED)

    add_library(TouPingFFmpeg INTERFACE)
    target_include_directories(TouPingFFmpeg INTERFACE "${FFMPEG_INCLUDE_DIR}")
    target_link_libraries(TouPingFFmpeg INTERFACE
        "${FFMPEG_AVFORMAT_LIB}" "${FFMPEG_AVCODEC_LIB}"
        "${FFMPEG_AVUTIL_LIB}"   "${FFMPEG_SWSCALE_LIB}")
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
        libavformat libavcodec libavutil libswscale)
    add_library(TouPingFFmpeg INTERFACE)
    target_link_libraries(TouPingFFmpeg INTERFACE PkgConfig::FFMPEG)
endif()

# ─────────────────────────────────────────────────────────────────────
# 复用 M1a 已经验证过的模块：计时仪表、硬件后端抽象、上屏控件。
#
# 暂时用相对路径跨目录引用，避免复制一份出来产生两条会各自漂移的分支。
# 等接收端稳定了，再把这三个模块提到顶层 shared/ 目录。
# ─────────────────────────────────────────────────────────────────────
set(M1A_SRC "${CMAKE_CURRENT_SOURCE_DIR}/../m1a/src")

# 跨目录引用很脆：少了目录、或者拷到 Windows 时只拷了 receiver/，
# 报错会是一堆「找不到 FrameStats.h」的编译错误，看不出真正原因。这里提前说清楚。
if(NOT EXISTS "${M1A_SRC}/FrameStats.h")
    message(FATAL_ERROR
        "找不到 ${M1A_SRC}/FrameStats.h\n"
        "receiver/ 复用了 m1a/src 下的三个模块（FrameStats / HwBackend / VideoWidget），\n"
        "所以拷贝到别的机器时必须保持这个目录结构：\n"
        "    <某个目录>/receiver/\n"
        "    <某个目录>/m1a/src/\n"
        "之所以用引用而不是复制，是为了避免两份代码各自演化。")
endif()

set(SHARED_SRC
    "${M1A_SRC}/FrameStats.h"    "${M1A_SRC}/FrameStats.cpp"
    "${M1A_SRC}/HwBackend.h"     "${M1A_SRC}/HwBackend.cpp"
    "${M1A_SRC}/VideoWidget.h"   "${M1A_SRC}/VideoWidget.cpp"
    # VideoWidget.cpp 的 paintEvent 里引用了 VideoSource::frameConsumed()
    #（setSource 那条分支），即使接收端从不调用 setSource()，链接器也需要这个符号。
    # 所以把 VideoSource.cpp 一并编进来 —— 它没有额外的依赖，FFmpeg 已经链接了。
    "${M1A_SRC}/VideoSource.h"   "${M1A_SRC}/VideoSource.cpp"
)
if(APPLE)
    list(APPEND SHARED_SRC
        "${M1A_SRC}/HwBackendVideoToolbox.h"
        "${M1A_SRC}/HwBackendVideoToolbox.cpp")
endif()

add_executable(touping-receiver
    src/main.cpp
    src/Protocol.h
    src/LocalAddresses.h
    src/LocalAddresses.cpp
    src/TcpVideoSource.h
    src/TcpVideoSource.cpp
    ${SHARED_SRC}
)
target_include_directories(touping-receiver PRIVATE src "${M1A_SRC}")
target_link_libraries(touping-receiver PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network TouPingFFmpeg)

# ─────────────────────────────────────────────────────────────────────
# 本机测试发送端：读一个 mp4，按协议发给接收端。
#
# 存在的意义：在不依赖任何手机的情况下，形成一条完整的端到端链路。
# 手机端（iOS/安卓）写好后，用同一套协议对同一个接收端，行为可对照。
# ─────────────────────────────────────────────────────────────────────
add_executable(testsender
    tools/testsender.cpp
    src/Protocol.h
)
target_include_directories(testsender PRIVATE src)
target_link_libraries(testsender PRIVATE
    Qt6::Core Qt6::Network TouPingFFmpeg)
