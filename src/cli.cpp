#include "cli.hpp"
#include "app_state.hpp"
#include "utils.hpp"

#include <cctype>
#include <cstdio>

namespace {

bool is_valid_yt_id(const std::string& s) {
    if (s.size() != 11) return false;
    for (char c : s) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_') return false;
    }
    return true;
}

std::string extract_yt_id_from_url(const std::string& url) {
    // Handle youtu.be/<id>
    size_t p = url.find("youtu.be/");
    if (p != std::string::npos) {
        size_t s = p + 9;
        if (s + 11 <= url.size()) {
            std::string cand = url.substr(s, 11);
            if (is_valid_yt_id(cand)) return cand;
        }
    }
    // Handle ?v=<id> or &v=<id>
    for (const char* key : {"?v=", "&v="}) {
        p = url.find(key);
        if (p != std::string::npos && p + 3 + 11 <= url.size()) {
            std::string cand = url.substr(p + 3, 11);
            if (is_valid_yt_id(cand)) return cand;
        }
    }
    // Handle /shorts/<id> or /embed/<id> or /live/<id>
    for (const char* seg : {"/shorts/", "/embed/", "/live/"}) {
        p = url.find(seg);
        if (p != std::string::npos) {
            size_t len = std::char_traits<char>::length(seg);
            if (p + len + 11 <= url.size()) {
                std::string cand = url.substr(p + len, 11);
                if (is_valid_yt_id(cand)) return cand;
            }
        }
    }
    return "";
}

bool match_flag_value(int argc, char* argv[], int& i,
                      const char* short_flag, const char* long_flag,
                      std::string& out_val, std::string& err) {
    std::string cur = argv[i];
    if ((short_flag && cur == short_flag) || (long_flag && cur == long_flag)) {
        if (i + 1 >= argc) {
            err = "Missing value for option: " + cur;
            return true;
        }
        out_val = argv[++i];
        return true;
    }
    if (long_flag) {
        std::string prefix = std::string(long_flag) + "=";
        if (cur.rfind(prefix, 0) == 0) {
            out_val = cur.substr(prefix.size());
            if (out_val.empty()) {
                err = "Missing value for option: " + cur;
            }
            return true;
        }
    }
    return false;
}

bool looks_like_url_or_yt_id(const std::string& s) {
    std::string low = to_lower_ascii(s);
    if (low.rfind("http://", 0) == 0 || low.rfind("https://", 0) == 0) return true;
    return is_valid_yt_id(s);
}

} // namespace

TargetInfo classify_input_target(const std::string& input) {
    TargetInfo info;
    if (input.empty()) return info;

    std::string low = to_lower_ascii(input);
    if (is_valid_yt_id(input)) {
        info.id = input;
        info.url = "https://www.youtube.com/watch?v=" + input;
        info.is_youtube = true;
        info.valid = true;
        return info;
    }

    if (low.rfind("http://", 0) == 0 || low.rfind("https://", 0) == 0) {
        info.url = input;
        info.valid = true;
        if (is_youtube_url(input)) {
            info.is_youtube = true;
            info.id = extract_yt_id_from_url(input);
        } else {
            info.is_direct_media = is_direct_media_url(input);
        }
        return info;
    }

    return info;
}

