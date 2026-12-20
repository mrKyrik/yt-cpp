#include "ytdlp_worker.hpp"
#include "json_cookies.hpp"

#include <filesystem>
#include <fstream>
#include <unordered_set>
#include <utility>

PersistentYtDlpWorker g_ytdlp;

bool PersistentYtDlpWorker::ensure_started() {
    if (pp.ok && WaitForSingleObject(pp.pi.hProcess, 0) == WAIT_TIMEOUT) return true;
    kill_pipe_process(pp);
    read_buf.clear();

    const char* py_script =
        "import sys, json, shlex, itertools, yt_dlp\n"
        "sys.stdout.reconfigure(encoding='utf-8')\n"
        "class ErrLog:\n"
        "  def __init__(self): self.last=''\n"
        "  def debug(self,m): pass\n"
        "  def warning(self,m): pass\n"
        "  def error(self,m): self.last=str(m)\n"
        "def parse_auth(flag):\n"
        "  opts={}\n"
        "  if not flag: return opts\n"
        "  toks=[t.strip('\"') for t in shlex.split(flag, posix=False)]\n"
        "  i=0\n"
        "  while i<len(toks):\n"
        "    if toks[i]=='--cookies' and i+1<len(toks): opts['cookiefile']=toks[i+1]; i+=2\n"
        "    elif toks[i]=='--cookies-from-browser' and i+1<len(toks):\n"
        "      spec=toks[i+1]\n"
        "      opts['cookiesfrombrowser']=tuple(spec.split(':', 1)) if ':' in spec else (spec,)\n"
        "      i+=2\n"
        "    else: i+=1\n"
        "  return opts\n"
        "def parse_extra(args):\n"
        "  if not args: return {}\n"
        "  try:\n"
        "    _, _, _, ydl_opts = yt_dlp.parse_options(args)\n"
        "    for k in ('quiet','no_warnings','ignoreerrors','logger','outtmpl','progress_hooks','postprocessors'):\n"
        "      ydl_opts.pop(k, None)\n"
        "    return ydl_opts\n"
        "  except Exception:\n"
        "    return {}\n"
        "def fmt_dur(e):\n"
        "  ds=e.get('duration_string') or ''\n"
        "  if ds: return str(ds)\n"
        "  d=e.get('duration')\n"
        "  if isinstance(d,(int,float)) and d>0:\n"
        "    sec=int(d); h,r=divmod(sec,3600); m,s=divmod(r,60)\n"
        "    return f'{h}:{m:02d}:{s:02d}' if h else f'{m}:{s:02d}'\n"
        "  return ''\n"
        "for raw in sys.stdin:\n"
        "  raw=raw.strip()\n"
        "  if not raw: continue\n"
        "  try:\n"
        "    req=json.loads(raw)\n"
        "    op=req.get('op')\n"
        "    log=ErrLog()\n"
        "    opts={'quiet':True,'no_warnings':True,'ignoreerrors':True,'socket_timeout':10,'logger':log}\n"
        "    opts.update(parse_extra(req.get('extra_args',[])))\n"
        "    opts.update(parse_auth(req.get('auth_flag','')))\n"
        "    if op=='fetch':\n"
        "      lim=req.get('limit',0)\n"
        "      opts['extract_flat']='in_playlist'\n"
        "      opts['noplaylist']=False\n"
        "      if lim and lim>0: opts['playlistend']=lim\n"
        "      with yt_dlp.YoutubeDL(opts) as ydl:\n"
        "        ydl.save_cookies=lambda: None\n"
        "        info=ydl.extract_info(req['target'], download=False)\n"
        "      entries=(info.get('entries') if isinstance(info,dict) else None) or []\n"
        "      out=[]\n"
        "      it=itertools.islice(entries, lim) if (lim and lim>0) else entries\n"
        "      for e in it:\n"
        "        if not e or not e.get('id'): continue\n"
        "        th=e.get('thumbnail') or ''\n"
        "        if not th and e.get('thumbnails'): th=e['thumbnails'][-1].get('url','')\n"
        "        out.append([str(e.get('id','')),str(e.get('title') or '(Untitled)'),str(e.get('channel') or e.get('uploader') or e.get('extractor') or 'Media'),fmt_dur(e),str(e.get('ie_key') or ''),str(th)])\n"
        "      if not out and log.last:\n"
        "        print(json.dumps({'ok':False,'err':log.last},ensure_ascii=False),flush=True)\n"
        "      else:\n"
        "        print(json.dumps({'ok':True,'items':out},ensure_ascii=False),flush=True)\n"
        "    elif op=='meta':\n"
        "      opts['noplaylist']=True\n"
        "      with yt_dlp.YoutubeDL(opts) as ydl:\n"
        "        ydl.save_cookies=lambda: None\n"
        "        info=ydl.extract_info(req['url'], download=False)\n"
        "      if isinstance(info,dict):\n"
        "        th=info.get('thumbnail') or ''\n"
        "        if not th and info.get('thumbnails'): th=info['thumbnails'][-1].get('url','')\n"
        "        desc=str(info.get('description') or '').replace('\\r','').strip()\n"
        "        if len(desc)>4000: desc=desc[:4000]\n"
        "        tgs=info.get('tags') or []\n"
        "        tgs_str=', '.join(str(t) for t in tgs[:12])\n"
        "        ch_url=str(info.get('channel_url') or info.get('uploader_url') or '')\n"
        "        item={\n"
        "          'ok':True,\n"
        "          'id':str(info.get('id') or ''),\n"
        "          'title':str(info.get('title') or req['url']),\n"
        "          'channel':str(info.get('channel') or info.get('uploader') or info.get('extractor') or 'Media'),\n"
        "          'channel_url':ch_url,\n"
        "          'duration':fmt_dur(info),\n"
        "          'duration_sec':int(info.get('duration') or 0),\n"
        "          'thumbnail':str(th),\n"
        "          'webpage_url':str(info.get('webpage_url') or req['url']),\n"
        "          'extractor':str(info.get('extractor_key') or ''),\n"
        "          'album':str(info.get('album') or ''),\n"
        "          'artist':str(info.get('artist') or ''),\n"
        "          'track':str(info.get('track') or ''),\n"
        "          'view_count':str(info.get('view_count') if info.get('view_count') is not None else ''),\n"
        "          'like_count':str(info.get('like_count') if info.get('like_count') is not None else ''),\n"
        "          'comment_count':str(info.get('comment_count') if info.get('comment_count') is not None else ''),\n"
        "          'sub_count':str(info.get('channel_follower_count') if info.get('channel_follower_count') is not None else ''),\n"
        "          'upload_date':str(info.get('upload_date') or ''),\n"
        "          'release_year':str(info.get('release_year') or ''),\n"
        "          'tags':tgs_str,\n"
        "          'description':desc\n"
        "        }\n"
        "        print(json.dumps(item,ensure_ascii=False),flush=True)\n"
        "      else:\n"
        "        print(json.dumps({'ok':False,'err':log.last or 'Could not extract metadata'},ensure_ascii=False),flush=True)\n"
        "    elif op=='subs':\n"
        "      opts['noplaylist']=True\n"
        "      with yt_dlp.YoutubeDL(opts) as ydl:\n"
        "        ydl.save_cookies=lambda: None\n"
        "        info=ydl.extract_info(req['url'], download=False)\n"
        "      found_url=''; found_ext=''\n"
        "      if isinstance(info,dict):\n"
        "        lang=(info.get('language') or '').split('-')[0].lower()\n"
        "        pref=[lang,'en','tr'] if lang else ['en','tr']\n"
        "        for src in (info.get('subtitles') or {}, info.get('automatic_captions') or {}):\n"
        "          if found_url: break\n"
        "          keys=list(pref)+[k for k in src.keys() if k not in pref]\n"
        "          for k in keys:\n"
        "            if k not in src: continue\n"
        "            fmts=src[k] or []\n"
        "            for want in ('vtt','srt'):\n"
        "              for f in fmts:\n"
        "                if f.get('ext')==want and f.get('url'):\n"
        "                  found_url=f['url']; found_ext=want; break\n"
        "              if found_url: break\n"
        "            if found_url: break\n"
        "      print(json.dumps({'ok':bool(found_url),'url':found_url,'ext':found_ext},ensure_ascii=False),flush=True)\n"
        "    elif op=='resolve':\n"
        "      ao=req.get('audio_only',False)\n"
        "      opts['noplaylist']=True\n"
        "      if 'format' not in opts:\n"
        "        opts['format']='ba[ext=m4a]/ba/b[height<=360]/b[height<=480]/b/best' if ao else 'bv[height<=360]+ba[ext=m4a]/bv[height<=360]+ba/bv[height<=480]+ba[ext=m4a]/bv[height<=480]+ba/bv+ba/b[height<=480]/b/best'\n"
        "      if req.get('player_client'): opts['extractor_args']={'youtube':{'player_client':req['player_client']}}\n"
        "      with yt_dlp.YoutubeDL(opts) as ydl:\n"
        "        ydl.save_cookies=lambda: None\n"
        "        info=ydl.extract_info(req['url'], download=False)\n"
        "      urls=[]\n"
        "      if isinstance(info,dict):\n"
        "        if info.get('requested_formats'):\n"
        "          urls=[f.get('url','') for f in info['requested_formats'] if f.get('url')]\n"
        "        elif info.get('url'): urls=[info['url']]\n"
        "      if urls:\n"
        "        print(json.dumps({'ok':True,'urls':urls},ensure_ascii=False),flush=True)\n"
        "      else:\n"
        "        print(json.dumps({'ok':False,'err':log.last},ensure_ascii=False),flush=True)\n"
        "  except Exception as ex:\n"
        "    print(json.dumps({'ok':False,'err':str(ex)},ensure_ascii=False),flush=True)\n";

    std::filesystem::path script_path = std::filesystem::temp_directory_path() / "yt_cpp_worker.py";
    {
        std::ofstream f(script_path, std::ios::binary | std::ios::trunc);
        f << py_script;
    }
    std::string cmd = "python -u \"" + script_path.string() + "\"";
    pp = start_pipe_process(cmd, false, true, 65536);
    return pp.ok;
}

