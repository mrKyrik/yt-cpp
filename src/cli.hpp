#pragma once

#include <string>
#include <vector>

enum class CliMode {
    Interactive,
    Help,
    Version,
    Update,
    CheckDeps,
    PlayUrl,
    DownloadPanel,
    DownloadNow,
    Search,
    Radio,
    ListFormats,
    DumpJson
};

struct CliOptions {
    CliMode mode = CliMode::Interactive;
    bool music_mode = false;
    bool audio_only = false;
    bool download_now = false;
    bool guest_mode = false;
    bool write_subs = false;

    std::string target;            // URL or YouTube video ID.
    std::string search_query;
    std::string format_spec;       // Friendly preset name OR raw yt-dlp format selector.
    std::string output_dir;        // Optional override for downloads folder.
    std::string cookies_file;      // Netscape cookies.txt for any platform.
    std::string cookies_browser;   // Browser spec for yt-dlp (e.g. "firefox", "chrome:Profile 1").
    std::string sub_langs;
    std::vector<std::string> extra_ytdlp_args;

    std::string error;
};

struct TargetInfo {
    std::string url;
    std::string id;
    bool valid = false;
    bool is_youtube = false;
    bool is_direct_media = false;
};

CliOptions parse_cli_args(int argc, char* argv[]);
void print_cli_help();
TargetInfo classify_input_target(const std::string& input);