CliOptions parse_cli_args(int argc, char* argv[]) {
    CliOptions opts;
    bool list_formats = false;
    bool dump_json = false;
    bool download_requested = false;
    bool radio_requested = false;
    std::string positional_target;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        std::string low = to_lower_ascii(arg);

        if (arg == "--") {
            // Everything after '--' is passed straight through to yt-dlp.
            for (int j = i + 1; j < argc; ++j) {
                opts.extra_ytdlp_args.push_back(argv[j]);
            }
            break;
        }

        if (arg == "-h" || low == "--help" || low == "help") {
            opts.mode = CliMode::Help;
            return opts;
        }
        if (arg == "-v" || low == "--version" || low == "version") {
            opts.mode = CliMode::Version;
            return opts;
        }
        if (arg == "-u" || low == "--update" || low == "update") {
            opts.mode = CliMode::Update;
            return opts;
        }
        if (low == "--check-deps") {
            opts.mode = CliMode::CheckDeps;
            return opts;
        }

        if (arg == "-m" || low == "--music" || low == "music") {
            opts.music_mode = true;
            continue;
        }
        if (arg == "-a" || low == "--audio") {
            opts.audio_only = true;
            continue;
        }
        if (low == "--now") {
            opts.download_now = true;
            continue;
        }
        if (low == "--guest" || low == "--no-auth") {
            opts.guest_mode = true;
            continue;
        }
        if (low == "--write-subs") {
            opts.write_subs = true;
            opts.extra_ytdlp_args.push_back("--write-subs");
            continue;
        }
        if (arg == "-F" || low == "--list-formats") {
            list_formats = true;
            continue;
        }
        if (arg == "-j" || low == "--dump-json") {
            dump_json = true;
            continue;
        }

        std::string val;
        if (match_flag_value(argc, argv, i, nullptr, "--url", val, opts.error)) {
            if (!opts.error.empty()) return opts;
            opts.target = val;
            continue;
        }
        if (match_flag_value(argc, argv, i, "-d", "--download", val, opts.error)) {
            if (!opts.error.empty()) return opts;
            download_requested = true;
            if (!looks_like_url_or_yt_id(val)) {
                opts.error = "Invalid URL or video ID for -d/--download: " + val;
                return opts;
            }
            opts.target = val;
            continue;
        }
        if (match_flag_value(argc, argv, i, "-f", "--format", val, opts.error)) {
            if (!opts.error.empty()) return opts;
            opts.format_spec = val;
            continue;
        }
        if (match_flag_value(argc, argv, i, "-o", "--output", val, opts.error)) {
            if (!opts.error.empty()) return opts;
            opts.output_dir = val;
            continue;
        }
        if (match_flag_value(argc, argv, i, "-s", "--search", val, opts.error)) {
            if (!opts.error.empty()) return opts;
            opts.search_query = val;
            continue;
        }
        if (match_flag_value(argc, argv, i, nullptr, "--radio", val, opts.error)) {
            if (!opts.error.empty()) return opts;
            radio_requested = true;
            opts.target = val;
            continue;
        }
        if (match_flag_value(argc, argv, i, nullptr, "--cookies", val, opts.error)) {
            if (!opts.error.empty()) return opts;
            opts.cookies_file = val;
            continue;
        }
        if (match_flag_value(argc, argv, i, nullptr, "--cookies-from-browser", val, opts.error) ||
            match_flag_value(argc, argv, i, nullptr, "--browser", val, opts.error)) {
            if (!opts.error.empty()) return opts;
            opts.cookies_browser = val;
            continue;
        }
        if (match_flag_value(argc, argv, i, nullptr, "--proxy", val, opts.error)) {
            if (!opts.error.empty()) return opts;
            opts.extra_ytdlp_args.push_back("--proxy");
            opts.extra_ytdlp_args.push_back(val);
            continue;
        }
        if (match_flag_value(argc, argv, i, nullptr, "--referer", val, opts.error)) {
            if (!opts.error.empty()) return opts;
            opts.extra_ytdlp_args.push_back("--referer");
            opts.extra_ytdlp_args.push_back(val);
            continue;
        }
        if (match_flag_value(argc, argv, i, nullptr, "--user-agent", val, opts.error)) {
            if (!opts.error.empty()) return opts;
            opts.extra_ytdlp_args.push_back("--user-agent");
            opts.extra_ytdlp_args.push_back(val);
            continue;
        }
        if (match_flag_value(argc, argv, i, nullptr, "--add-header", val, opts.error)) {
            if (!opts.error.empty()) return opts;
            opts.extra_ytdlp_args.push_back("--add-header");
            opts.extra_ytdlp_args.push_back(val);
            continue;
        }
        if (match_flag_value(argc, argv, i, nullptr, "--limit-rate", val, opts.error)) {
            if (!opts.error.empty()) return opts;
            opts.extra_ytdlp_args.push_back("--limit-rate");
            opts.extra_ytdlp_args.push_back(val);
            continue;
        }
        if (match_flag_value(argc, argv, i, nullptr, "--sub-langs", val, opts.error)) {
            if (!opts.error.empty()) return opts;
            opts.sub_langs = val;
            opts.extra_ytdlp_args.push_back("--sub-langs");
            opts.extra_ytdlp_args.push_back(val);
            continue;
        }
        if (match_flag_value(argc, argv, i, nullptr, "--ytdlp-arg", val, opts.error)) {
            if (!opts.error.empty()) return opts;
            opts.extra_ytdlp_args.push_back(val);
            continue;
        }

        if (!arg.empty() && arg[0] == '-') {
            opts.error = "Unknown option: " + arg + "\nRun 'yt-cpp --help' for usage.";
            return opts;
        }

        if (positional_target.empty() && looks_like_url_or_yt_id(arg)) {
            positional_target = arg;
        } else {
            opts.error = "Unexpected argument: " + arg + "\nRun 'yt-cpp --help' for usage.";
            return opts;
        }
    }

    if (opts.target.empty() && !positional_target.empty()) {
        opts.target = positional_target;
    }

    if (list_formats) {
        if (opts.target.empty()) {
            opts.error = "Option -F/--list-formats requires a URL or video ID.";
            return opts;
        }
        opts.mode = CliMode::ListFormats;
        return opts;
    }
    if (dump_json) {
        if (opts.target.empty()) {
            opts.error = "Option -j/--dump-json requires a URL or video ID.";
            return opts;
        }
        opts.mode = CliMode::DumpJson;
        return opts;
    }
    if (download_requested) {
        opts.mode = opts.download_now ? CliMode::DownloadNow : CliMode::DownloadPanel;
        return opts;
    }
    if (radio_requested) {
        opts.mode = CliMode::Radio;
        return opts;
    }
    if (!opts.search_query.empty()) {
        opts.mode = CliMode::Search;
        return opts;
    }
    if (!opts.target.empty()) {
        opts.mode = CliMode::PlayUrl;
        return opts;
    }

    opts.mode = CliMode::Interactive;
    return opts;
}