std::string PersistentYtDlpWorker::json_escape(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '\\') o += "\\\\";
        else if (c == '"') o += "\\\"";
        else if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else o.push_back(c);
    }
    return o;
}

std::string PersistentYtDlpWorker::build_extra_args_json() {
    if (g_extra_ytdlp_args.empty()) return "[]";
    std::string o = "[";
    for (size_t i = 0; i < g_extra_ytdlp_args.size(); ++i) {
        if (i > 0) o.push_back(',');
        o.push_back('"');
        o.append(json_escape(g_extra_ytdlp_args[i]));
        o.push_back('"');
    }
    o.push_back(']');
    return o;
}

std::string PersistentYtDlpWorker::send_and_recv(const std::string& json_line) {
    std::lock_guard<std::mutex> lk(mtx);
    if (!ensure_started()) return "";
    std::string payload = json_line + "\n";
    DWORD written = 0;
    if (!WriteFile(pp.hWriteIn, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr)) {
        kill_pipe_process(pp);
        return "";
    }
    char buf[4096];
    while (g_running) {
        size_t nl = read_buf.find('\n');
        if (nl != std::string::npos) {
            std::string line = read_buf.substr(0, nl);
            read_buf.erase(0, nl + 1);
            return line;
        }
        DWORD r = 0;
        if (!ReadFile(pp.hRead, buf, sizeof(buf), &r, nullptr) || r == 0) {
            kill_pipe_process(pp);
            return "";
        }
        read_buf.append(buf, r);
    }
    return "";
}

