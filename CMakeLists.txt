cmake_minimum_required(VERSION 3.16)
project(yt-cpp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT WIN32)
    message(FATAL_ERROR "yt-cpp currently targets Windows (Winsock2, WinHTTP, WIC, GDI, waveOut).")
endif()

add_executable(yt-cpp
    src/app_state.cpp
    src/audio.cpp
    src/auth.cpp
    src/downloader.cpp
    src/input_hud.cpp
    src/json_cookies.cpp
    src/main.cpp
    src/net_cdp.cpp
    src/player.cpp
    src/prefetch.cpp
    src/process.cpp
    src/queue.cpp
    src/tui.cpp
    src/utils.cpp
    src/winhttp_wic.cpp
    src/ytdlp_worker.cpp
)

target_include_directories(yt-cpp PRIVATE src)

if(MSVC)
    target_compile_options(yt-cpp PRIVATE /W4 /utf-8 /O2)
else()
    target_compile_options(yt-cpp PRIVATE -O2 -Wall -Wextra)
endif()

target_link_libraries(yt-cpp PRIVATE
    ws2_32
    winhttp
    windowscodecs
    ole32
    gdi32
    winmm
)