void print_cli_help() {
    std::printf(
        "yt-cpp %s — Windows terminal player & downloader for YouTube and yt-dlp sites\n"
        "\n"
        "USAGE:\n"
        "  yt-cpp [OPTIONS] [URL|VIDEO_ID] [-- <extra yt-dlp args>]\n"
        "\n"
        "GENERAL:\n"
        "  -h, --help                      Show this help message and exit\n"
        "  -v, --version                   Show yt-cpp version, dependencies, and latest GitHub version\n"
        "  -u, --update                    Update yt-cpp to the latest GitHub Release (SHA-256 verified)\n"
        "      --check-deps                Check python, yt-dlp, ffmpeg, libmpv, and Chromium status\n"
        "\n"
        "PLAYBACK & BROWSING:\n"
        "  -m, --music                     Launch in YouTube Music mode\n"
        "      --url <url|id>              Play any YouTube/yt-dlp URL, video ID, or direct media URL\n"
        "  -a, --audio                     Play in Audio + Cover mode (or default to audio preset with -d)\n"
        "  -s, --search <query>            Launch directly into search results\n"
        "      --radio <url|id>            Start radio feed from a YouTube video URL/ID\n"
        "\n"
        "DOWNLOAD & INSPECTION:\n"
        "  -d, --download <url|id>         Open the interactive download panel for a URL/video ID\n"
        "  -f, --format <preset|selector>  Preset (mp3-320, mp3-192, m4a, flac, 1080p, 720p, 480p, best)\n"
        "                                  or raw yt-dlp format selector (e.g. \"bv*[height<=720]+ba/b\")\n"
        "      --now                       Download directly in the terminal (no TUI) and exit\n"
        "  -o, --output <dir>              Output directory for downloads (default: ./downloads)\n"
        "  -F, --list-formats              List available formats via yt-dlp -F and exit\n"
        "  -j, --dump-json                 Dump extracted metadata JSON via yt-dlp -j and exit\n"
        "\n"
        "AUTHENTICATION & MULTI-SITE OPTIONS:\n"
        "      --cookies <path>            Use a Netscape cookies.txt file for any platform\n"
        "      --cookies-from-browser <b>  Read cookies from browser (e.g. firefox, chrome:Profile 1)\n"
        "      --guest                     Skip login screen and start in guest mode\n"
        "      --proxy <url>               Pass --proxy to yt-dlp (HTTP/SOCKS5)\n"
        "      --referer <url>             Pass --referer header to yt-dlp\n"
        "      --user-agent <ua>           Pass --user-agent header to yt-dlp\n"
        "      --add-header <K:V>          Pass custom HTTP header to yt-dlp (repeatable)\n"
        "      --limit-rate <rate>         Pass --limit-rate to yt-dlp (e.g. 2M, 500K)\n"
        "      --write-subs                Download subtitles (use with --sub-langs)\n"
        "      --sub-langs <langs>         Subtitle languages (e.g. en,tr)\n"
        "      --ytdlp-arg <arg>           Pass a raw extra argument to yt-dlp (repeatable)\n"
        "  -- <args...>                    Forward all remaining arguments verbatim to yt-dlp\n"
        "\n"
        "EXAMPLES:\n"
        "  yt-cpp -m                                     Open YouTube Music mode\n"
        "  yt-cpp \"https://youtu.be/dQw4w9WgXcQ\"         Play video directly\n"
        "  yt-cpp \"https://youtu.be/dQw4w9WgXcQ\" -a      Play audio + cover art\n"
        "  yt-cpp -d \"https://youtu.be/dQw4w9WgXcQ\"      Open download panel for video\n"
        "  yt-cpp -d dQw4w9WgXcQ -f mp3-320 --now        Headless MP3 download in terminal\n"
        "  yt-cpp --cookies site.txt \"https://vimeo.com/123456\"\n"
        "  yt-cpp --cookies-from-browser firefox \"https://example.com/video\" -- --geo-bypass\n"
        "  yt-cpp -F \"https://www.youtube.com/watch?v=dQw4w9WgXcQ\"\n"
        "  yt-cpp -v                                     Check version & dependencies\n"
        "  yt-cpp -u                                     Update to latest GitHub release\n",
        kVersion.c_str());
    std::fflush(stdout);
}
