#pragma once
#include <windows.h>

#include <atomic>
#include <string>

#include "catalog.h"

struct libvlc_instance_t;
struct libvlc_media_player_t;
struct libvlc_event_t;

namespace iptv {

// Posted to the notify window: wParam = PlayerEvent, lParam = generation.
constexpr UINT WM_APP_PLAYER = WM_APP + 40;
enum class PlayerEvent : WPARAM { Playing = 1, Buffering, Error, Ended, Stopped };

class Player {
public:
    ~Player() { Shutdown(); }
    void Shutdown();  // stop and release libVLC (idempotent)
    bool Init(HWND video, HWND notify, std::string& error);
    void Play(const Stream& s, int bufferMs);
    void Stop();
    void SetVolume(int v);
    void SetMute(bool m);
    bool Muted() const { return muted_; }
    bool Active() const;            // opening/buffering/playing
    LPARAM Generation() const { return gen_; }
    float BufferPercent() const { return buffer_; }
    std::string StatsText() const;  // "1280x720 · 2.4 Mb/s"

private:
    static void OnEvent(const ::libvlc_event_t* ev, void* self);
    libvlc_instance_t* vlc_ = nullptr;
    libvlc_media_player_t* mp_ = nullptr;
    HWND notify_ = nullptr;
    std::atomic<LPARAM> gen_{0};
    std::atomic<float> buffer_{0};
    bool muted_ = false;
};

}  // namespace iptv