void PersistentYtDlpWorker::shutdown() {
    std::lock_guard<std::mutex> lk(mtx);
    kill_pipe_process(pp);
}

std::string PersistentYtDlpWorker::fetch_raw(const std::string& auth_flag, const std::string& target, int limit) {
    std::string req = "{\"op\":\"fetch\",\"auth_flag\":\"" + json_escape(auth_flag) +
                      "\",\"target\":\"" + json_escape(target) +
                      "\",\"limit\":" + std::to_string(limit) +
                      ",\"extra_args\":" + build_extra_args_json() + "}";
    return send_and_recv(req);
}

std::string PersistentYtDlpWorker::meta_raw(const std::string& auth_flag, const std::string& url) {
    std::string req = "{\"op\":\"meta\",\"auth_flag\":\"" + json_escape(auth_flag) +
                      "\",\"url\":\"" + json_escape(url) +
                      "\",\"extra_args\":" + build_extra_args_json() + "}";
    return send_and_recv(req);
}

std::string PersistentYtDlpWorker::subs_raw(const std::string& auth_flag, const std::string& url) {
    std::string req = "{\"op\":\"subs\",\"auth_flag\":\"" + json_escape(auth_flag) +
                      "\",\"url\":\"" + json_escape(url) +
                      "\",\"extra_args\":" + build_extra_args_json() + "}";
    return send_and_recv(req);
}

