#include "player.h"

#include <BaseTsd.h>
typedef SSIZE_T ssize_t;  // libVLC headers expect POSIX ssize_t
#include <vlc/vlc.h>

#include <cstdio>

#include "http.h"
#include "util.h"

namespace iptv {

void Player::Shutdown() {
    if (mp_) {
        auto* em = libvlc_media_player_event_manager(mp_);
        for (auto t : {libvlc_MediaPlayerPlaying, libvlc_MediaPlayerBuffering, libvlc_MediaPlayerEncounteredError,
                       libvlc_MediaPlayerEndReached, libvlc_MediaPlayerStopped})
            libvlc_event_detach(em, t, &Player::OnEvent, this);
        libvlc_media_player_stop(mp_);
        libvlc_media_player_release(mp_);
        mp_ = nullptr;
    }
    if (vlc_) {
        libvlc_release(vlc_);
        vlc_ = nullptr;
    }
}

bool Player::Init(HWND video, HWND notify, std::string& error) {
    const char* args[] = {"--no-video-title-show", "--network-caching=1500", "--no-snapshot-preview",
                          "--no-osd", "--quiet"};
    vlc_ = libvlc_new((int)std::size(args), args);
    if (!vlc_) {
        const char* e = libvlc_errmsg();
        error = std::string("libVLC failed to start") + (e ? (": " + std::string(e)) : "");
        return false;
    }
    libvlc_set_user_agent(vlc_, "IPTV Viewer 1.0", kDefaultUserAgent);
    mp_ = libvlc_media_player_new(vlc_);
    if (!mp_) {
        error = "libVLC player creation failed";
        return false;
    }
    notify_ = notify;
    libvlc_media_player_set_hwnd(mp_, video);
    // Let our window get mouse/keyboard (double-click = fullscreen, keys = shortcuts).
    libvlc_video_set_mouse_input(mp_, false);
    libvlc_video_set_key_input(mp_, false);

    auto* em = libvlc_media_player_event_manager(mp_);
    for (auto t : {libvlc_MediaPlayerPlaying, libvlc_MediaPlayerBuffering, libvlc_MediaPlayerEncounteredError,
                   libvlc_MediaPlayerEndReached, libvlc_MediaPlayerStopped})
        libvlc_event_attach(em, t, &Player::OnEvent, this);
    return true;
}

void Player::OnEvent(const ::libvlc_event_t* ev, void* p) {
    auto* self = static_cast<Player*>(p);
    PlayerEvent e;
    switch (ev->type) {
        case libvlc_MediaPlayerPlaying: e = PlayerEvent::Playing; break;
        case libvlc_MediaPlayerBuffering:
            self->buffer_ = ev->u.media_player_buffering.new_cache;
            e = PlayerEvent::Buffering;
            break;
        case libvlc_MediaPlayerEncounteredError: e = PlayerEvent::Error; break;
        case libvlc_MediaPlayerEndReached: e = PlayerEvent::Ended; break;
        case libvlc_MediaPlayerStopped: e = PlayerEvent::Stopped; break;
        default: return;
    }
    // Never call libVLC from its own event thread; hand off to the UI thread.
    PostMessageW(self->notify_, WM_APP_PLAYER, (WPARAM)e, self->gen_.load());
}

void Player::Play(const Stream& s, int bufferMs) {
    if (!mp_) return;
    ++gen_;
    buffer_ = 0;
    libvlc_media_t* m = libvlc_media_new_location(vlc_, s.url.c_str());
    if (!m) {
        PostMessageW(notify_, WM_APP_PLAYER, (WPARAM)PlayerEvent::Error, gen_.load());
        return;
    }
    if (!s.userAgent.empty()) libvlc_media_add_option(m, (":http-user-agent=" + s.userAgent).c_str());
    if (!s.referrer.empty()) libvlc_media_add_option(m, (":http-referrer=" + s.referrer).c_str());
    libvlc_media_add_option(m, ":http-reconnect");
    // Per-stream buffer; network-caching covers http/hls, live-caching covers rtmp/rtsp/udp.
    auto ms = std::to_string(bufferMs);
    libvlc_media_add_option(m, (":network-caching=" + ms).c_str());
    libvlc_media_add_option(m, (":live-caching=" + ms).c_str());
    libvlc_media_player_set_media(mp_, m);
    libvlc_media_release(m);
    libvlc_media_player_play(mp_);
    Log("play: %s", s.url.c_str());
}

void Player::Stop() {
    if (!mp_) return;
    ++gen_;  // ignore events from the stopped media
    libvlc_media_player_stop(mp_);
}

void Player::SetVolume(int v) {
    if (mp_) libvlc_audio_set_volume(mp_, v);
}

void Player::SetMute(bool m) {
    muted_ = m;
    if (mp_) libvlc_audio_set_mute(mp_, m ? 1 : 0);
}

bool Player::Active() const {
    if (!mp_) return false;
    auto st = libvlc_media_player_get_state(mp_);
    return st == libvlc_Opening || st == libvlc_Buffering || st == libvlc_Playing;
}

std::string Player::StatsText() const {
    if (!mp_) return {};
    unsigned w = 0, h = 0;
    std::string out;
    if (libvlc_video_get_size(mp_, 0, &w, &h) == 0 && w && h) out = std::to_string(w) + "x" + std::to_string(h);
    if (libvlc_media_t* m = libvlc_media_player_get_media(mp_)) {
        libvlc_media_stats_t st{};
        if (libvlc_media_get_stats(m, &st) && st.f_demux_bitrate > 0) {
            char buf[64];
            snprintf(buf, sizeof buf, "%.1f Mb/s", st.f_demux_bitrate * 8000.0f / 1000.0f);
            if (!out.empty()) out += "  \xC2\xB7  ";
            out += buf;
        }
        libvlc_media_release(m);
    }
    return out;
}

}  // namespace iptv
