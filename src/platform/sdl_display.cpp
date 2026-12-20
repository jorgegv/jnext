#include "sdl_display.h"
#include <algorithm>
#include "core/log.h"
#include "platform/window_title.h"
#ifdef __EMSCRIPTEN__
#include "platform/browser_crt.h"
#endif

// Out of line: BrowserCrt is incomplete in the header.
SdlDisplay::SdlDisplay() = default;
SdlDisplay::~SdlDisplay() { shutdown(); }

bool SdlDisplay::init(int native_w, int native_h, int display_h) {
    native_w_ = native_w;
    native_h_ = native_h;
    display_h_ = display_h;

    // Window sized at NATIVE_W × DISPLAY_H × scale gives square pixels: SDL
    // stretches the NATIVE_W × NATIVE_H texture across the NATIVE_W ×
    // DISPLAY_H logical viewport (G104 Phase 7).
    // SDL3 takes no window position in SDL_CreateWindow; a window is also
    // shown by default (SDL_WINDOW_SHOWN is gone). Centring is a separate,
    // best-effort call — a window manager may place the window itself, which
    // was equally true of SDL2's SDL_WINDOWPOS_CENTERED hint.
#ifdef __EMSCRIPTEN__
    // The `dummy` video driver (the unit suites under node, which have no page and no GL)
    // creates a plain window like any native build does; only a real browser driver gets
    // the canvas treatment below.
    const char* video_driver = SDL_GetCurrentVideoDriver();
    if (video_driver && SDL_strcmp(video_driver, "dummy") == 0) {
        window_ = SDL_CreateWindow(JNEXT_WINDOW_TITLE,
            native_w * scale_, display_h * scale_, 0);
    } else {
        // The page owns the canvas size and the document title: no title (SDL
        // would set document.title), follow CSS resizes and render at device
        // pixels. The window is created OpenGL ES 2 from the start, as the renderer
        // wants it: otherwise SDL_CreateRenderer destroys and recreates the window,
        // and on a HiDPI display the SDL Emscripten port sets the canvas CSS size
        // to 1x1 in between, so the new window reads "no CSS controls the size"
        // and a 640x512 box became 1280x1024 CSS pixels at a device pixel ratio of 2.
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
        window_ = SDL_CreateWindow(nullptr, native_w * scale_, display_h * scale_,
            SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_OPENGL);
    }
#else
    window_ = SDL_CreateWindow(JNEXT_WINDOW_TITLE,
        native_w * scale_, display_h * scale_, 0);
#endif
    if (!window_) {
        Log::platform()->error("SDL_CreateWindow: {}", SDL_GetError());
        return false;
    }
    SDL_SetWindowPosition(window_, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);

    // nullptr = let SDL pick the best available renderer. SDL3 has no
    // SDL_RENDERER_ACCELERATED flag: the driver list is already ordered
    // accelerated-first and falls back to software on its own.
    renderer_ = SDL_CreateRenderer(window_, nullptr);
    if (!renderer_) {
        Log::platform()->error("SDL_CreateRenderer: {}", SDL_GetError());
        return false;
    }

    // Vsync ON, as SDL_RENDERER_PRESENTVSYNC gave us under SDL2 — the frame
    // pacing above 100% speed depends on the default being ON (sdl_app.h: a
    // vsynced present cannot cap the speed at the display's refresh, hence
    // the RENDER_INTERVAL_MS throttle). In SDL3 it is a separate call that
    // can FAIL per driver, and some drivers legitimately have no vsync at all
    // (the `dummy` video driver the regression suite renders under, and the
    // software renderer generally). A failure there must not kill the
    // frontend — it is not an error, it is a driver without a refresh to sync
    // to — so it is reported and the renderer is used unsynced, which is what
    // SDL2 also ended up doing when it fell through to a non-vsync driver.
    if (!SDL_SetRenderVSync(renderer_, 1)) {
        Log::platform()->info("SDL_SetRenderVSync(1) unsupported by this "
                              "renderer, presenting unsynced: {}", SDL_GetError());
    }

    // Logical size = NATIVE_W × DISPLAY_H so the renderer letterboxes
    // correctly in fullscreen and the texture stretch ratio matches the
    // window aspect (1×H, 2×V). LETTERBOX is the mode that reproduces
    // SDL2's SDL_RenderSetLogicalSize behaviour, which is what this call is
    // for (see the header).
    SDL_SetRenderLogicalPresentation(renderer_, native_w, display_h,
                                     SDL_LOGICAL_PRESENTATION_LETTERBOX);

    texture_ = SDL_CreateTexture(renderer_,
        SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
        native_w, native_h);
    if (!texture_) {
        Log::platform()->error("SDL_CreateTexture: {}", SDL_GetError());
        return false;
    }

    return true;
}