bool fetch_subtitle_url(const AuthConfig& auth, const std::string& url,
                        std::string& out_sub_url, std::string& out_ext) {
    out_sub_url.clear();
    out_ext.clear();
    if (is_direct_media_url(url)) return false;
    std::string resp = g_ytdlp.subs_raw(auth.ytdlp_flag, url);
    if (resp.find("\"ok\":true") == std::string::npos && resp.find("\"ok\": true") == std::string::npos) {
        return false;
    }
    out_sub_url = extract_json_field_str(resp, "url");
    out_ext = extract_json_field_str(resp, "ext");
    return !out_sub_url.empty();
}

std::string PersistentYtDlpWorker::resolve_raw(const std::string& auth_flag, const std::string& url, bool audio_only,
                                               const std::string& client_json) {
    std::string req = "{\"op\":\"resolve\",\"auth_flag\":\"" + json_escape(auth_flag) +
                      "\",\"url\":\"" + json_escape(url) +
                      "\",\"audio_only\":" + (audio_only ? "true" : "false") +
                      ",\"extra_args\":" + build_extra_args_json();
    if (!client_json.empty()) req += ",\"player_client\":" + client_json;
    req += "}";
    return send_and_recv(req);
}

bool fetch_video_metadata(const AuthConfig& auth, const std::string& url,
                          VideoItem& out_item, std::string& err_msg) {
    if (is_direct_media_url(url)) {
        out_item.raw_url = url;
        out_item.is_external = !is_youtube_url(url);
        out_item.is_direct_media = true;
        out_item.id = "direct_" + std::to_string(std::hash<std::string>{}(url) & 0xFFFFFF);
        size_t slash = url.find_last_of('/');
        size_t q = url.find_first_of("?#", slash == std::string::npos ? 0 : slash);
        out_item.title = (slash != std::string::npos)
                             ? url.substr(slash + 1, (q == std::string::npos ? url.size() : q) - slash - 1)
                             : url;
        if (out_item.title.empty()) out_item.title = url;
        out_item.channel = "Direct Media";
        out_item.duration = "LIVE";
        err_msg.clear();
        return true;
    }

    std::string resp = g_ytdlp.meta_raw(auth.ytdlp_flag, url);
    if (resp.empty()) {
        err_msg = "Failed to communicate with yt-dlp worker.";
        return false;
    }
    if (resp.find("\"ok\":true") == std::string::npos && resp.find("\"ok\": true") == std::string::npos) {
        err_msg = extract_json_field_str(resp, "err");
        if (err_msg.empty()) err_msg = "Could not extract metadata for URL.";
        return false;
    }

    std::string id = extract_json_field_str(resp, "id");
    std::string webpage = extract_json_field_str(resp, "webpage_url");
    std::string final_url = webpage.empty() ? url : webpage;
    bool yt = is_youtube_url(final_url);

    out_item.id = id.empty() ? ("ext_" + std::to_string(std::hash<std::string>{}(final_url) & 0xFFFFFF)) : id;
    out_item.title = extract_json_field_str(resp, "title");
    if (out_item.title.empty()) out_item.title = final_url;
    out_item.channel = extract_json_field_str(resp, "channel");
    if (out_item.channel.empty()) out_item.channel = yt ? "YouTube" : "Media";
    out_item.duration = extract_json_field_str(resp, "duration");
    if (out_item.duration.empty()) out_item.duration = "LIVE";
    out_item.thumbnail = extract_json_field_str(resp, "thumbnail");
    out_item.raw_url = yt ? "" : final_url;
    out_item.is_external = !yt;
    out_item.is_playlist = false;
    err_msg.clear();
    return true;
}

