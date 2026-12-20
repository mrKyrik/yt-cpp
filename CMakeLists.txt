cmake_minimum_required(VERSION 3.16)
project(yt-cpp VERSION 0.4.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT WIN32)
    message(FATAL_ERROR "yt-cpp currently targets Windows (Winsock2, WinHTTP, WIC, GDI, waveOut).")
endif()

option(YT_CPP_STATIC_CRT "Link MSVC runtime statically for standalone release binaries" OFF)

if(MSVC AND YT_CPP_STATIC_CRT)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

add_executable(yt-cpp
    src/app_state.cpp
    src/audio.cpp
    src/auth.cpp
    src/cli.cpp
    src/cli_updater.cpp
    src/downloader.cpp
    src/input_hud.cpp
    src/json_cookies.cpp
    src/lyrics_info.cpp
    src/main.cpp
    src/net_cdp.cpp
    src/overlays.cpp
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

target_compile_definitions(yt-cpp PRIVATE
    YT_CPP_VERSION="${PROJECT_VERSION}"
    YT_CPP_REPO="mrKyrik/yt-cpp"
)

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
    bcrypt
    shell32
)
