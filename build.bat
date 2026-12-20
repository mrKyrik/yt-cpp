@echo off
setlocal
echo Building yt-cpp 0.4.0 with g++...
g++ -std=c++17 -O2 -Wall -Wextra -Isrc ^
    -DYT_CPP_VERSION=\"0.4.0\" -DYT_CPP_REPO=\"mrKyrik/yt-cpp\" ^
    src\app_state.cpp ^
    src\audio.cpp ^
    src\auth.cpp ^
    src\cli.cpp ^
    src\cli_updater.cpp ^
    src\downloader.cpp ^
    src\input_hud.cpp ^
    src\json_cookies.cpp ^
    src\lyrics_info.cpp ^
    src\main.cpp ^
    src\net_cdp.cpp ^
    src\overlays.cpp ^
    src\player.cpp ^
    src\prefetch.cpp ^
    src\process.cpp ^
    src\queue.cpp ^
    src\tui.cpp ^
    src\utils.cpp ^
    src\winhttp_wic.cpp ^
    src\ytdlp_worker.cpp ^
    -o yt-cpp.exe ^
    -lws2_32 -lwinhttp -lwindowscodecs -lole32 -lgdi32 -lwinmm -lbcrypt -lshell32

if %ERRORLEVEL% neq 0 (
    echo Build failed!
    exit /b %ERRORLEVEL%
)
echo Build succeeded: yt-cpp.exe