std::vector<VideoItem> fetch_videos_single(const AuthConfig& auth, const std::string& target,
                                           int limit, std::string& err_msg) {
    std::vector<VideoItem> items;
    std::string resp = g_ytdlp.fetch_raw(auth.ytdlp_flag, target, limit);
    if (!resp.empty()) {
        size_t pos = resp.find("\"items\"");
        if (pos != std::string::npos) {
            pos = resp.find('[', pos);
            if (pos != std::string::npos) {
                ++pos;
                while (pos < resp.size()) {
                    skip_ws(resp, pos);
                    if (pos >= resp.size() || resp[pos] == ']') break;
                    if (resp[pos] == ',') { ++pos; continue; }
                    if (resp[pos] != '[') { skip_json_value(resp, pos); continue; }
                    ++pos;
                    std::vector<std::string> parts;
                    while (pos < resp.size()) {
                        skip_ws(resp, pos);
                        if (pos >= resp.size() || resp[pos] == ']') { if (pos < resp.size()) ++pos; break; }
                        if (resp[pos] == ',') { ++pos; continue; }
                        std::string val;
                        if (read_json_string(resp, pos, val)) parts.push_back(std::move(val));
                        else skip_json_value(resp, pos);
                    }
                    if (parts.size() >= 6 && !parts[0].empty() && parts[0] != "NA") {
                        VideoItem v;
                        v.id = parts[0];
                        v.title = (parts[1].empty() || parts[1] == "NA") ? "(Untitled)" : parts[1];
                        v.channel = (parts[2].empty() || parts[2] == "NA") ? "YouTube Music" : parts[2];
                        v.is_playlist = looks_like_playlist_id(v.id, parts[4]);
                        v.duration = v.is_playlist ? "LIST" : ((parts[3].empty() || parts[3] == "NA") ? "LIVE" : parts[3]);
                        if (parts[5] != "NA") v.thumbnail = parts[5];
                        items.push_back(std::move(v));
                    }
                }
            }
        } else {
            err_msg = extract_json_field_str(resp, "err");
        }
    }
    return items;
}

std::vector<VideoItem> fetch_videos(const AuthConfig& auth, const std::string& target,
                                    const std::string& fallback_target, int limit,
                                    bool mark_user_playlists, std::string& err_msg) {
    auto items = fetch_videos_single(auth, target, limit, err_msg);
    if (items.empty() && !fallback_target.empty()) {
        std::string fb_err;
        items = fetch_videos_single(auth, fallback_target, limit, fb_err);
        if (items.empty() && !fb_err.empty()) err_msg = fb_err;
        else if (!items.empty()) err_msg.clear();
    }
    if (mark_user_playlists) {
        for (auto& v : items) {
            v.is_playlist = true;
            v.is_user_playlist = true;
            v.duration = "MY LIST";
        }
    }
    if (items.empty() && err_msg.empty()) {
        if (!auth.logged_in && (target.rfind(":yt", 0) == 0 || target.find("list=LM") != std::string::npos ||
                                target.find("feed/playlists") != std::string::npos)) {
            err_msg = "Sign in with Google Pop-up for personalized YouTube Music feeds. Press [/] to search.";
        } else {
            err_msg = "No items found. Press [R] to refresh or [/] to search.";
        }
    }
    return items;
}

