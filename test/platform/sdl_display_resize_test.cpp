// ===========================================================================
// SDL display follows the picture size (full border, GH #594).
//
// No VHDL oracle: host UI. The oracle is the rule the window keeps: its size is
// the shown picture's width x (2 x its height) x the scale, in a window. A picture
// that changed size while the window was fullscreen (the full border switched on, a
// 50/60 Hz switch) leaves the window sized for the OLD picture, so leaving
// fullscreen must size it for the current one.
//
// Drives the real SdlDisplay under SDL's `dummy` video driver, like
// sdl_window_title_test. Not built for the browser (its page owns the canvas).
//
// Discriminative (mutation, reverted from a file copy):
//   toggle_fullscreen() without the window resize on leaving -> SDRZ-02 fails
//   upload_frame() without the window resize                 -> SDRZ-01 fails
// ===========================================================================

#include "platform/sdl_display.h"

#include <SDL3/SDL.h>

#include <cstdio>
#include <string>
#include <vector>
#include "../row_id.h"

namespace {

int g_total = 0, g_pass = 0, g_fail = 0;

void check(const char* id, const char* desc, bool cond, const std::string& detail = {}) {
    report_row_id(id);
    ++g_total;
    if (cond) { ++g_pass; std::printf("  PASS %s: %s", id, desc); }
    else      { ++g_fail; std::printf("  FAIL %s: %s", id, desc); }
    if (!detail.empty()) std::printf(" [%s]", detail.c_str());
    std::printf("\n");
}

std::string size_text(SDL_Window* w) {
    int x = 0, y = 0;
    SDL_GetWindowSize(w, &x, &y);
    return std::to_string(x) + "x" + std::to_string(y);
}

} // namespace

int main()
{
    std::printf("GH #594 - the SDL window follows the picture size\n");
    std::printf("=========================================================================\n\n");

    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    const bool sdl_ok = SDL_Init(SDL_INIT_VIDEO);
    SdlDisplay display;
    const bool init_ok = sdl_ok && display.init(640, 256, 512);
    const std::vector<uint32_t> small(640u * 256u, 0xFF000000u);
    const std::vector<uint32_t> big(720u * 288u, 0xFF000000u);

    // The dummy driver may apply a window request after an event pump: sync before reading.
    auto size_now = [&]() {
        SDL_SyncWindow(display.window());
        return size_text(display.window());
    };

    std::string windowed, left;
    if (init_ok) {
        const int s = display.get_scale();
        display.upload_frame(big.data(), 720, 288);
        windowed = size_now();                         // SDRZ-01: in a window
        const std::string want_windowed = std::to_string(720 * s) + "x" + std::to_string(576 * s);
        check("SDRZ-01", "in a window a 720x288 picture sizes the window 720 x 576 x scale",
              windowed == want_windowed, windowed + " want " + want_windowed);

        display.upload_frame(small.data(), 640, 256);
        display.toggle_fullscreen();                   // into fullscreen
        display.upload_frame(big.data(), 720, 288);    // the picture changes size while fullscreen
        display.toggle_fullscreen();                   // and out again
        left = size_now();
        const std::string want_left = std::to_string(720 * s) + "x" + std::to_string(576 * s);
        check("SDRZ-02", "a picture that changed size while fullscreen: leaving fullscreen sizes the window for it",
              !display.is_fullscreen() && left == want_left, left + " want " + want_left);
    } else {
        check("SDRZ-01", "in a window a 720x288 picture sizes the window 720 x 576 x scale", false,
              sdl_ok ? std::string("init failed: ") + SDL_GetError() : std::string("SDL_Init: ") + SDL_GetError());
        check("SDRZ-02", "a picture that changed size while fullscreen: leaving fullscreen sizes the window for it", false, "no window");
    }

    display.shutdown();
    if (sdl_ok) SDL_Quit();

    std::printf("\n=========================================================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped:    0\n", g_total, g_pass, g_fail);
    return g_fail > 0 ? 1 : 0;
}
