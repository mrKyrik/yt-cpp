#pragma once

#include "app_state.hpp"
#include "input_hud.hpp"
#include "queue.hpp"

PlayResult play_video(const AuthConfig& auth, PlaybackContext& ctx, int target_fps = 30);
PlayResult play_audio_cover(const AuthConfig& auth, PlaybackContext& ctx);