namespace {
struct ParallelFetchTask {
    const AuthConfig* auth = nullptr;
    std::string target;
    int limit = 20;
    std::vector<VideoItem> result;
    std::string err;
};

DWORD WINAPI parallel_fetch_proc(LPVOID param) {
    auto* t = static_cast<ParallelFetchTask*>(param);
    t->result = fetch_videos_single(*t->auth, t->target, t->limit, t->err);
    return 0;
}
} // namespace

std::vector<VideoItem> fetch_music_mix_feed(const AuthConfig& auth, int seed_offset, std::string& err_msg) {
    if (!auth.logged_in) {
        return fetch_videos(auth, "ytsearch25:official music audio", "", 25, false, err_msg);
    }

    // 1. Fetch Liked Music (LM) and user playlists in parallel (higher limits for full lists).
    ParallelFetchTask liked_task{&auth, "https://music.youtube.com/playlist?list=LM", 100, {}, ""};
    ParallelFetchTask pl_task{&auth, "https://www.youtube.com/feed/playlists", 50, {}, ""};

    HANDLE th1 = CreateThread(nullptr, 0, parallel_fetch_proc, &liked_task, 0, nullptr);
    HANDLE th2 = CreateThread(nullptr, 0, parallel_fetch_proc, &pl_task, 0, nullptr);
    if (th1) { WaitForSingleObject(th1, 20000); CloseHandle(th1); }
    if (th2) { WaitForSingleObject(th2, 20000); CloseHandle(th2); }

    // Exclude system lists (WL / LL / LM) to keep only user-created playlists.
    std::vector<VideoItem> user_playlists;
    for (auto& p : pl_task.result) {
        if (p.id == "WL" || p.id == "LL" || p.id == "LM") continue;
        p.is_playlist = true;
        p.is_user_playlist = true;
        p.duration = "MY LIST";
        user_playlists.push_back(std::move(p));
    }

    // 2. Pick a seed from Liked Music (or the first user playlist) and fetch YT Music Radio recommendations.
    std::vector<VideoItem> seeds;
    for (const auto& s : liked_task.result) {
        if (!s.is_playlist && !s.id.empty()) seeds.push_back(s);
    }

    if (seeds.empty() && !user_playlists.empty()) {
        std::string tmp_err;
        auto first_pl_tracks = fetch_videos_single(auth, user_playlists[0].url(), 5, tmp_err);
        for (const auto& s : first_pl_tracks) {
            if (!s.is_playlist && !s.id.empty()) seeds.push_back(s);
        }
    }

    std::vector<VideoItem> music_recs;
    std::unordered_set<std::string> seen_ids;

    if (!seeds.empty()) {
        size_t idx = static_cast<size_t>(seed_offset) % seeds.size();
        const auto& seed = seeds[idx];
        std::string radio_err;

        // Try personal YouTube Music radio (RDAMVM) first.
        auto radio = fetch_videos_single(auth, seed.radio_url(), 28, radio_err);
        // Fall back to standard Mix radio (RD).
        if (radio.empty()) {
            std::string rd_url = "https://www.youtube.com/watch?v=" + seed.id + "&list=RD" + seed.id;
            radio = fetch_videos_single(auth, rd_url, 28, radio_err);
        }

        for (auto& r : radio) {
            if (r.is_playlist || r.id.empty()) continue;
            if (seen_ids.insert(r.id).second) {
                music_recs.push_back(std::move(r));
            }
        }

        // Top up from a second seed if the radio returned fewer than 12 tracks.
        if (music_recs.size() < 12 && seeds.size() >= 2) {
            const auto& seed2 = seeds[(idx + 1) % seeds.size()];
            std::string err2;
            auto radio2 = fetch_videos_single(auth, seed2.radio_url(), 18, err2);
            for (auto& r : radio2) {
                if (r.is_playlist || r.id.empty()) continue;
                if (seen_ids.insert(r.id).second) {
                    music_recs.push_back(std::move(r));
                }
            }
        }
    }

    // Fall back to Liked Music instead of generic :ytrec if radio yielded nothing.
    if (music_recs.empty() && !seeds.empty()) {
        for (auto& s : seeds) {
            if (seen_ids.insert(s.id).second) music_recs.push_back(s);
        }
    }

    // If the account has no liked music yet, populate via search.
    if (music_recs.empty()) {
        std::string s_err;
        music_recs = fetch_videos_single(auth, "ytsearch25:official audio music", 25, s_err);
        if (music_recs.empty() && !s_err.empty()) err_msg = s_err;
    }

    // 3. Interleave user playlists into the music recommendations.
    std::vector<VideoItem> combined;
    combined.reserve(music_recs.size() + user_playlists.size());

    size_t pl_idx = 0;
    for (size_t i = 0; i < music_recs.size(); ++i) {
        combined.push_back(std::move(music_recs[i]));
        // Place a playlist after track #3, then every 4 recommendations.
        if (pl_idx < user_playlists.size() && (i == 2 || (i > 2 && (i - 2) % 4 == 0))) {
            combined.push_back(std::move(user_playlists[pl_idx++]));
        }
    }
    while (pl_idx < user_playlists.size()) {
        combined.push_back(std::move(user_playlists[pl_idx++]));
    }

    if (combined.empty() && err_msg.empty()) {
        err_msg = "Could not load music recommendations. Press [R] to refresh or [/] to search.";
    }
    return combined;
}

