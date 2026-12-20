#pragma once

#include <chrono>
#include <cstdint>
#include <string>

enum class PlayResult { Finished, Stopped, Next, Prev, StartRadio, JumpTo, ToggleMode, OpenChannel, OpenAlbum };

enum class PlaybackAction {
    None,
    Stopped,
    Next,
    Prev,
    StartRadio,
    SeekBack,
    SeekFwd,
    VolUp,
    VolDown,
    Mute,
    ShowHud,
    TogglePause,
    ToggleMode,
    ToggleQueue,
    QueueUp,
    QueueDown,
    QueueMoveUp,
    QueueMoveDown,
    QueueMoveToggle,
    QueueRemove,
    QueueJump,
    ToggleDownload,
    DlUp,
    DlDown,
    DlConfirm,
    ToggleInfo,
    ToggleAddQueue,
    LyricsSyncBack,
    LyricsSyncFwd
};

PlaybackAction poll_playback_action(bool queue_open, bool dl_open = false);

enum class BottomHudKind { None, Volume, Timeline };

struct PlaybackHud {
    BottomHudKind bottom_kind = BottomHudKind::None;
    std::chrono::steady_clock::time_point bottom_until{};
    std::chrono::steady_clock::time_point bottom_start{};

    int seek_side = 0;       // -1 = left, +1 = right, 0 = none
    int seek_accum_sec = 0;  // Accumulated seek offset (-5, -10, +15, etc.)
    std::chrono::steady_clock::time_point seek_until{};
    std::chrono::steady_clock::time_point seek_start{};

    void trigger_volume(std::chrono::steady_clock::time_point now);
    void trigger_timeline(std::chrono::steady_clock::time_point now);
    void trigger_seek(int delta_sec, std::chrono::steady_clock::time_point now);
    bool bottom_active(std::chrono::steady_clock::time_point now) const;
    bool seek_active(std::chrono::steady_clock::time_point now) const;
    bool any_active(std::chrono::steady_clock::time_point now) const;
    static float calc_fade(std::chrono::steady_clock::time_point now,
                           std::chrono::steady_clock::time_point until);
};

void append_fg(std::string& s, uint8_t r, uint8_t g, uint8_t b);
void append_bg(std::string& s, uint8_t r, uint8_t g, uint8_t b);
uint8_t blend_u8(uint8_t bg, uint8_t fg, float a);

// 3-tier adaptive high-contrast OSD renderer (Volume/Timeline bottom bar + side ±5s seek overlay).
void draw_playback_osd(std::string& ui, int cols, int rows,
                       const PlaybackHud& hud, double cur_sec, double total_sec,
                       int pending_seek_delta, std::chrono::steady_clock::time_point now,
                       bool is_paused = false);

// Full-screen animated loading card with spinner and sliding neon progress bar.
void draw_animated_loader(const std::string& stage, const std::string& title,
                          const std::string& subtitle, const std::string& hint,
                          bool music_theme, std::chrono::steady_clock::time_point since_tp);