crt_shader::Effect SdlDisplay::set_crt(bool filter, bool shader, crt_shader::Style style, std::string& why) {
    bool built = false;
#ifdef __EMSCRIPTEN__
    if (shader) {
        crt_ = BrowserCrt::create(renderer_, style, why);
        built = crt_ != nullptr;
    }
#else
    if (shader) why = "the shader is not available in this build";
#endif
    crt_effect_ = crt_shader::resolve(filter, shader, style, built);
    return crt_effect_;
}

void SdlDisplay::upload_frame(const uint32_t* pixels, int w, int h) {
#ifdef __EMSCRIPTEN__
    if (crt_effect_ == crt_shader::Effect::Shader) {
        crt_->present(renderer_, pixels, w, h);   // draws the frame itself: nothing for SDL to do
        return;
    }
#else
    // GH #594: the full-border picture is bigger than the 640x256 the texture
    // was made for. The texture, the logical viewport and (in a window) the
    // window follow the frame; the browser build's page owns its canvas.
    if ((w != native_w_ || h != native_h_) && w > 0 && h > 0) {
        SDL_Texture* t = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ARGB8888,
                                           SDL_TEXTUREACCESS_STREAMING, w, h);
        if (!t) {
            Log::platform()->error("SDL_CreateTexture {}x{}: {}", w, h, SDL_GetError());
            return;
        }
        if (texture_) SDL_DestroyTexture(texture_);
        texture_ = t;
        native_w_ = w;
        native_h_ = h;
        display_h_ = 2 * h;
        SDL_SetRenderLogicalPresentation(renderer_, native_w_, display_h_,
                                         SDL_LOGICAL_PRESENTATION_LETTERBOX);
        if (!fullscreen_) SDL_SetWindowSize(window_, native_w_ * scale_, display_h_ * scale_);
    }
#endif
    SDL_UpdateTexture(texture_, nullptr, pixels, w * sizeof(uint32_t));
    SDL_RenderClear(renderer_);
    SDL_RenderTexture(renderer_, texture_, nullptr, nullptr);
    if (crt_effect_ == crt_shader::Effect::Scanlines) {
        // The Qt overlay's rule: 25% black on the odd rows of the 640x512 logical screen.
        constexpr int MAX_ROWS = 256;
        SDL_FRect rows[MAX_ROWS];
        const int n = std::min(display_h_ / 2, MAX_ROWS);
        for (int k = 0; k < n; ++k)
            rows[k] = SDL_FRect{ 0.f, static_cast<float>(2 * k + 1), static_cast<float>(native_w_), 1.f };
        SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 64);
        SDL_RenderFillRects(renderer_, rows, n);
    }
}

void SdlDisplay::present() {
#ifdef __EMSCRIPTEN__
    if (crt_effect_ == crt_shader::Effect::Shader) return;   // the browser shows the buffer itself
#endif
    SDL_RenderPresent(renderer_);
}

void SdlDisplay::toggle_fullscreen() {
    fullscreen_ = !fullscreen_;
    // SDL3 takes a bool and always means borderless-desktop fullscreen (the
    // SDL2 SDL_WINDOW_FULLSCREEN_DESKTOP behaviour); an exclusive-mode
    // fullscreen now needs an explicit SDL_SetWindowFullscreenMode, which
    // jnext has never wanted.
    SDL_SetWindowFullscreen(window_, fullscreen_);
#ifndef __EMSCRIPTEN__
    // GH #594: a picture that changed size while fullscreen skipped the window resize;
    // leaving fullscreen sizes the window to the current picture.
    if (!fullscreen_) SDL_SetWindowSize(window_, native_w_ * scale_, display_h_ * scale_);
#endif
    request_redraw();
}

void SdlDisplay::set_scale(int scale) {
#ifdef __EMSCRIPTEN__
    (void)scale;   // the page owns the canvas size
    return;
#endif
    if (scale < 2) scale = 2;
    if (scale > 4) scale = 4;
    scale_ = scale;
    request_redraw();
    // Only resize if not in fullscreen; fullscreen ignores scale. Window is
    // sized at NATIVE_W × DISPLAY_H × scale (square pixels, G104 Phase 7).
    if (!fullscreen_) {
        SDL_SetWindowSize(window_, native_w_ * scale_, display_h_ * scale_);
    }
}

void SdlDisplay::shutdown() {
#ifdef __EMSCRIPTEN__
    crt_.reset();   // crtemu's GL objects go while the context (the renderer's) is alive
#endif
    if (texture_)  { SDL_DestroyTexture(texture_);   texture_  = nullptr; }
    if (renderer_) { SDL_DestroyRenderer(renderer_); renderer_ = nullptr; }
    if (window_)   { SDL_DestroyWindow(window_);     window_   = nullptr; }
}