bool resolve_stream(const AuthConfig& auth, const std::string& url, bool audio_only,
                    std::string& video_src, std::string& audio_src, std::string& err_msg) {
    // Direct media links (.mp4, .m3u8, .mp3, etc.) bypass yt-dlp completely.
    if (is_direct_media_url(url)) {
        video_src = audio_only ? "" : url;
        audio_src = url;
        err_msg.clear();
        return true;
    }

    auto parse_urls = [](const std::string& resp, std::vector<std::string>& out_urls) {
        size_t pos = resp.find("\"urls\"");
        if (pos == std::string::npos) return;
        pos = resp.find('[', pos);
        if (pos == std::string::npos) return;
        ++pos;
        while (pos < resp.size()) {
            skip_ws(resp, pos);
            if (pos >= resp.size() || resp[pos] == ']') break;
            if (resp[pos] == ',') { ++pos; continue; }
            std::string u;
            if (read_json_string(resp, pos, u) && !u.empty()) out_urls.push_back(std::move(u));
            else skip_json_value(resp, pos);
        }
    };

    std::vector<std::pair<std::string, std::string>> attempts;
    attempts.push_back({auth.ytdlp_flag, ""});
    // Only apply YouTube-specific player_client fallbacks for YouTube URLs.
    if (is_youtube_url(url)) {
        if (!auth.ytdlp_flag.empty()) {
            attempts.push_back({auth.ytdlp_flag, "[\"tv\",\"web_safari\"]"});
        }
        attempts.push_back({"", "[\"android_vr\"]"});
    }

    std::string last_err;
    for (const auto& [aflag, client_json] : attempts) {
        if (!g_running) return false;
        std::string resp = g_ytdlp.resolve_raw(aflag, url, audio_only, client_json);
        std::vector<std::string> urls;
        parse_urls(resp, urls);
        if (!urls.empty()) {
            if (audio_only) {
                video_src.clear();
                audio_src = urls.back();
            } else {
                video_src = urls[0];
                audio_src = (urls.size() >= 2) ? urls[1] : urls[0];
            }
            err_msg.clear();
            return true;
        }
        std::string e = extract_json_field_str(resp, "err");
        if (!e.empty()) last_err = e;
    }

    err_msg = last_err;
    return false;
}
