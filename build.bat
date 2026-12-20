@echo off
setlocal
echo Building yt-cpp with g++...
g++ -std=c++17 -O2 -Wall -Wextra -Isrc ^
    src\app_state.cpp ^
    src\audio.cpp ^
    src\auth.cpp ^
    src\downloader.cpp ^
    src\input_hud.cpp ^
    src\json_cookies.cpp ^
    src\main.cpp ^
    src\net_cdp.cpp ^
    src\player.cpp ^
    src\prefetch.cpp ^
    src\process.cpp ^
    src\queue.cpp ^
    src\tui.cpp ^
    src\utils.cpp ^
    src\winhttp_wic.cpp ^
    src\ytdlp_worker.cpp ^
    -o yt-cpp.exe ^
    -lws2_32 -lwinhttp -lwindowscodecs -lole32 -lgdi32 -lwinmm

if %ERRORLEVEL% neq 0 (
    echo Build failed!
    exit /b %ERRORLEVEL%
)
echo Build succeeded: yt-cpp.exe
