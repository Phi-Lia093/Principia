/* ui.cpp — threaded control dashboard for Principia.
 *
 * Owns a second SDL window + Dear ImGui context on a dedicated thread.
 * The game thread never touches ImGui; it polls UIState (mutex-guarded).
 * This file implements the two "technical dashboard" widgets:
 *   - PillButton:  flat dark-grey button with white text; "lit" state
 *                  (spearmint) for toggles that are on.
 *   - NumWidget:   KSP "differential slider" (imitating the original
 *                  Principia adapter): label + right-aligned value field
 *                  with per-digit scroll/arrow adjustment, a log-rate
 *                  slider, a zero button, and a direct text-edit overlay.
 */
#include "ui.h"

#include "lang.h"
#include "physics.h"

#include <SDL.h>
#include <SDL_syswm.h>

#define IMGUI_DEFINE_MATH_OPERATORS
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_sdlrenderer2.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(SDL_VIDEO_DRIVER_X11) && defined(__unix__)
#define class c_class            /* XVisualInfo has a field named `class` */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#undef class
#endif

/* ------------------------------------------------------------------ */
/* Palette: the XKCD survey colours used by the original Principia     */
/* adapter (ksp_plugin_adapter/style.cs).  Window = "dark grey"        */
/* #363737, info text = hue-neutral cool grey #A3A3A3, warning =       */
/* orange #F97306, "lit" toggles = spearmint #9FFEB0, the Δv rows use  */
/* the TNB colours (neon yellow / aqua blue / purple pink).            */
/* ------------------------------------------------------------------ */
static const ImU32 COL_BG         = IM_COL32(0x36, 0x37, 0x37, 255); /* DarkGrey window  */
static const ImU32 COL_PANEL      = IM_COL32(0x30, 0x31, 0x31, 255); /* field/frame bg   */
static const ImU32 COL_RAISED     = IM_COL32(0x3C, 0x3D, 0x3D, 255); /* button face      */
static const ImU32 COL_RAISED_H   = IM_COL32(0x4A, 0x4B, 0x4B, 255); /* button hover     */
static const ImU32 COL_RAISED_A   = IM_COL32(0x2E, 0x2F, 0x2F, 255); /* button down      */
static const ImU32 COL_ACCENT     = IM_COL32(0x9F, 0xFE, 0xB0, 255); /* Spearmint        */
static const ImU32 COL_ACCENT_D   = IM_COL32(0x4F, 0x7F, 0x55, 255); /* dim spearmint    */
static const ImU32 COL_TEXT       = IM_COL32(0xE8, 0xE8, 0xE8, 255);
static const ImU32 COL_TEXT_DIM   = IM_COL32(0xA3, 0xA3, 0xA3, 255); /* info grey        */
static const ImU32 COL_BORDER     = IM_COL32(0x22, 0x23, 0x23, 255); /* window border    */
static const ImU32 COL_BORDER_LT  = IM_COL32(0x4A, 0x4B, 0x4B, 255); /* text-field edge  */
static const ImU32 COL_OK         = IM_COL32(0x9F, 0xFE, 0xB0, 255); /* spearmint "on"   */
static const ImU32 COL_WARN       = IM_COL32(0xF9, 0x73, 0x06, 255); /* orange           */
static const ImU32 COL_TANGENT    = IM_COL32(0xCF, 0xFF, 0x04, 255); /* neon yellow      */
static const ImU32 COL_NORMAL     = IM_COL32(0x02, 0xD8, 0xE9, 255); /* aqua blue        */
static const ImU32 COL_BINORMAL   = IM_COL32(0xE0, 0x3F, 0xD8, 255); /* purple pink      */

static SDL_Thread *g_thread = NULL;
bool g_ui_hung = false;            /* the UI thread failed to stop in time */
static volatile bool g_ui_exited = false;   /* set by the thread just before
                                             * it returns */

/* One borderless, always-on-top, transparent OS window per panel, each with
 * its own software renderer and its own Dear ImGui context (the vendored
 * ImGui has no multi-viewport platform support, so each panel window renders
 * through a dedicated context).  Windows are created in the main thread
 * (SDL2's X11 driver is not thread-safe); the UI thread only renders. */
enum { PANEL_MAIN = 0, PANEL_FIRING = 1, PANEL_FRAME = 2, PANEL_ORBIT = 3,
       PANEL_ASS = 4, PANEL_WARP = 5,
       PANEL_COUNT = 6 };
static SDL_Window    *g_ui_wins[PANEL_COUNT] = {NULL, NULL, NULL, NULL};
static SDL_Renderer  *g_ui_rens[PANEL_COUNT] = {NULL, NULL, NULL, NULL};
static ImGuiContext *g_ctx[PANEL_COUNT] = {NULL, NULL, NULL, NULL};

/* Fixed panel sizes.  Dynamic resizing is disabled: the old auto-fit loop
 * (content -> OS window -> ImGui viewport -> content) used to desync the SDL
 * software renderer's X11 window surface and leave the panel black, so each
 * panel is now pinned to the LARGEST size its content can ever reach (widest
 * translation, longest feedback line, biggest digit grid, deepest frame
 * tree).  The OS window and the ImGui window are both exactly this size; no
 * SDL_SetWindowSize is ever called again.
 *
 * Widths below are text-measured at 15 px with the actual fonts (UbuntuSans,
 * DejaVuSans fallback):
 *   - main:    the button row is a fixed 5*90 + 4*6 spacing + 2*6 padding =
 *              ~486 px -> 496.
 *   - firing:  ru Δv hint is 355 px (Ubuntu) / 417 px (DejaVu) wide;
 *              417 + 2*6 padding = 429 -> 436 keeps slack.  The maneuver
 *              feedback line can be ~516 px, but it is single-line-trimmed
 *              to the panel edge (fit_to_width), so it never drives width.
 *   - frame:   longest frame name 232 px (DejaVu) + 50 px indent < 354.
 *   - orbit:   longest element label ~190 px + value ~110 px + padding;
 *              taller than it is wide, so its content scrolls vertically.
 *   - A.S.S.:  two rows of 4 + 3 direction buttons (86 px each + spacing).
 *   - warp:    one target row + readouts. */
#define PANEL_MAIN_W    496.0f
#define PANEL_MAIN_H    258.0f
#define PANEL_FIRING_W  436.0f
#define PANEL_FIRING_H  720.0f
#define PANEL_FRAME_W   368.0f
#define PANEL_FRAME_H   516.0f
#define PANEL_ORBIT_W   380.0f
#define PANEL_ORBIT_H   600.0f
#define PANEL_ASS_W     392.0f
#define PANEL_ASS_H     300.0f
#define PANEL_WARP_W    360.0f
#define PANEL_WARP_H    212.0f
static const ImVec2 PANEL_SIZE[PANEL_COUNT] = {
    {PANEL_MAIN_W, PANEL_MAIN_H},
    {PANEL_FIRING_W, PANEL_FIRING_H},
    {PANEL_FRAME_W, PANEL_FRAME_H},
    {PANEL_ORBIT_W, PANEL_ORBIT_H},
    {PANEL_ASS_W, PANEL_ASS_H},
    {PANEL_WARP_W, PANEL_WARP_H},
};

/* Forwarded-event ring: the game thread owns the SDL event queue, so the UI
 * thread must never drain it with SDL_PollEvent (two threads draining the
 * queue would steal each other's events).  The game forwards UI-window
 * events here instead. */
static SDL_mutex *g_ev_mutex = NULL;
static SDL_cond  *g_ev_cond  = NULL;
static SDL_Event  g_ev_ring[128];
static int        g_ev_head = 0, g_ev_tail = 0;

/* Request a per-pixel-alpha (ARGB) X11 visual for the panel windows so the
 * area outside each ImGui panel is genuinely transparent.  The SDL hint is
 * global and applies to every window created afterwards.  If no ARGB visual
 * exists (or not on X11), we simply skip it and the windows stay opaque -
 * each panel still looks correct because we clear with the panel colour. */
static void maybe_enable_x11_transparency(void) {
#if defined(SDL_VIDEO_DRIVER_X11) && defined(__unix__)
    Display *dpy = XOpenDisplay(NULL);
    if (!dpy) return;
    XVisualInfo tmpl;
    memset(&tmpl, 0, sizeof(tmpl));
    tmpl.screen = DefaultScreen(dpy);
    tmpl.depth = 32;
    tmpl.c_class = TrueColor;
    int n = 0;
    XVisualInfo *vis = XGetVisualInfo(dpy,
                                      VisualScreenMask | VisualDepthMask | VisualClassMask,
                                      &tmpl, &n);
    VisualID vid = 0;
    for (int i = 0; i < n; i++) {
        if (vis[i].visual && vis[i].depth == 32 && vis[i].c_class == TrueColor) {
            vid = XVisualIDFromVisual(vis[i].visual);
            break;
        }
    }
    if (vis) XFree(vis);
    XCloseDisplay(dpy);
    if (vid) {
        char buf[32];
        snprintf(buf, sizeof(buf), "0x%lx", (unsigned long)vid);
        SDL_SetHint(SDL_HINT_VIDEO_X11_WINDOW_VISUALID, buf);
        SDL_SetHint(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "0");
        fprintf(stderr, "ui: ARGB visual 0x%lx -> transparent overlay\n", (unsigned long)vid);
    }
#else
    (void)0;
#endif
}

/* ------------------------------------------------------------------ */
/* Style + fonts.                                                      */
/* ------------------------------------------------------------------ */
static void setup_style(void) {
    ImGuiStyle &st = ImGui::GetStyle();
    /* The stock KSP windows are square with a thin border and slightly
     * rounded buttons/fields. */
    st.WindowRounding     = 0.0f;
    st.ChildRounding      = 0.0f;
    st.FrameRounding      = 2.0f;
    st.PopupRounding      = 0.0f;
    st.WindowBorderSize   = 1.0f;
    st.ChildBorderSize    = 1.0f;
    st.FrameBorderSize    = 0.0f;
    st.PopupBorderSize    = 1.0f;
    /* Compact margins: the panels have fixed sizes, so every pixel of
     * padding is permanent dead space. */
    st.WindowPadding      = ImVec2(6, 4);
    st.FramePadding       = ImVec2(6, 4);
    st.ItemSpacing        = ImVec2(6, 4);
    st.ItemInnerSpacing   = ImVec2(4, 4);
    st.ScrollbarSize      = 10.0f;
    st.GrabRounding       = 0.0f;

    ImVec4 *c = st.Colors;
    const ImVec4 dark_grey(0.212f, 0.216f, 0.216f, 1.0f);   /* #363737 */
    const ImVec4 cool_grey(0.64f,  0.64f,  0.64f,  1.0f);   /* #A3A3A3 */
    c[ImGuiCol_WindowBg]      = dark_grey;
    c[ImGuiCol_ChildBg]       = ImVec4(0.188f, 0.192f, 0.192f, 1.0f);
    c[ImGuiCol_PopupBg]       = ImVec4(0.212f, 0.216f, 0.216f, 0.97f);
    c[ImGuiCol_Border]        = ImVec4(0.13f, 0.14f, 0.14f, 1.0f);   /* #222323 */
    c[ImGuiCol_Text]          = ImVec4(0.91f, 0.91f, 0.91f, 1.0f);
    c[ImGuiCol_TextDisabled]  = cool_grey;
    c[ImGuiCol_FrameBg]       = ImVec4(0.14f, 0.14f, 0.14f, 1.0f);
    c[ImGuiCol_FrameBgHovered]= ImVec4(0.19f, 0.19f, 0.19f, 1.0f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.10f, 0.10f, 0.10f, 1.0f);
    c[ImGuiCol_Header]        = ImVec4(0.24f, 0.24f, 0.24f, 1.0f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.30f, 0.30f, 0.30f, 1.0f);
    c[ImGuiCol_HeaderActive]  = ImVec4(0.18f, 0.18f, 0.18f, 1.0f);
    c[ImGuiCol_Button]        = ImVec4(0.235f, 0.239f, 0.239f, 1.0f); /* #3C3D3D */
    c[ImGuiCol_ButtonHovered] = ImVec4(0.29f,  0.29f,  0.29f,  1.0f);
    c[ImGuiCol_ButtonActive]  = ImVec4(0.18f,  0.18f,  0.18f,  1.0f);
    c[ImGuiCol_CheckMark]     = ImVec4(0.62f, 1.00f, 0.69f, 1.0f);   /* spearmint */
    c[ImGuiCol_SliderGrab]    = cool_grey;
    c[ImGuiCol_SliderGrabActive] = ImVec4(0.80f, 0.80f, 0.80f, 1.0f);
    c[ImGuiCol_TextSelectedBg]= ImVec4(0.64f, 0.64f, 0.64f, 0.30f);
    c[ImGuiCol_TitleBg]       = dark_grey;
    c[ImGuiCol_TitleBgActive] = ImVec4(0.27f, 0.28f, 0.28f, 1.0f);
    c[ImGuiCol_Tab]           = ImVec4(0.235f, 0.239f, 0.239f, 1.0f);
    c[ImGuiCol_TabSelected]   = ImVec4(0.32f, 0.33f, 0.33f, 1.0f);
    c[ImGuiCol_ScrollbarBg]   = ImVec4(0.18f, 0.18f, 0.18f, 1.0f);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.40f, 0.40f, 0.40f, 1.0f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.50f, 0.50f, 0.50f, 1.0f);
    c[ImGuiCol_ScrollbarGrabActive]  = ImVec4(0.60f, 0.60f, 0.60f, 1.0f);
    c[ImGuiCol_Separator]       = ImVec4(0.30f, 0.30f, 0.30f, 1.0f);
    c[ImGuiCol_SeparatorHovered]= ImVec4(0.45f, 0.45f, 0.45f, 1.0f);
    c[ImGuiCol_SeparatorActive] = ImVec4(0.55f, 0.55f, 0.55f, 1.0f);
}

static void setup_fonts(void) {
    ImGuiIO &io = ImGui::GetIO();
    static const char *ui_paths[] = {
        "third_party/fonts/DejaVuSans.ttf",  /* bundled; shipped in the Windows bundle */
        "/usr/share/fonts/truetype/ubuntu/UbuntuSans[wdth,wght].ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
#if defined(_WIN32)
        "C:\\Windows\\Fonts\\segoeui.ttf",
        "C:\\Windows\\Fonts\\arial.ttf",
#endif
    };
    /* Default ranges plus the arrows (↑ ↓ ▾) used by the toggle sections and
     * the Greek letters (Δ) used by the Δv labels, plus Cyrillic for ru_ru.
     * Built ONCE: the font configs of all three ImGui contexts hold a pointer
     * into this array, so it must never be re-built (BuildRanges appends; a
     * second call would reallocate and leave the earlier contexts with a
     * dangling pointer). */
    static const ImWchar arrows[] = {0x2191, 0x2194, 0x25BE, 0x25BE, 0}; /* ↑ ▾ */
    static const ImWchar greek[] = {0x0370, 0x0400, 0};         /* Greek block */
    static ImVector<ImWchar> ranges;
    if (ranges.empty()) {
        ImFontGlyphRangesBuilder b;
        b.AddRanges(io.Fonts->GetGlyphRangesDefault());
        b.AddRanges(arrows);
        b.AddRanges(greek);
        b.AddRanges(io.Fonts->GetGlyphRangesCyrillic());
        b.BuildRanges(&ranges);
    }
    for (int i = 0; ui_paths[i]; i++) {
        if (io.Fonts->AddFontFromFileTTF(ui_paths[i], 15.0f, NULL, ranges.Data))
            break;
    }
}

/* ------------------------------------------------------------------ */
/* PillButton: KSP-style flat button (rounded rect, dark face, white  */
/* text).  When `accent` is set the button is "lit": spearmint text   */
/* and a dim spearmint border, like the original's LitToggleButton.   */
/*                                                                     */
/* id_key separates the widget id from the visible label so identical  */
/* labels can't collide across widgets.                                */
/* ------------------------------------------------------------------ */
static bool PillButton(const char *text, const char *id_key, ImVec2 size,
                       bool accent, bool enabled) {
    ImGuiWindow *win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return false;
    const ImGuiID id = win->GetID(id_key);
    const ImVec2 label_size = ImGui::CalcTextSize(text);
    if (size.x <= 0) size.x = label_size.x + 30.0f;
    if (size.y <= 0) size.y = 26.0f;
    const ImRect bb(win->DC.CursorPos, win->DC.CursorPos + size);
    ImGui::ItemSize(size);
    if (!ImGui::ItemAdd(bb, id)) return false;

    bool hovered = false, active = false;
    bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &active,
                                         ImGuiButtonFlags_None);

    ImU32 bg = COL_RAISED, bd = COL_BORDER, tx = COL_TEXT;
    if (!enabled) { bg = COL_PANEL; bd = COL_BORDER; tx = COL_TEXT_DIM; }
    else if (accent) { bg = COL_RAISED; bd = COL_ACCENT_D; tx = COL_ACCENT; }  /* lit */
    if (enabled) {
        if (active) { bg = COL_RAISED_A; }                            /* click: darker */
        else if (hovered) { bg = COL_RAISED_H; }                      /* hover: lighter */
    }
    const float r = 3.0f;              /* KSP buttons are barely rounded */
    ImDrawList *dl = win->DrawList;
    dl->AddRectFilled(bb.Min, bb.Max, bg, r);
    dl->AddRect(bb.Min, bb.Max, bd, r, 0, 1.0f);
    dl->AddText(bb.Min + (bb.GetSize() - label_size) * 0.5f, tx, text);
    return pressed && enabled;
}

/* ------------------------------------------------------------------ */
/* NumWidget: KSP "differential slider" (imitating the original        */
/* Principia adapter's DifferentialSlider).                            */
/*                                                                     */
/*   row1: [ label ] [ value field, right-aligned ] [ unit ]           */
/*   row2: [ log-rate slider (fills) ] [ 0 ]                           */
/*                                                                     */
/*  - the digit under the mouse gets a scroll indicator; the wheel     */
/*    rolls that digit's place value                                   */
/*  - the field is a FIXED zero-padded digit grid ("00000000.000"), so */
/*    every place is always present and directly scrollable: entering  */
/*    1000 is one wheel notch on the thousands digit (no 9-99-999 flip)*/
/*  - clicking a digit selects it; Up/Down roll the selected digit     */
/*  - double-click or Enter opens the direct text-edit overlay         */
/*  - a value left out of [lo,hi] by text input is shown in orange     */
/*    (warning) while the actual value is clamped                      */
/* ------------------------------------------------------------------ */
struct NumState {
    bool    used;
    ImGuiID id;
    int     active;         /* selected digit index, -1 = none */
    bool    editing;
    char    editbuf[64];
    float   slider_pos;     /* log-rate slider position in [-1, 1] */
    double  slider_t;       /* last frame time, for rate integration */
    double  raw;            /* pending unclamped input (shown orange), or NAN */
};

static NumState g_numstates[16];

static NumState *num_state(ImGuiID id) {
    for (int i = 0; i < 16; i++)
        if (g_numstates[i].used && g_numstates[i].id == id) return &g_numstates[i];
    for (int i = 0; i < 16; i++)
        if (!g_numstates[i].used) {
            g_numstates[i].used = true;
            g_numstates[i].id = id;
            g_numstates[i].active = -1;
            g_numstates[i].editing = false;
            g_numstates[i].editbuf[0] = 0;
            g_numstates[i].slider_pos = 0.0f;
            g_numstates[i].slider_t = 0.0;
            g_numstates[i].raw = NAN;
            return &g_numstates[i];
        }
    return &g_numstates[0];
}

/* Which widget owns the keyboard (arrows/Enter) right now. */
static NumState *g_focus_num = NULL;

/* Place value (power of ten) of the digit at index i of a %.*f string. */
static double digit_place(const char *s, int i) {
    int len = (int)strlen(s);
    if (i < 0 || i >= len) return 0.0;
    const char c = s[i];
    if (c < '0' || c > '9') return 0.0;
    const char *dp = strchr(s, '.');
    if (dp) {
        int dpi = (int)(dp - s);
        return pow(10.0, i < dpi ? (double)(dpi - 1 - i) : (double)(dpi - i));
    }
    int d0 = (s[0] == '-') ? 1 : 0;              /* integer form, skip sign */
    if (i < d0) return 0.0;
    return pow(10.0, (double)(len - 1 - i));
}

/* Adjust *value by one unit of the digit at index i (dir = ±1). */
static bool adjust_digit(double *value, double lo, double hi,
                         const char *s, int i, int dir) {
    const double p = digit_place(s, i);
    if (p == 0.0) return false;
    double nv = *value + dir * p;
    if (nv < lo) nv = lo;
    if (nv > hi) nv = hi;
    if (nv != *value) { *value = nv; return true; }
    return false;
}

/* Number of integer digits needed to show |m| (floor 4 so small ranges still
 * get a usable grid: "0000.000" ... "9999.000"). */
static int digits_needed(double m) {
    if (!isfinite(m) || m <= 0.0) return 4;
    int d = (int)floor(log10(m)) + 1;
    return d < 4 ? 4 : d;
}

/* Format v with EXACTLY `digits` zero-padded integer digits plus `ndec`
 * decimals ("00000008.000"; a '-' goes in front for negatives).  The fixed
 * grid keeps every place at a fixed screen position, so a digit is always
 * directly scrollable: entering 1000 is one wheel notch on the thousands
 * digit instead of rolling the units digit through 9, 99, 999.  Values wider
 * than the grid (text input, big drags) simply print extra digits. */
static void format_digits(char *buf, size_t n, double v, int digits, int ndec) {
    char tmp[64];
    snprintf(tmp, sizeof(tmp), "%.*f", ndec, fabs(v));
    const char *dot = strchr(tmp, '.');
    int intlen = dot ? (int)(dot - tmp) : (int)strlen(tmp);
    int pad = digits - intlen;
    if (pad > 0) {
        memmove(tmp + pad, tmp, strlen(tmp) + 1);
        memset(tmp, '0', (size_t)pad);
    }
    if (v < 0 && tmp[0] != '-') {
        memmove(tmp + 1, tmp, strlen(tmp) + 1);
        tmp[0] = '-';
    }
    snprintf(buf, n, "%s", tmp);
}

static bool NumWidget(const char *label, double *value, double lo, double hi,
                      const char *unit, ImU32 tint, double loglo, double loghi) {
    ImGuiWindow *win = ImGui::GetCurrentWindow();
    const ImGuiID id = ImGui::GetID(label);
    NumState *ns = num_state(id);

    const int NDEC = 3;
    /* Fixed zero-padded digit grid: one digit per place up to the widget's
     * bound (e.g. "00000000.000"), so every place is always present. */
    const int NDIG = digits_needed(fmax(fabs(lo), fabs(hi)));
    /* Label column sized to the actual label text (min 96): the panels are
     * fixed-size, so an oversized column is permanent wasted width.  This
     * also stops a wide translation (e.g. ru "ПРОГНОЗ ПУСКА") from sliding
     * under its value field. */
    const float LABEL_W = fmaxf(96.0f, ImGui::CalcTextSize(label).x + 8.0f);
    const float FIELD_W = 128.0f, FIELD_H = 24.0f;

    double v = *value;
    if (v < lo) v = lo;
    if (v > hi) v = hi;

    bool changed = false;

    /* A click anywhere steals the keyboard focus from this widget. */
    if (ImGui::GetIO().MouseClicked[ImGuiMouseButton_Left])
        g_focus_num = NULL;

    /* Display value: the clamped value, or the pending raw text (orange). */
    double shown = v;
    ImU32 shown_col = COL_TEXT;
    if (isfinite(ns->raw)) {
        if (ns->raw > hi)      { shown = ns->raw; shown_col = COL_WARN; }
        else if (ns->raw < lo) { shown = ns->raw; shown_col = COL_WARN; }
        else ns->raw = NAN;                    /* came back in range: forget it */
    }

    char buf[64];
    format_digits(buf, sizeof(buf), shown, NDIG, NDEC);

    /* Row 1: label + field + unit. */
    ImVec2 row0 = win->DC.CursorPos;
    ImFont *f = ImGui::GetFont();
    win->DrawList->AddText(ImVec2(row0.x, row0.y + 4.0f), tint, label);

    ImRect fr(ImVec2(row0.x + LABEL_W, row0.y),
              ImVec2(row0.x + LABEL_W + FIELD_W, row0.y + FIELD_H));
    char fid[64];
    snprintf(fid, sizeof(fid), "##field_%s", label);
    ImGui::SetCursorScreenPos(fr.Min);
    ImGui::InvisibleButton(fid, fr.GetSize());
    const bool hovered = ImGui::IsItemHovered();

    /* Field frame: dark face, light edge, dim accent when selected. */
    ImU32 fbg = COL_PANEL, fbd = COL_BORDER_LT;
    if (g_focus_num == ns && ns->active >= 0) fbd = COL_ACCENT_D;
    win->DrawList->AddRectFilled(fr.Min, fr.Max, fbg, 2.0f);
    win->DrawList->AddRect(fr.Min, fr.Max, fbd, 2.0f, 0, 1.0f);

    /* Right-aligned value text. */
    const float tw = ImGui::CalcTextSize(buf).x;
    ImVec2 tp(fr.Max.x - 6.0f - tw, fr.Min.y + (FIELD_H - f->FontSize) * 0.5f);
    win->DrawList->AddText(tp, shown_col, buf);

    /* Character x positions, for mapping the mouse to a digit. */
    float char_x[64];
    float cx = tp.x;
    const int blen = (int)strlen(buf);
    for (int i = 0; i < blen; i++) {
        char_x[i] = cx;
        cx += f->GetCharAdvance((ImWchar)(unsigned char)buf[i]);
    }

    /* Hovered digit + scroll indicator (the little up/down marker of the
     * original DifferentialSlider). */
    int hover_digit = -1;
    if (hovered) {
        ImVec2 mp = ImGui::GetIO().MousePos;
        for (int i = 0; i < blen; i++) {
            float a = f->GetCharAdvance((ImWchar)(unsigned char)buf[i]);
            if (mp.x >= char_x[i] && mp.x < char_x[i] + a) {
                if (buf[i] >= '0' && buf[i] <= '9') hover_digit = i;
                break;
            }
        }
    }
    if (hovered && hover_digit >= 0) {
        const float wc = f->GetCharAdvance((ImWchar)(unsigned char)buf[hover_digit]);
        const float xc = char_x[hover_digit] + wc * 0.5f;
        ImDrawList *dl = win->DrawList;
        dl->AddTriangleFilled(ImVec2(xc - 3.0f, fr.Min.y + 3.0f),
                              ImVec2(xc + 3.0f, fr.Min.y + 3.0f),
                              ImVec2(xc, fr.Min.y - 1.0f), COL_ACCENT);
        dl->AddTriangleFilled(ImVec2(xc - 3.0f, fr.Max.y - 3.0f),
                              ImVec2(xc + 3.0f, fr.Max.y - 3.0f),
                              ImVec2(xc, fr.Max.y + 1.0f), COL_ACCENT);
    }

    /* Click / double-click. */
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        g_focus_num = ns;
        ns->editing = true;
        format_digits(ns->editbuf, sizeof(ns->editbuf), v, NDIG, NDEC);
        ns->raw = NAN;
    } else if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
        g_focus_num = ns;
        ns->active = hover_digit;
        ns->raw = NAN;
    }

    /* Scroll wheel rolls the digit under the mouse.  The wheel key is
     * claimed while the field is hovered, so the wheel adjusts the field
     * instead of scrolling the panel (ImGui routes the wheel to the key
     * owner; see UpdateMouseWheel in imgui.cpp). */
    if (hovered)
        ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
    const float wheel = ImGui::GetIO().MouseWheel;
    if (hovered && hover_digit >= 0 && wheel != 0.0f) {
        char b1[64];
        format_digits(b1, sizeof(b1), *value, NDIG, NDEC);
        if (adjust_digit(value, lo, hi, b1, hover_digit, wheel > 0.0f ? +1 : -1)) {
            ns->raw = NAN;
            changed = true;
        }
        ns->active = hover_digit;
        g_focus_num = ns;
    }

    /* Unit label after the field. */
    if (unit)
        win->DrawList->AddText(ImVec2(fr.Max.x + 8.0f, row0.y + 4.0f),
                               COL_TEXT_DIM, unit);

    /* Row 2: log-rate slider (spring-centred) + zero button, both aligned
     * with the value field above (fixed widths; the panels are fixed-size so
     * nothing here may derive from the window width). */
    ImGui::SetCursorScreenPos(ImVec2(row0.x + LABEL_W, row0.y + FIELD_H + 8.0f));
    char sid[64], zid[64];
    snprintf(sid, sizeof(sid), "##sl_%s", label);
    snprintf(zid, sizeof(zid), "0##z_%s", label);
    ImGui::SetNextItemWidth(FIELD_W);
    float sp = ns->slider_pos;
    ImGui::SliderFloat(sid, &sp, -1.0f, 1.0f, "");
    if (ImGui::IsItemActivated()) ns->slider_t = ImGui::GetTime();
    const double now = ImGui::GetTime();
    const double dt = now - ns->slider_t;
    ns->slider_t = now;
    const bool dragging = ImGui::IsItemActive();
    if (!ns->editing && dragging && sp != 0.0f) {
        /* value += sign * 10^(loglo + (loghi - loglo) * |pos|) * dt */
        double rate = pow(10.0, loglo + (loghi - loglo) * fabs((double)sp));
        double nv = *value + (sp > 0.0f ? 1.0 : -1.0) * rate * (dt > 0.0 ? dt : 0.001);
        if (nv < lo) nv = lo;
        if (nv > hi) nv = hi;
        if (nv != *value) { *value = nv; changed = true; }
        ns->raw = NAN;
    } else if (!dragging) {
        sp = 0.0f;                       /* spring back to centre, like the original */
    }
    ns->slider_pos = sp;
    ImGui::SameLine();
    if (ImGui::Button(zid, ImVec2(28, 0))) {
        double z = (0.0 < lo) ? lo : (0.0 > hi) ? hi : 0.0;
        if (z != *value) { *value = z; changed = true; }
        ns->raw = NAN;
    }

    /* Direct text-edit overlay. */
    char popup_id[64];
    snprintf(popup_id, sizeof(popup_id), "##editpop_%s", label);
    if (ns->editing && !ImGui::IsPopupOpen(popup_id)) {
        ImGui::SetNextWindowPos(ImVec2(fr.Min.x, fr.Max.y + 6.0f));
        ImGui::OpenPopup(popup_id);
    }
    const bool popup_open = ImGui::BeginPopup(popup_id);
    if (popup_open) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        bool done = false, apply = false;
        if (ImGui::InputText("##val", ns->editbuf, sizeof(ns->editbuf),
                             ImGuiInputTextFlags_EnterReturnsTrue |
                             ImGuiInputTextFlags_AutoSelectAll)) { apply = true; done = true; }
        ImGui::SameLine();
        if (ImGui::Button(T("btn_ok"))) { apply = true; done = true; }
        ImGui::SameLine();
        if (ImGui::Button(T("btn_cancel"))) done = true;
        if (done) {
            if (apply) {
                char *end = NULL;
                double nv = strtod(ns->editbuf, &end);
                if (end != ns->editbuf && isfinite(nv)) {
                    ns->raw = nv;                /* keep pending; shown orange if OOB */
                    if (nv < lo) nv = lo;
                    if (nv > hi) nv = hi;
                    if (nv != *value) { *value = nv; changed = true; }
                }
            }
            ns->editing = false;               /* exit edit; stop it respawning */
            ImGui::CloseCurrentPopup();
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            ns->editing = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    } else {
        ns->editing = false;                   /* popup dismissed some other way */
    }

    /* Keyboard: Up/Down roll the selected digit's place, Enter opens the
     * text overlay.  Only the focused widget responds, and never while the
     * overlay is up. */
    if (!ns->editing && !popup_open && g_focus_num == ns && ns->active >= 0) {
        char kb[64];
        format_digits(kb, sizeof(kb), *value, NDIG, NDEC);
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) {
            if (adjust_digit(value, lo, hi, kb, ns->active, +1)) { ns->raw = NAN; changed = true; }
        }
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) {
            if (adjust_digit(value, lo, hi, kb, ns->active, -1)) { ns->raw = NAN; changed = true; }
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Enter)) {
            ns->editing = true;
            format_digits(ns->editbuf, sizeof(ns->editbuf), *value, NDIG, NDEC);
        }
    }

    return changed;
}

/* ------------------------------------------------------------------ */
/* Dashboard window (UI thread only).                                  */
/* ------------------------------------------------------------------ */
static void format_sim_time(double t, char *buf, size_t n) {
    if (t < 0) t = 0;
    int days = (int)(t / 86400.0);
    double rem = t - days * 86400.0;
    int h = (int)(rem / 3600.0);
    rem -= h * 3600.0;
    int m = (int)(rem / 60.0);
    rem -= m * 60.0;
    int s = (int)(rem + 0.5);
    snprintf(buf, n, T("fmt_clock"), days, h, m, s);
}

/* ------------------------------------------------------------------ */
/* The three control panels (UI thread only).  Each panel is a single  */
/* instance: one bool gates its visibility; the close button and the   */
/* game's M hotkey (ui_request_panel) toggle these bools.              */
/* ------------------------------------------------------------------ */
static bool show_main = true;      /* main control: info + warp        */
static bool show_firing = false;   /* firing control: maneuver editor  */
static bool show_frame = false;    /* frame select                     */
static bool show_orbit = false;    /* orbit analysis: element readouts */
static bool show_ass = false;      /* A.S.S.: 7 manual-burn directions */
static bool show_warp = false;     /* warp: smart "warp to" control    */
/* Orbit AUTO: refreshes every 2 s and animates the cycle bar.  Starts off;
 * toggled by the user in the orbit panel. */
static bool auto_refresh = false;

/* Is any panel window currently shown?  The live readouts (sim clock, ship
 * |v|, frame names, burn state, ...) change with the sim, so every VISIBLE
 * panel re-renders at the display cadence (~60 fps); with nothing visible the
 * UI thread idles at the slow background cadence instead of spinning. */
static bool any_panel_visible(void) {
    for (int i = 0; i < PANEL_COUNT; i++)
        if (g_ui_wins[i] &&
            (SDL_GetWindowFlags(g_ui_wins[i]) & SDL_WINDOW_SHOWN) != 0)
            return true;
    return false;
}

/* Does any visible panel run an animation that needs a fast render cadence
 * even without input events?  Currently: the orbit AUTO cycle bar, and the
 * WARP panel's countdown while a warp-to is active. */
static bool panels_need_animation(UIState *st) {
    int warp_to_active = WARP_TO_NONE;
    if (st) {
        SDL_LockMutex(st->mutex);
        warp_to_active = st->warp_to_active;
        SDL_UnlockMutex(st->mutex);
    }
    return (show_orbit && auto_refresh) ||
           (show_warp && warp_to_active >= 0);
}

/* Should the UI thread run its fast (~60 fps) render cadence?  Yes whenever a
 * panel is visible AND the sim is live (its clock is advancing - the game
 * pushes telemetry every frame while time flows), or an animation needs the
 * fast cadence (orbit AUTO bar, warp-to countdown).  While the sim is frozen
 * the live readouts do not change, so the slow 500 ms background cadence is
 * enough and the thread does not spin at 60 fps for identical pixels. */
static bool ui_needs_fast_cadence(UIState *st) {
    if (!any_panel_visible()) return false;
    if (panels_need_animation(st)) return true;
    static double last_sim_time = -1.0;
    double now_sim;
    SDL_LockMutex(st->mutex);
    now_sim = st->sim_time;
    SDL_UnlockMutex(st->mutex);
    const bool moving = now_sim != last_sim_time;
    last_sim_time = now_sim;
    return moving;
}

/* Which visibility bool belongs to a panel index. */
static bool *panel_show(int idx) {
    switch (idx) {
        case PANEL_MAIN:   return &show_main;
        case PANEL_FIRING: return &show_firing;
        case PANEL_ORBIT:  return &show_orbit;
        case PANEL_ASS:    return &show_ass;
        case PANEL_WARP:   return &show_warp;
        default:           return &show_frame;
    }
}

/* The shared UIState (set in ui_start); used by dispatch_event to close a
 * panel from a WM close event. */
static UIState *g_ui_st = NULL;

/* Set a panel's visibility in both the UI thread's static bool and the shared
 * panel_want[] that the game thread applies by showing/hiding the OS window.
 * Bumps version so the game notices.  UI thread only. */
static void set_panel_visible(UIState *st, int idx, bool want) {
    if (*panel_show(idx) == want) return;
    *panel_show(idx) = want;
    SDL_LockMutex(st->mutex);
    st->panel_want[idx] = want;
    st->version++;
    SDL_UnlockMutex(st->mutex);
}

/* Per-panel drag state (dragging the header moves that panel's OS window
 * anywhere on screen). */
struct PanelDrag { bool started; int sx, sy, wx, wy; };
static struct PanelDrag g_panel_drag[PANEL_COUNT];

/* Custom title bar: a drag handle that moves the panel's OS window (anywhere
 * on screen, unlike an ImGui window which is stuck inside a viewport), the
 * panel title, and a close (x) button.  Drawn with the window's draw list and
 * hit-tested manually: NOTHING here participates in the layout, so it cannot
 * feed back into the window's auto-resize width (a layout-based handle whose
 * width derives from the window width would grow the panel every frame).
 * Returns true if the close button was pressed. */
static bool panel_header(const char *title, int idx) {
    ImGuiWindow *w = ImGui::GetCurrentWindow();
    if (w->SkipItems) return false;
    ImVec2 h0 = w->DC.CursorPos;
    const float hw = ImGui::GetWindowWidth();
    const float hh = 24.0f;
    const ImRect bar(h0, h0 + ImVec2(hw, hh));
    const ImRect close_rect(ImVec2(bar.Max.x - 38.0f, bar.Min.y),
                            ImVec2(bar.Max.x - 2.0f, bar.Max.y));

    struct PanelDrag *d = &g_panel_drag[idx];
    if (!d->started) {
        bool over_bar = ImGui::IsMouseHoveringRect(bar.Min, bar.Max, false);
        bool over_close = ImGui::IsMouseHoveringRect(close_rect.Min, close_rect.Max, false);
        if (over_bar && !over_close && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            d->started = true;
            SDL_GetGlobalMouseState(&d->sx, &d->sy);
            if (g_ui_wins[idx]) {
                SDL_GetWindowPosition(g_ui_wins[idx], &d->wx, &d->wy);
                SDL_SetWindowGrab(g_ui_wins[idx], SDL_TRUE);
            }
        }
    }
    if (d->started) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            if (g_ui_wins[idx]) SDL_SetWindowGrab(g_ui_wins[idx], SDL_FALSE);
            d->started = false;
        } else if (g_ui_wins[idx]) {
            int gx, gy;
            SDL_GetGlobalMouseState(&gx, &gy);
            SDL_SetWindowPosition(g_ui_wins[idx], d->wx + (gx - d->sx),
                                                   d->wy + (gy - d->sy));
        }
    }
    bool closed = false;
    if (ImGui::IsMouseHoveringRect(close_rect.Min, close_rect.Max, false) &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        closed = true;

    ImDrawList *dl = w->DrawList;
    dl->AddRectFilled(bar.Min, bar.Max, COL_PANEL);
    dl->AddText(bar.Min + ImVec2(10, 4), COL_TEXT, title);
    dl->AddText(close_rect.Min + ImVec2(9, 4), COL_TEXT_DIM, "\xc3\x97");
    ImGui::Dummy(ImVec2(0.0f, hh));   /* reserve the header height only */
    return closed;
}

/* Re-assert that a panel window stays above everything else.  SDL sets
 * _NET_WM_STATE_ABOVE at creation, but the window manager drops it when a
 * window is hidden and re-shown (SDL_SetWindowAlwaysOnTop's client message
 * is not honoured in that path on X11), so the panel would end up below the
 * game window.  Set the property directly - the same way SDL does when the
 * window is created - and ask the WM to raise the window. */
static void assert_panel_on_top(SDL_Window *win) {
#if defined(SDL_VIDEO_DRIVER_X11) && defined(__unix__)
    /* Runs on the game thread only (see ui_sync_panel_windows), so it may
     * reuse SDL's own X display instead of opening a private connection -
     * a second connection opened from a non-SDL thread raced SDL's X11
     * driver and could freeze the UI thread when a panel was re-shown. */
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(win, &info) || !info.info.x11.display) return;
    Display *dpy = info.info.x11.display;
    Window xw = info.info.x11.window;
    Atom wm_state = XInternAtom(dpy, "_NET_WM_STATE", False);
    Atom above = XInternAtom(dpy, "_NET_WM_STATE_ABOVE", False);
    Atom skip_taskbar = XInternAtom(dpy, "_NET_WM_STATE_SKIP_TASKBAR", False);
    Atom skip_pager = XInternAtom(dpy, "_NET_WM_STATE_SKIP_PAGER", False);
    if (wm_state != None && above != None) {
        Atom atoms[4];
        int n = 0;
        atoms[n++] = above;
        if (skip_taskbar != None) atoms[n++] = skip_taskbar;
        if (skip_pager != None) atoms[n++] = skip_pager;
        XChangeProperty(dpy, xw, wm_state, XA_ATOM, 32, PropModeReplace,
                        (unsigned char *)atoms, n);
        /* Ask the window manager to honour it. */
        XEvent e;
        memset(&e, 0, sizeof(e));
        e.xclient.type = ClientMessage;
        e.xclient.window = xw;
        e.xclient.message_type = wm_state;
        e.xclient.format = 32;
        e.xclient.data.l[0] = 1;              /* _NET_WM_STATE_ADD */
        e.xclient.data.l[1] = (long)above;
        XSendEvent(dpy, DefaultRootWindow(dpy), False,
                   SubstructureRedirectMask | SubstructureNotifyMask, &e);
    }
    XFlush(dpy);
#else
    (void)win;
#endif
}

/* Apply the panels' requested visibility to their OS windows.  Runs on the
 * GAME thread (ui_poll handler): SDL2's X11 driver is not safe from two
 * threads, so every SDL window op (and the raw topmost-property write, which
 * reuses SDL's display) must happen here, never on the UI render thread.
 * The UI thread only sets panel_want[] under the shared mutex. */
bool ui_sync_panel_windows(UIState *st) {
    bool changed = false;
    for (int i = 0; i < PANEL_COUNT; i++) {
        SDL_Window *win = g_ui_wins[i];
        if (!win) continue;
        bool want, shown;
        SDL_LockMutex(st->mutex);
        want = st->panel_want[i];
        SDL_UnlockMutex(st->mutex);
        shown = (SDL_GetWindowFlags(win) & SDL_WINDOW_SHOWN) != 0;
        if (want && !shown) {
            SDL_ShowWindow(win);
            /* The window manager drops _NET_WM_STATE_ABOVE when a window is
             * hidden and re-shown, so a freshly-shown panel would sit below
             * the game window: re-assert the property directly (the same way
             * SDL sets it at creation) and raise the panel. */
            assert_panel_on_top(win);
            SDL_RaiseWindow(win);
            changed = true;
        } else if (!want && shown) {
            SDL_HideWindow(win);
            changed = true;
        }
    }
    return changed;
}

/* Fold state of the reference-frame tree headers, keyed by body index. */
static bool g_frame_expanded[64] = {false};

/* Does the subtree under row i (a fold header) contain the given slot?
 * Walks forward until the first row at the same or shallower depth. */
static bool frame_row_contains(const UIFrameRow *rows, int n, int i, int slot) {
    const int depth = rows[i].depth;
    for (int j = i + 1; j < n; j++) {
        if (rows[j].depth <= depth) return false;
        if (rows[j].slot == slot) return true;
    }
    return false;
}

/* Seconds -> "1 d", "3 h", "10 m", "5 s" (predict-step label). */
static void format_warp_step(double s, char *buf, size_t n) {
    if (s >= 31536000.0)      snprintf(buf, n, T("unit_year"),  s / 31536000.0);
    else if (s >= 2592000.0)  snprintf(buf, n, T("unit_month"), s / 2592000.0);
    else if (s >= 86400.0)    snprintf(buf, n, T("unit_day"),   s / 86400.0);
    else if (s >= 3600.0)     snprintf(buf, n, T("unit_hour"),  s / 3600.0);
    else if (s >= 60.0)       snprintf(buf, n, T("unit_min"),   s / 60.0);
    else                      snprintf(buf, n, T("unit_sec"),   s);
}

/* UTF-8-safe single-line fit: copy s into buf, truncating with "…" at the
 * panel's right edge.  The panels have fixed sizes, so a long feedback line
 * is trimmed instead of clipping inside the window. */
static void fit_to_width(char *buf, size_t bufn, const char *s, float max_w) {
    if (!s || !s[0] || max_w <= 0.0f) { buf[0] = 0; return; }
    ImFont *f = ImGui::GetFont();
    const unsigned char *p = (const unsigned char *)s;
    const unsigned char *cut = p;
    float w = 0.0f;
    while (*p) {
        unsigned int c;
        int len;
        if (p[0] < 0x80)                  { c = p[0]; len = 1; }
        else if ((p[0] & 0xE0) == 0xC0)   { c = (p[0] & 0x1F) << 6; len = 2; }
        else if ((p[0] & 0xF0) == 0xE0)   { c = (p[0] & 0x0F) << 12; len = 3; }
        else if ((p[0] & 0xF8) == 0xF0)   { c = (p[0] & 0x07) << 18; len = 4; }
        else                              { buf[0] = 0; return; } /* bad UTF-8 */
        if (len > 1) {
            for (int k = 1; k < len; k++) {
                if ((p[k] & 0xC0) != 0x80) { buf[0] = 0; return; }
                c = (c << 6) | (p[k] & 0x3F);
            }
        }
        /* ImGui's fonts are 16-bit; out-of-range codepoints render as the
         * fallback glyph, so measure that (never split a UTF-8 sequence). */
        const ImWchar ch = (c > 0xFFFF) ? (ImWchar)0xFFFD : (ImWchar)c;
        const float adv = f->GetCharAdvance(ch);
        if (w + adv > max_w && cut != p) break;
        w += adv;
        cut = p + len;
        p += len;
    }
    size_t n = (size_t)(cut - (const unsigned char *)s);
    if (n + 4 > bufn) n = bufn - 4;
    memcpy(buf, s, n);
    if (*cut) { buf[n] = (char)0xE2; buf[n + 1] = (char)0x80; buf[n + 2] = (char)0xA6;
                buf[n + 3] = 0; }        /* "…" */
    else       buf[n] = 0;
}

/* Main control panel: mission info and the buttons that open the other two
 * panels (a la the KSP MainWindow).  Time warp is keyboard-driven: '>' and
 * '<' step the warp rate up/down (the rate is shown on the game HUD). */
static void ui_main_panel(UIState *st, bool *any_change) {
    static int  pred_delta = 0;   /* predict-step +/- one-shot (2^n s) */
    static int  body_pred_delta = 0;   /* body predict-step +/- (2^n s) */
    static double history_seconds = UI_HISTORY_DEFAULT_SECONDS;

    int pred_exp = 0;
    int body_pred_exp = 0;
    bool show_orbit_labels = false;
    SDL_LockMutex(st->mutex);
    pred_exp = st->pred_exp;
    body_pred_exp = st->body_pred_exp;
    show_orbit_labels = st->show_orbit_labels;
    SDL_UnlockMutex(st->mutex);

    bool open = show_main;
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(PANEL_SIZE[PANEL_MAIN], ImGuiCond_Always);
    ImGui::Begin("##main", NULL,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar);
    {
        if (panel_header(T("title_main"), PANEL_MAIN)) open = false;
        ImGui::Separator();
        const ImVec4 info(0.64f, 0.64f, 0.64f, 1.0f);   /* ultra cool grey */
        ImGui::Spacing();

        /* Predict step (ship): the SHIP's unperturbed-prediction horizon is a
         * power of two, 2^pred_exp seconds, nudged by +/-. */
        char plab[48];
        format_warp_step(ldexp(1.0, pred_exp), plab, sizeof(plab));
        if (PillButton("-", "pred_step_minus", ImVec2(30, 26), false,
                       pred_exp > UI_PRED_EXP_MIN)) { pred_delta--; *any_change = true; }
        ImGui::SameLine();
        ImGui::TextColored(info, T("lbl_pred_ship"), plab);
        ImGui::SameLine();
        if (PillButton("+", "pred_step_plus", ImVec2(30, 26), false,
                       pred_exp < UI_PRED_EXP_MAX)) { pred_delta++; *any_change = true; }

        /* Predict step (bodies): the same power-of-two control for the BODY
         * trails.  Bodies are kernel-driven, so extending them costs only
         * ephemeris samples - the user can run the body lines out to decades
         * without paying for a longer ship integration. */
        char bplab[48];
        format_warp_step(ldexp(1.0, body_pred_exp), bplab, sizeof(bplab));
        if (PillButton("-", "body_pred_step_minus", ImVec2(30, 26), false,
                       body_pred_exp > UI_PRED_EXP_MIN)) { body_pred_delta--; *any_change = true; }
        ImGui::SameLine();
        ImGui::TextColored(info, T("lbl_body_pred"), bplab);
        ImGui::SameLine();
        if (PillButton("+", "body_pred_step_plus", ImVec2(30, 26), false,
                       body_pred_exp < UI_PRED_EXP_MAX)) { body_pred_delta++; *any_change = true; }
        ImGui::Spacing();

        /* Ship history trail window: how many seconds of the recorded past to
         * draw (green), with the usual digits input. */
        if (NumWidget(T("lbl_history"), &history_seconds, 0.0, 31536000.0,
                      T("unit_s"), COL_TEXT_DIM, 1.0, 5.0)) *any_change = true;

        /* ORBIT LABELS: toggle the Ap / Pe / AN / DN markers + labels on the
         * map (lit = shown).  When enabled every marker inside the display
         * window is drawn (the per-kind scan caps are generous), not just the
         * first handful of orbits. */
        if (PillButton(T("lbl_orbit_labels"), "orbit_labels_toggle",
                       ImVec2(0, 28), show_orbit_labels, true))
            show_orbit_labels = !show_orbit_labels;
        ImGui::SameLine();
        ImGui::TextColored(info, "%s", T(show_orbit_labels ? "lbl_orbit_labels_on"
                                                          : "lbl_orbit_labels_off"));
        ImGui::Spacing();
        ImGui::Separator();

        /* Open the other panels (single-instance: just flip their bools). */
        if (PillButton(T("btn_firing"), "open_firing", ImVec2(90, 28),
                       show_firing, true))
            set_panel_visible(st, PANEL_FIRING, !show_firing);
        ImGui::SameLine();
        if (PillButton(T("btn_frame"), "open_frame", ImVec2(90, 28),
                       show_frame, true))
            set_panel_visible(st, PANEL_FRAME, !show_frame);
        ImGui::SameLine();
        if (PillButton(T("btn_orbit"), "open_orbit", ImVec2(90, 28),
                       show_orbit, true))
            set_panel_visible(st, PANEL_ORBIT, !show_orbit);
        ImGui::SameLine();
        if (PillButton(T("btn_ass"), "open_ass", ImVec2(90, 28),
                       show_ass, true))
            set_panel_visible(st, PANEL_ASS, !show_ass);
        ImGui::SameLine();
        if (PillButton(T("btn_warp"), "open_warp", ImVec2(90, 28),
                       show_warp, true))
            set_panel_visible(st, PANEL_WARP, !show_warp);
        ImGui::Spacing();
        ImGui::Separator();
        /* Save / load live in the pause menu (Esc), not the panel. */
        ImGui::Spacing();
    }
    ImGui::End();
    set_panel_visible(st, PANEL_MAIN, open);

    /* Push the control one-shots (the game clears them with ui_clear_commands). */
    SDL_LockMutex(st->mutex);
    if (pred_delta != 0) {
        st->pred_exp_delta += pred_delta;
        pred_delta = 0;
        *any_change = true;
    }
    if (body_pred_delta != 0) {
        st->body_pred_exp_delta += body_pred_delta;
        body_pred_delta = 0;
        *any_change = true;
    }
    if (fabs(st->history_seconds - history_seconds) > 1e-9) {
        st->history_seconds = history_seconds;
        *any_change = true;
    }
    if (st->show_orbit_labels != show_orbit_labels) {
        st->show_orbit_labels = show_orbit_labels;
        *any_change = true;
    }
    if (*any_change) st->version++;
    SDL_UnlockMutex(st->mutex);
}

/* ------------------------------------------------------------------ */
/* Orbit analysis panel: classical Keplerian elements of a body's      */
/* orbit relative to a centre body, from the LIVE state at the moment  */
/* the user clicks REFRESH.  Nothing here auto-refreshes: the readouts */
/* stay frozen until the next REFRESH.                                 */
/* ------------------------------------------------------------------ */

static const ImVec4 ORBIT_INFO(0.64f, 0.64f, 0.64f, 1.0f);   /* ultra cool grey */
static const ImVec4 ORBIT_VALUE(0.91f, 0.91f, 0.91f, 1.0f);  /* near-white */

/* Distances: <= 1e9 m in km, larger in AU (a leading '-' for negatives).
 * km / AU are universal units, so they stay literal across languages. */
static void fmt_dist(char *b, size_t n, double m) {
    if (!isfinite(m)) { snprintf(b, n, "-"); return; }
    const double x = fabs(m);
    const char *sg = (m < 0.0) ? "-" : "";
    if (x >= 1e9) snprintf(b, n, "%s%.4f AU", sg, x / 1.495978707e11);
    else          snprintf(b, n, "%s%.1f km", sg, x / 1000.0);
}

static void fmt_speed(char *b, size_t n, double v) {
    if (v >= 1000.0) snprintf(b, n, T("unit_kms3"), v / 1000.0);
    else             snprintf(b, n, T("unit_ms_speed"), v);
}

static void fmt_angle(char *b, size_t n, double rad) {
    if (!isfinite(rad)) { snprintf(b, n, "%s", T("lbl_na")); return; }
    snprintf(b, n, "%.2f%s", rad * 180.0 / 3.14159265358979323846, T("unit_deg"));
}

/* Seconds -> "d hh:mm:ss" duration. */
static void fmt_duration(char *b, size_t n, double s) {
    if (!isfinite(s) || s < 0.0) { snprintf(b, n, "-"); return; }
    const int d = (int)(s / 86400.0); s -= d * 86400.0;
    const int h = (int)(s / 3600.0);  s -= h * 3600.0;
    const int m = (int)(s / 60.0);    s -= m * 60.0;
    const int sec = (int)(s + 0.5);
    if (d > 0) snprintf(b, n, T("fmt_dur_d"), d, h, m, sec);
    else if (h > 0) snprintf(b, n, "%02d:%02d:%02d", h, m, sec);
    else            snprintf(b, n, "%02d:%02d", m, sec);
}

/* One label/value readout row (label left, value at a fixed column). */
static void orbit_readout(const char *label, const char *value) {
    ImGui::TextColored(ORBIT_INFO, "%s", label);
    ImGui::SameLine(140.0f);
    ImGui::TextColored(ORBIT_VALUE, "%s", value);
}

/* Auto-refresh cycle bar: fills grey left-to-right over the 2 s cycle and
 * resets when the refresh fires.  `frac` is 0..1 across the cycle. */
static void orbit_cycle_bar(float frac) {
    ImGuiWindow *w = ImGui::GetCurrentWindow();
    const ImVec2 p0 = w->DC.CursorPos;
    const float bw = ImGui::GetContentRegionAvail().x;
    const float bh = 6.0f;
    if (bw > 2.0f) {
        w->DrawList->AddRectFilled(p0, p0 + ImVec2(bw, bh), COL_PANEL);
        if (frac > 0.0f) {
            const float fw = bw * (frac < 1.0f ? frac : 1.0f);
            w->DrawList->AddRectFilled(p0, p0 + ImVec2(fw, bh), COL_TEXT_DIM);
        }
        w->DrawList->AddRect(p0, p0 + ImVec2(bw, bh), COL_BORDER_LT, 0.0f, 0, 1.0f);
    }
    ImGui::Dummy(ImVec2(bw, bh));
}

static void ui_orbit_panel(UIState *st, bool *any_change) {
    static int sel_body = -1;    /* -1 = ship (defaults once the list lands) */
    static int sel_center = -1;  /* -1 = current frame centre */
    static bool refresh_req = false;
    /* Auto-refresh (file-scope `auto_refresh`): when enabled the panel pushes
     * a refresh every 2 s (0.5 Hz) and draws the grey cycle bar. */
    static Uint32 last_auto_tick = 0;
    static const Uint32 ORBIT_AUTO_CYCLE_MS = 2000;

    char body_names[64][40];
    int n_bodies = 0, ship_index = 0;
    UIOrbitResult res{};
    SDL_LockMutex(st->mutex);
    n_bodies = st->n_body_names > 64 ? 64 : st->n_body_names;
    memcpy(body_names, st->body_names, sizeof(body_names));
    ship_index = st->ship_index;
    res = st->orbit;
    SDL_UnlockMutex(st->mutex);

    if (sel_body < 0)
        sel_body = (ship_index >= 0 && ship_index < n_bodies)
                       ? ship_index : (n_bodies > 0 ? 0 : -1);

    bool open = show_orbit;
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(PANEL_SIZE[PANEL_ORBIT], ImGuiCond_Always);
    ImGui::Begin("##orbit", NULL,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                 ImGuiWindowFlags_NoSavedSettings);
    {
        if (panel_header(T("title_orbit"), PANEL_ORBIT)) open = false;
        ImGui::Separator();

        const char *bsel = (sel_body >= 0 && sel_body < n_bodies)
                               ? body_names[sel_body] : "-";
        if (ImGui::BeginCombo("##orbit_body", bsel)) {
            for (int i = 0; i < n_bodies; i++)
                if (ImGui::Selectable(body_names[i], i == sel_body)) sel_body = i;
            ImGui::EndCombo();
        }
        const char *csel = sel_center < 0 ? T("opt_frame_center")
                                          : (sel_center < n_bodies
                                                 ? body_names[sel_center] : "-");
        if (ImGui::BeginCombo("##orbit_center", csel)) {
            if (ImGui::Selectable(T("opt_frame_center"), sel_center < 0))
                sel_center = -1;
            for (int i = 0; i < n_bodies; i++)
                if (ImGui::Selectable(body_names[i], sel_center == i))
                    sel_center = i;
            ImGui::EndCombo();
        }

        if (PillButton(T("btn_refresh"), "orbit_refresh", ImVec2(120, 28),
                       false, n_bodies > 0)) {
            refresh_req = true;
            *any_change = true;
        }
        ImGui::SameLine();
        if (PillButton(T("btn_auto"), "orbit_auto", ImVec2(64, 28),
                       auto_refresh, n_bodies > 0)) {
            auto_refresh = !auto_refresh;
            last_auto_tick = SDL_GetTicks();
            *any_change = true;
        }
        /* Auto cycle: fire every 2 s while enabled + visible; the bar fills
         * over the cycle and resets when the refresh fires.  Hidden panels do
         * not push refreshes (the timer idles while closed). */
        if (auto_refresh && show_orbit) {
            const Uint32 now = SDL_GetTicks();
            const Uint32 elapsed = now - last_auto_tick;
            if (elapsed >= ORBIT_AUTO_CYCLE_MS) {
                refresh_req = true;
                *any_change = true;
                last_auto_tick = now;
            }
            orbit_cycle_bar((float)fmin(1.0, (double)elapsed /
                                            (double)ORBIT_AUTO_CYCLE_MS));
        } else {
            last_auto_tick = SDL_GetTicks();
        }
        if (res.ready) {
            char tb[64];
            format_sim_time(res.at_time, tb, sizeof(tb));
            ImGui::TextColored(ORBIT_INFO, "%s / %s  %s",
                               res.body, res.center, tb);
        } else {
            ImGui::TextColored(ORBIT_INFO, "%s", T("st_orbit_pending"));
        }
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if (!res.ready || !res.el.valid) {
            ImGui::TextColored(ORBIT_INFO, "%s", T("st_orbit_none"));
        } else {
            const OrbitElements &o = res.el;
            const bool hyperbolic = o.e >= 1.0;
            const bool circular = !hyperbolic && o.e < ORBIT_E_NEAR_ZERO;
            ImGui::TextColored(ORBIT_INFO, "%s",
                               hyperbolic ? T("st_orbit_hyperbolic")
                                          : (circular ? T("st_orbit_circular")
                                                      : T("st_orbit_elliptic")));
            ImGui::Spacing();

            char b[128];
            fmt_dist(b, sizeof(b), o.a);
            orbit_readout(T("lbl_orbit_a"), b);
            snprintf(b, sizeof(b), "%.6f", o.e);
            orbit_readout(T("lbl_orbit_e"), b);
            fmt_angle(b, sizeof(b), o.inc);
            orbit_readout(T("lbl_orbit_i"), b);
            fmt_angle(b, sizeof(b), o.raan);
            orbit_readout(T("lbl_orbit_raan"), b);
            if (circular) {
                fmt_angle(b, sizeof(b), o.u);
                orbit_readout(T("lbl_orbit_u"), b);
            } else {
                fmt_angle(b, sizeof(b), o.argp);
                orbit_readout(T("lbl_orbit_argp"), b);
                fmt_angle(b, sizeof(b), o.argp + o.raan);
                orbit_readout(T("lbl_orbit_lop"), b);
                fmt_angle(b, sizeof(b), o.nu);
                orbit_readout(T("lbl_orbit_nu"), b);
            }
            /* Pe / Ap with the altitude over the centre's surface. */
            fmt_dist(b, sizeof(b), o.r_p);
            if (res.center_radius > 0.0) {
                char tmp[96], ape[256];
                fmt_dist(tmp, sizeof(tmp), o.r_p - res.center_radius);
                snprintf(ape, sizeof(ape), "%s (alt %s)", b, tmp);
                orbit_readout(T("lbl_orbit_pe"), ape);
            } else {
                orbit_readout(T("lbl_orbit_pe"), b);
            }
            if (!hyperbolic) {
                fmt_dist(b, sizeof(b), o.r_a);
                if (res.center_radius > 0.0) {
                    char tmp[96], ape[256];
                    fmt_dist(tmp, sizeof(tmp), o.r_a - res.center_radius);
                    snprintf(ape, sizeof(ape), "%s (alt %s)", b, tmp);
                    orbit_readout(T("lbl_orbit_ap"), ape);
                } else {
                    orbit_readout(T("lbl_orbit_ap"), b);
                }
                fmt_duration(b, sizeof(b), o.period);
                orbit_readout(T("lbl_orbit_period"), b);
                fmt_angle(b, sizeof(b), o.E_anom);
                orbit_readout(T("lbl_orbit_E"), b);
                fmt_angle(b, sizeof(b), o.M_anom);
                orbit_readout(T("lbl_orbit_M"), b);
                fmt_duration(b, sizeof(b), o.t_pe);
                orbit_readout(T("lbl_orbit_tpe"), b);
                fmt_duration(b, sizeof(b), o.t_ap);
                orbit_readout(T("lbl_orbit_tap"), b);
            }

            snprintf(b, sizeof(b), "%.3e %s", o.h, T("unit_m2s"));
            orbit_readout(T("lbl_orbit_h"), b);
            snprintf(b, sizeof(b), "%.3e %s", o.energy, T("unit_jkg"));
            orbit_readout(T("lbl_orbit_energy"), b);
            fmt_speed(b, sizeof(b), o.v_mag);
            orbit_readout(T("lbl_orbit_speed"), b);
            fmt_speed(b, sizeof(b), o.v_r);
            orbit_readout(T("lbl_orbit_vr"), b);
            fmt_speed(b, sizeof(b), o.v_t);
            orbit_readout(T("lbl_orbit_vt"), b);
            fmt_angle(b, sizeof(b), o.gamma);
            orbit_readout(T("lbl_orbit_gamma"), b);
            /* The raw snapshot: the pos/vel that was analysed. */
            snprintf(b, sizeof(b), T("fmt_vec_m"), o.r.x, o.r.y, o.r.z);
            orbit_readout(T("lbl_orbit_r"), b);
            snprintf(b, sizeof(b), T("fmt_vec_ms"), o.v.x, o.v.y, o.v.z);
            orbit_readout(T("lbl_orbit_v"), b);
            snprintf(b, sizeof(b), "%.3e %s", o.mu, T("unit_m3s2"));
            orbit_readout(T("lbl_orbit_mu"), b);
        }
    }
    ImGui::End();
    set_panel_visible(st, PANEL_ORBIT, open);

    /* Push the refresh one-shot (the game computes the snapshot + clears it). */
    if (refresh_req) {
        SDL_LockMutex(st->mutex);
        st->orbit_refresh = true;
        st->orbit_body = sel_body;
        st->orbit_center = sel_center;
        st->version++;
        SDL_UnlockMutex(st->mutex);
        refresh_req = false;
    }
}

/* Firing control panel: the maneuver editor (KSP FlightPlanner burn). */
static void ui_firing_panel(UIState *st, bool *any_change) {
    static double burn_offset = 3600.0;
    static double dv[3] = {0, 0, 0};
    static int    ff_request = -1;   /* one-shot: burn-plot frame selection */
    static int    focus_request = -1;/* one-shot: focus a plan node */
    static bool   insert_req = false, delete_req = false;
    static bool   opt_go_req = false, opt_cancel_req = false;
    static int    opt_kind = 0;
    static double opt_target = 400.0e3;   /* 400 km altitude / degrees */
    static int    last_focus = -2;   /* focus we last anchored the editor to */
    static double fire_predict_seconds = UI_FIRE_PREDICT_DEFAULT_SECONDS;
    static int    burn_dir_edit = BURN_DIR_PROGRADE;
    static bool   auto_burn_req = false;   /* one-shot: AUTO BURN pressed */

    char last_action[160] = "";
    char firing_names[64][40];
    char cur_view_frame[40] = "";
    int fires = 0, n_ff = 0, cur_ff = 0;
    memset(firing_names, 0, sizeof(firing_names));
    int ui_burn_dir = BURN_DIR_PROGRADE;
    int plan_len = 0, focus_node = -1;
    double *node_times = NULL, *node_dv_mag = NULL;
    bool *node_anom = NULL;
    double focus_dv[3] = {0, 0, 0}, focus_offset = 0.0;
    SDL_LockMutex(st->mutex);
    snprintf(last_action, sizeof(last_action), "%s", st->last_action);
    fires = st->fires;
    n_ff = st->n_firing_frames;
    cur_ff = st->current_firing_frame;
    if (n_ff > 64) n_ff = 64;
    memcpy(firing_names, st->firing_names, sizeof(firing_names));
    snprintf(cur_view_frame, sizeof(cur_view_frame), "%s",
             st->current_frame_name);
    ui_burn_dir = st->burn_direction;
    /* Flight-plan node list + focus editor values (game -> UI).  The node
     * count is unlimited, so copy into dynamic local buffers sized exactly. */
    plan_len = st->plan_len;
    focus_node = st->focus_node;
    if (plan_len > 0 && st->node_cap > 0) {
        node_times = (double *)malloc(sizeof(double) * (size_t)plan_len);
        node_dv_mag = (double *)malloc(sizeof(double) * (size_t)plan_len);
        node_anom = (bool *)malloc(sizeof(bool) * (size_t)plan_len);
        if (node_times && node_dv_mag && node_anom) {
            for (int i = 0; i < plan_len && i < st->node_cap; i++) {
                node_times[i] = st->node_times[i];
                node_dv_mag[i] = st->node_dv_mag[i];
                node_anom[i] = st->node_anomalous[i];
            }
        }
    }
    for (int i = 0; i < 3; i++) focus_dv[i] = st->focus_dv[i];
    focus_offset = st->focus_offset;
    /* Adopt game-side changes (the Z/X/Shift/Ctrl keys write st->throttle /
     * st->burn_direction under the lock, so the widgets must follow them). */
    if (burn_dir_edit != ui_burn_dir) burn_dir_edit = ui_burn_dir;
    SDL_UnlockMutex(st->mutex);

    /* Adopt the game's pushed focus-node values into the editor whenever
     * they CHANGE and the user isn't actively typing in a field (don't fight
     * a live edit).  Re-anchoring only on a focus-index change left the
     * editor showing stale values after inserting a node, switching ships or
     * when a new node became the focus (the relative index often stays 0). */
    {
        bool editing_field = ImGui::IsAnyItemActive();
        bool focus_changed = (focus_node != last_focus);
        bool vals_changed =
            fabs(dv[0] - focus_dv[0]) > 1.0 ||
            fabs(dv[1] - focus_dv[1]) > 1.0 ||
            fabs(dv[2] - focus_dv[2]) > 1.0 ||
            fabs(burn_offset - focus_offset) > 30.0;
        if (!editing_field && (focus_changed || vals_changed)) {
            dv[0] = focus_dv[0];
            dv[1] = focus_dv[1];
            dv[2] = focus_dv[2];
            burn_offset = focus_offset;
        }
        last_focus = focus_node;
    }

    bool open = show_firing;
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(PANEL_SIZE[PANEL_FIRING], ImGuiCond_Always);
    ImGui::Begin("##firing", NULL,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar);
    {
        if (panel_header(T("title_firing"), PANEL_FIRING)) open = false;
        ImGui::Separator();
        const ImVec4 info(0.64f, 0.64f, 0.64f, 1.0f);   /* ultra cool grey */

        /* Node selector: one pill per node; the T/N/B axes below edit the
         * selected (focused) node.  The list is unlimited, so it lives in a
         * scrollable child (it never resizes the fixed panel). */
        ImGui::Spacing();
        ImGui::TextColored(info, "%s", T("lbl_plan_nodes"));
        if (plan_len > 0 && node_times && node_dv_mag && node_anom) {
            ImGui::BeginChild("##node_pills",
                              ImVec2(ImGui::GetContentRegionAvail().x, 58.0f),
                              false, ImGuiWindowFlags_None);
            for (int i = 0; i < plan_len; i++) {
                char pnum[16];
                char pill_id[24];   /* unique ImGui id per pill (they are the
                                     * same widget kind, repeated in a loop) */
                snprintf(pnum, sizeof(pnum), "%d", i + 1);
                snprintf(pill_id, sizeof(pill_id), "node_pill%d", i);
                if (PillButton(pnum, pill_id, ImVec2(28, 24),
                               focus_node == i, true)) {
                    focus_request = i;
                    *any_change = true;
                }
                ImGui::SameLine();
            }
            ImGui::EndChild();
            if (focus_node >= 0 && focus_node < plan_len) {
                double off = node_times[focus_node] - st->sim_time;
                char det[112];
                snprintf(det, sizeof(det), T("st_node_detail"),
                         focus_node + 1, off, node_dv_mag[focus_node],
                         node_anom[focus_node] ? T("st_node_anom") : "");
                ImGui::TextColored(info, "%s", det);
            }
        } else {
            ImGui::TextColored(info, "%s", T("st_no_nodes"));
        }
        if (PillButton(T("btn_insert_node"), "ins_node", ImVec2(110, 24), false, true)) {
            insert_req = true;
            *any_change = true;
        }
        ImGui::SameLine();
        if (PillButton(T("btn_del_node"), "del_node", ImVec2(110, 24), false,
                       plan_len > 0)) {
            delete_req = true;
            *any_change = true;
        }
        ImGui::Spacing();
        /* AUTO BURN: warp to the node, aim at it, execute it, shut down. */
        if (PillButton(T("btn_auto_burn"), "auto_burn", ImVec2(200, 26), false,
                       plan_len > 0)) {
            auto_burn_req = true;
            *any_change = true;
        }
        {
            int ab_state = 0;
            SDL_LockMutex(st->mutex);
            ab_state = st->auto_burn_state;
            SDL_UnlockMutex(st->mutex);
            if (ab_state == 1)
                ImGui::TextColored(info, "%s", T("st_auto_burn_warp"));
            else if (ab_state == 2) {
                const ImVec4 ok = ImGui::ColorConvertU32ToFloat4(COL_OK);
                ImGui::TextColored(ok, "%s", T("st_auto_burn_fire"));
            }
        }
        ImGui::Spacing();
        ImGui::Separator();

        /* Focused node editors: its burn time (T+) and T/N/B axes. */
        if (NumWidget(T("lbl_burn_offset"), &burn_offset, 0.0, 1e9, T("unit_s"),
                      COL_TEXT_DIM, -2.0, 6.0)) *any_change = true;
        ImGui::TextColored(info, "%s", T("lbl_dv_axes_hint"));
        ImGui::Spacing();
        if (NumWidget(T("lbl_dv_t"), &dv[0], -1e9, 1e9, T("unit_ms"), COL_TANGENT, -1.0, 6.0)) *any_change = true;
        if (NumWidget(T("lbl_dv_n"), &dv[1], -1e9, 1e9, T("unit_ms"), COL_NORMAL,  -1.0, 6.0)) *any_change = true;
        if (NumWidget(T("lbl_dv_b"), &dv[2], -1e9, 1e9, T("unit_ms"), COL_BINORMAL, -1.0, 6.0)) *any_change = true;
        ImGui::Spacing();
        ImGui::Separator();

        if (NumWidget(T("lbl_fire_predict"), &fire_predict_seconds, 0.0, 31536000.0,
                      T("unit_s"), COL_TEXT_DIM, 1.0, 5.0)) *any_change = true;
        ImGui::Spacing();
        ImGui::Separator();
        /* Burn-plot frame: which xxCI frame the Δv below is expressed in. */
        if (n_ff > 0) {
            const char *ff = (cur_ff >= 0 && cur_ff < n_ff) ? firing_names[cur_ff]
                                                            : firing_names[0];
            /* "##burn_plot" keeps the widget ID fixed while the shown name
             * changes (ImGui IDs must not vary with the display text).
             * Fill the fixed panel width: with resize disabled this cannot
             * feed back into the window size. */
            char blab[160];
            /* The "##burn_plot" suffix keeps the button ID fixed while the
             * shown name changes (ImGui IDs must not vary with the display
             * text), so the translated label is formatted first. */
            char bdisp[128];
            snprintf(bdisp, sizeof(bdisp), T("lbl_burn_plot"), ff);
            snprintf(blab, sizeof(blab), "%s##burn_plot", bdisp);
            if (ImGui::Button(blab, ImVec2(ImGui::GetContentRegionAvail().x,
                                           0.0f)))
                ImGui::OpenPopup("burn_plot_frame");
            if (ImGui::BeginPopup("burn_plot_frame")) {
                ImGui::TextColored(info, "%s", T("lbl_plot_frame"));
                ImGui::Separator();
                for (int i = 0; i < n_ff; i++) {
                    bool sel = (i == cur_ff);
                    if (ImGui::Selectable(firing_names[i], sel)) {
                        ff_request = i;
                        ImGui::CloseCurrentPopup();
                    }
                }
                ImGui::EndPopup();
            }
        }
        ImGui::Spacing();
        ImGui::Separator();

        /* Frame-mismatch warning (the burn-plot frame vs the view frame). */
        {
            const ImVec4 warn(1.0f, 0.72f, 0.25f, 1.0f);
            if (cur_view_frame[0] && cur_ff >= 0 && cur_ff < n_ff &&
                firing_names[cur_ff][0] &&
                strcmp(cur_view_frame, firing_names[cur_ff]) != 0) {
                char warn_buf[256];
                snprintf(warn_buf, sizeof(warn_buf), T("fire_frame_warn"),
                         firing_names[cur_ff], cur_view_frame);
                ImGui::TextColored(warn, "%s", warn_buf);
            }
        }
        ImGui::Spacing();
        ImGui::Separator();

        /* Optimizer: target a periapsis altitude or an inclination of the
         * coast after the focused node, then let the gradient descent adjust
         * the node's time + driving Δv. */
        {
            bool opt_running = false;
            double opt_progress = 0.0;
            double cur_pe = -1.0, cur_inc = -1.0;
            SDL_LockMutex(st->mutex);
            opt_running = st->opt_running;
            opt_progress = st->opt_progress;
            cur_pe = st->focus_pe_alt;
            cur_inc = st->focus_inc;
            SDL_UnlockMutex(st->mutex);

            {
                int n_bodies = st->n_body_names > 64 ? 64 : st->n_body_names;
                int tb = st->opt_target_body;
                const char *sel = (tb >= 0 && tb < n_bodies)
                                      ? st->body_names[tb]
                                      : T("opt_body_auto");
                char tlab[96];
                snprintf(tlab, sizeof(tlab), T("lbl_opt_target"), sel);
                ImGui::TextColored(info, "%s", tlab);
                /* Target BODY selector: which body the coast's periapsis /
                 * inclination is measured against (the OPTIMIZE(%s) label). */
                char olab[96];
                snprintf(olab, sizeof(olab), T("lbl_opt_target_body"), sel);
                if (ImGui::BeginCombo("##opt_target_body", olab)) {
                    if (ImGui::Selectable(T("opt_body_auto"), tb < 0)) {
                        tb = -1;
                        *any_change = true;
                    }
                    for (int i = 0; i < n_bodies; i++)
                        if (ImGui::Selectable(st->body_names[i], tb == i)) {
                            tb = i;
                            *any_change = true;
                        }
                    ImGui::EndCombo();
                }
                SDL_LockMutex(st->mutex);
                if (st->opt_target_body != tb) {
                    st->opt_target_body = tb;
                    *any_change = true;
                }
                SDL_UnlockMutex(st->mutex);
            }
            bool k0 = PillButton(T("btn_opt_pe"), "opt_pe", ImVec2(140, 24),
                                 opt_kind == 0, true);
            ImGui::SameLine();
            bool k1 = PillButton(T("btn_opt_inc"), "opt_inc", ImVec2(140, 24),
                                 opt_kind == 1, true);
            if ((k0 || k1) && !opt_running) {
                opt_kind = k0 ? 0 : 1;
                /* Push the kind immediately so the panel does not re-anchor to
                 * a stale game-side value (which made it flash back). */
                SDL_LockMutex(st->mutex);
                st->opt_kind = opt_kind;
                SDL_UnlockMutex(st->mutex);
                *any_change = true;
            }
            /* Current value of the coast after the focus node: what the
             * optimizer will move toward the target. */
            if (opt_kind == 0) {
                if (cur_pe >= 0.0) {
                    char cur[64];
                    snprintf(cur, sizeof(cur), T("st_opt_pe_now"), cur_pe / 1000.0);
                    ImGui::TextColored(info, "%s", cur);
                } else {
                    ImGui::TextColored(info, "%s", T("st_opt_na"));
                }
                if (NumWidget(T("lbl_opt_alt"), &opt_target, 0.0, 1e9, T("unit_m_lbl"),
                              COL_TEXT_DIM, 2.0, 6.0)) *any_change = true;
            } else {
                if (cur_inc >= 0.0) {
                    char cur[64];
                    snprintf(cur, sizeof(cur), T("st_opt_inc_now"),
                             cur_inc * 180.0 / 3.14159265358979323846);
                    ImGui::TextColored(info, "%s", cur);
                } else {
                    ImGui::TextColored(info, "%s", T("st_opt_na"));
                }
                if (NumWidget(T("lbl_opt_inc_deg"), &opt_target, 0.0, 180.0,
                              T("unit_deg"), COL_TEXT_DIM, 2.0, 6.0))
                    *any_change = true;
            }
            if (opt_running) {
                if (PillButton(T("btn_opt_cancel"), "opt_cancel", ImVec2(140, 26),
                               false, true)) {
                    opt_cancel_req = true;
                    *any_change = true;
                }
                ImGui::ProgressBar((float)opt_progress,
                                   ImVec2(ImGui::GetContentRegionAvail().x, 14.0f),
                                   "");
            } else {
                if (PillButton(T("btn_opt_go"), "opt_go", ImVec2(140, 26), false,
                               plan_len > 0 && focus_node >= 0)) {
                    opt_go_req = true;
                    *any_change = true;
                }
            }
        }
        ImGui::Spacing();
        ImGui::Separator();

        /* Game feedback line (what the last action did).  Single line: a
         * long message is trimmed to the fixed panel's right edge. */
        if (fires > 0 || last_action[0]) {
            ImGui::Spacing();
            ImGui::Separator();
            if (last_action[0]) {
                char la[160];
                fit_to_width(la, sizeof(la), last_action,
                             ImGui::GetContentRegionAvail().x);
                if (la[0]) ImGui::TextColored(info, "%s", la);
            }
            if (fires > 0) ImGui::TextColored(info, T("msg_burns_count"), fires);
        }
    }
    ImGui::End();
    set_panel_visible(st, PANEL_FIRING, open);
    free(node_times);
    free(node_dv_mag);
    free(node_anom);

    /* Push control changes to shared state (under lock). */
    SDL_LockMutex(st->mutex);
    if (fabs(st->burn_offset - burn_offset) > 1e-6) {
        st->burn_offset = burn_offset;
        *any_change = true;
    }
    if (fabs(st->fire_predict_seconds - fire_predict_seconds) > 1e-9) {
        st->fire_predict_seconds = fire_predict_seconds;
        *any_change = true;
    }
    for (int i = 0; i < 3; i++)
        if (fabs(st->dv[i] - dv[i]) > 1e-6) { st->dv[i] = dv[i]; *any_change = true; }
    if (ff_request >= 0) {
        if (st->firing_frame_request != ff_request) {
            st->firing_frame_request = ff_request;
            *any_change = true;
        }
        ff_request = -1;
    }
    if (focus_request >= 0) {
        st->focus_node_request = focus_request;
        focus_request = -1;
        *any_change = true;
    }
    if (insert_req) {
        st->node_insert = true;
        insert_req = false;
        *any_change = true;
    }
    if (delete_req) {
        st->node_delete = true;
        delete_req = false;
        *any_change = true;
    }
    if (opt_go_req) {
        st->opt_kind = opt_kind;
        st->opt_target = (opt_kind == 1)
                             ? opt_target * 3.14159265358979323846 / 180.0
                             : opt_target;
        st->opt_request = true;
        opt_go_req = false;
        *any_change = true;
    }
    if (opt_cancel_req) {
        st->opt_cancel = true;
        opt_cancel_req = false;
        *any_change = true;
    }
    if (st->burn_direction != burn_dir_edit) {
        st->burn_direction = burn_dir_edit;
        *any_change = true;
    }
    if (auto_burn_req) {
        st->auto_burn_request = true;
        auto_burn_req = false;
        *any_change = true;
    }
    if (*any_change) st->version++;
    SDL_UnlockMutex(st->mutex);
}

/* A.S.S. panel: the 7 manual-burn steering directions as flip buttons.  The
 * six orbital directions are resolved in the ship's LOCAL orbital frame
 * (the osculating orbit around the body it currently orbits): prograde is the
 * velocity tangent that raises Ap, retrograde lowers it, radial in/out move
 * Pe and normal/anti-normal rotate the inclination - they never follow the
 * burn-plot frame.  The active direction is lit green; clicking it again
 * flips to the opposite pair (prograde <-> retrograde, radial in <-> out,
 * normal <-> anti-normal, and the node toggles back to the default prograde). */
static void ui_ass_panel(UIState *st, bool *any_change) {
    int burn_dir_edit = BURN_DIR_PROGRADE;
    SDL_LockMutex(st->mutex);
    burn_dir_edit = st->burn_direction;
    SDL_UnlockMutex(st->mutex);
    if (burn_dir_edit < 0 || burn_dir_edit >= BURN_DIR_COUNT)
        burn_dir_edit = BURN_DIR_PROGRADE;

    bool open = show_ass;
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(PANEL_SIZE[PANEL_ASS], ImGuiCond_Always);
    ImGui::Begin("##ass", NULL,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar);
    {
        const ImVec4 info(0.64f, 0.64f, 0.64f, 1.0f);
        const ImVec4 lit = ImGui::ColorConvertU32ToFloat4(COL_OK);
        if (panel_header(T("title_ass"), PANEL_ASS)) open = false;
        ImGui::Separator();
        ImGui::TextColored(info, "%s", T("lbl_ass_hint"));
        ImGui::Spacing();

        /* SAS targets: the probe core's reaction wheel steers the craft's
         * nose (att_fwd) toward the lit direction at a finite rate; the
         * manual-burn thrust then follows the nose. */
        struct { const char *label; const char *id; int dir; }
            btns[7] = {
            {T("lbl_dir_node"),        "ass_node",      BURN_DIR_NODE},
            {T("lbl_dir_prograde"),    "ass_pro",       BURN_DIR_PROGRADE},
            {T("lbl_dir_retrograde"),  "ass_retro",     BURN_DIR_RETROGRADE},
            {T("lbl_dir_radial_in"),   "ass_radin",     BURN_DIR_RADIAL_IN},
            {T("lbl_dir_radial_out"),  "ass_radout",    BURN_DIR_RADIAL_OUT},
            {T("lbl_dir_normal"),      "ass_normal",    BURN_DIR_NORMAL},
            {T("lbl_dir_antinormal"),  "ass_antinorm",  BURN_DIR_ANTINORMAL},
        };
        for (int i = 0; i < 7; i++) {
            if (i > 0 && i % 3 != 0) ImGui::SameLine();
            bool active = (burn_dir_edit == btns[i].dir);
            if (PillButton(btns[i].label, btns[i].id, ImVec2(100, 40), active,
                           true)) {
                burn_dir_edit = btns[i].dir;
                *any_change = true;
            }
        }

        ImGui::Spacing();
        ImGui::Separator();
        static const char *dir_names[BURN_DIR_COUNT];
        dir_names[BURN_DIR_PROGRADE]      = T("lbl_dir_prograde");
        dir_names[BURN_DIR_RETROGRADE]    = T("lbl_dir_retrograde");
        dir_names[BURN_DIR_NORMAL]        = T("lbl_dir_normal");
        dir_names[BURN_DIR_ANTINORMAL]    = T("lbl_dir_antinormal");
        dir_names[BURN_DIR_RADIAL_IN]     = T("lbl_dir_radial_in");
        dir_names[BURN_DIR_RADIAL_OUT]    = T("lbl_dir_radial_out");
        dir_names[BURN_DIR_NODE]          = T("lbl_dir_node");
        ImGui::TextColored(lit, T("st_ass_steer"), dir_names[burn_dir_edit]);
        ImGui::TextColored(info, "%s", T("lbl_sas_hint"));
    }
    ImGui::End();
    set_panel_visible(st, PANEL_ASS, open);

    SDL_LockMutex(st->mutex);
    if (st->burn_direction != burn_dir_edit) {
        st->burn_direction = burn_dir_edit;
        *any_change = true;
    }
    if (*any_change) st->version++;
    SDL_UnlockMutex(st->mutex);
}

/* WARP panel: a "warp to" selector (PE / AP / AN / DN / maneuver node).  The
 * game warps toward the chosen time with a smooth smart rate that slows down
 * as it approaches, so it lands on the target without overshooting. */
static void ui_warp_panel(UIState *st, bool *any_change) {
    double warp_rate = 0.0, remaining = 0.0;
    int warp_to_active = WARP_TO_NONE;
    bool node_armed = false;
    SDL_LockMutex(st->mutex);
    warp_rate = st->warp_rate;
    warp_to_active = st->warp_to_active;
    remaining = st->warp_to_remaining;
    node_armed = st->node_armed;
    SDL_UnlockMutex(st->mutex);
    if (warp_to_active < WARP_TO_PE || warp_to_active > WARP_TO_NODE)
        warp_to_active = WARP_TO_NONE;

    static int warp_target_edit = WARP_TO_PE;
    if (warp_target_edit < WARP_TO_PE || warp_target_edit > WARP_TO_NODE)
        warp_target_edit = WARP_TO_PE;

    static const char *wt_names[WARP_TO_NODE + 1] = {
        T("lbl_warp_pe"), T("lbl_warp_ap"), T("lbl_warp_an"),
        T("lbl_warp_dn"), T("lbl_warp_node")};
    static int request = -99;   /* nothing pushed this frame */

    bool open = show_warp;
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(PANEL_SIZE[PANEL_WARP], ImGuiCond_Always);
    ImGui::Begin("##warp", NULL,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar);
    {
        const ImVec4 info(0.64f, 0.64f, 0.64f, 1.0f);
        const ImVec4 lit = ImGui::ColorConvertU32ToFloat4(COL_OK);
        if (panel_header(T("title_warp"), PANEL_WARP)) open = false;
        ImGui::Separator();

        /* Target selector. */
        ImGui::TextColored(info, "%s", T("lbl_warp_target"));
        char wlab[128];
        snprintf(wlab, sizeof(wlab), "%s##warp_target", wt_names[warp_target_edit]);
        if (ImGui::Button(wlab, ImVec2(ImGui::GetContentRegionAvail().x, 0.0f)))
            ImGui::OpenPopup("warp_target_popup");
        if (ImGui::BeginPopup("warp_target_popup")) {
            for (int i = WARP_TO_PE; i <= WARP_TO_NODE; i++) {
                const bool avail = (i != WARP_TO_NODE) || node_armed;
                if (ImGui::Selectable(wt_names[i], i == warp_target_edit,
                                      avail ? 0 : ImGuiSelectableFlags_Disabled)) {
                    warp_target_edit = i;
                    ImGui::CloseCurrentPopup();
                }
            }
            ImGui::EndPopup();
        }
        ImGui::Spacing();

        /* Warp To / Cancel (the active warp-to lights the button green). */
        if (PillButton(T("btn_warp_go"), "warp_go", ImVec2(140, 28),
                       warp_to_active >= 0, true))
            request = warp_target_edit;
        ImGui::SameLine();
        if (PillButton(T("btn_warp_cancel"), "warp_cancel", ImVec2(140, 28),
                       false, warp_to_active >= 0))
            request = WARP_TO_NONE;
        ImGui::Spacing();
        ImGui::Separator();

        /* Status readout: active target, ETA, effective rate. */
        if (warp_to_active >= 0) {
            char eta[48];
            format_warp_step(remaining, eta, sizeof(eta));
            ImGui::TextColored(lit, T("st_warp_to"), wt_names[warp_to_active]);
            ImGui::TextColored(lit, T("st_warp_eta"), eta);
            ImGui::TextColored(lit, T("st_warp_rate"), warp_rate);
        } else {
            ImGui::TextColored(info, "%s", T("st_warp_idle"));
        }
    }
    ImGui::End();
    set_panel_visible(st, PANEL_WARP, open);

    if (request != -99) {
        SDL_LockMutex(st->mutex);
        if (st->warp_to_request != request) {
            st->warp_to_request = request;
            *any_change = true;
            st->version++;
        }
        SDL_UnlockMutex(st->mutex);
        request = -99;   /* one-shot per click: never re-push a stale target */
    }
}

/* Frame select panel: the reference-frame tree (a la the KSP adapter's
 * selector).  Bodies are foldable rows (+/-); the current frame's branch is
 * always shown, like the adapter's pinning keeps its subtree visible. */
static void ui_frame_panel(UIState *st, bool *any_change) {
    UIFrameRow rows[UI_MAX_FRAME_ROWS];
    int n = 0, current = 0;
    memset(rows, 0, sizeof(rows));
    SDL_LockMutex(st->mutex);
    n = st->n_frame_rows;
    current = st->current_frame;
    memcpy(rows, st->frame_rows, sizeof(rows));
    SDL_UnlockMutex(st->mutex);
    if (n > UI_MAX_FRAME_ROWS) n = UI_MAX_FRAME_ROWS;

    static int request = -1;
    bool open = show_frame;
    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(PANEL_SIZE[PANEL_FRAME], ImGuiCond_Always);
    ImGui::Begin("##frame", NULL,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar);
    {
        if (panel_header(T("title_frame"), PANEL_FRAME)) open = false;
        ImGui::Separator();
        const ImVec4 info(0.64f, 0.64f, 0.64f, 1.0f);
        ImGui::TextColored(info, "%s", T("lbl_reference_frame"));
        ImGui::Separator();
        /* Fill the fixed panel: with resize disabled this cannot feed back
         * into the window size, so the tree gets every spare pixel. */
        ImGui::BeginChild("##frame_list", ImGui::GetContentRegionAvail(), true);
        for (int i = 0; i < n; i++) {
            const UIFrameRow *r = &rows[i];
            if (r->slot < 0) {
                /* Fold header: the current frame's ancestors stay open.
                 * NB: every header draws "+"/"-"; give each a unique ID
                 * (ImGui IDs are window+label scoped and must not repeat). */
                bool forced = frame_row_contains(rows, n, i, current);
                bool expanded = forced ||
                                (r->expand_key >= 0 && r->expand_key < 64 &&
                                 g_frame_expanded[r->expand_key]);
                ImGui::SetCursorPosX(8.0f + 14.0f * r->depth);
                ImGui::PushID(r->expand_key);
                if (ImGui::SmallButton(expanded ? "-" : "+")) {
                    if (r->expand_key >= 0 && r->expand_key < 64)
                        g_frame_expanded[r->expand_key] =
                            !g_frame_expanded[r->expand_key];
                }
                ImGui::PopID();
                ImGui::SameLine();
                ImGui::TextColored(info, "%s", r->label);
                if (!expanded)
                    while (i + 1 < n && rows[i + 1].depth > r->depth) i++;
            } else {
                bool sel = (r->slot == current);
                ImGui::SetCursorPosX(8.0f + 14.0f * r->depth);
                if (ImGui::Selectable(r->label, sel, 0,
                                      ImVec2(ImGui::GetContentRegionAvail().x,
                                             0.0f)))
                    request = r->slot;
                if (sel) {
                    ImGui::SetItemDefaultFocus();
                    if (ImGui::IsWindowAppearing()) ImGui::SetScrollHereY();
                }
            }
        }
        ImGui::EndChild();
    }
    ImGui::End();
    set_panel_visible(st, PANEL_FRAME, open);

    if (request >= 0) {
        SDL_LockMutex(st->mutex);
        if (st->frame_request != request) {
            st->frame_request = request;
            *any_change = true;
            st->version++;
        }
        SDL_UnlockMutex(st->mutex);
        request = -1;
    }
}

/* Consume a game->UI panel toggle (the orbit-map M hotkey). */
static void consume_panel_toggles(UIState *st) {
    int tp;
    SDL_LockMutex(st->mutex);
    tp = st->toggle_panel;
    st->toggle_panel = 0;
    SDL_UnlockMutex(st->mutex);
    if (tp == 1)      set_panel_visible(st, PANEL_MAIN, !show_main);
    else if (tp == 2) set_panel_visible(st, PANEL_FIRING, !show_firing);
    else if (tp == 3) set_panel_visible(st, PANEL_FRAME, !show_frame);
    else if (tp == 4) set_panel_visible(st, PANEL_ORBIT, !show_orbit);
    else if (tp == 5) set_panel_visible(st, PANEL_ASS, !show_ass);
    else if (tp == 6) set_panel_visible(st, PANEL_WARP, !show_warp);
}

/* Per-panel render throttling state (see render_all_panels).  Declared here
 * because dispatch_event below also records pending-input timestamps. */
static Uint32 g_last_render[PANEL_COUNT] = {0};
static Uint32 g_last_event[PANEL_COUNT] = {0};
static bool   g_shown[PANEL_COUNT] = {false};

/* Route one forwarded SDL event to the ImGui context that owns the window it
 * targets (each context's backend only knows its own window).  A WM close of
 * a panel window hides that panel. */
static void dispatch_event(const SDL_Event *e) {
    Uint32 wid = 0;
    switch (e->type) {
    case SDL_WINDOWEVENT:   wid = e->window.windowID; break;
    case SDL_MOUSEMOTION:   wid = e->motion.windowID; break;
    case SDL_MOUSEWHEEL:    wid = e->wheel.windowID; break;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP: wid = e->button.windowID; break;
    case SDL_KEYDOWN:
    case SDL_KEYUP:
    case SDL_TEXTINPUT: {
        SDL_Window *fw = SDL_GetKeyboardFocus();
        wid = fw ? SDL_GetWindowID(fw) : 0;
        break;
    }
    default: break;
    }

    if (e->type == SDL_WINDOWEVENT && e->window.event == SDL_WINDOWEVENT_CLOSE)
        for (int i = 0; i < PANEL_COUNT; i++)
            if (g_ui_st && g_ui_wins[i] && SDL_GetWindowID(g_ui_wins[i]) == wid)
                set_panel_visible(g_ui_st, i, false);

    for (int i = 0; i < PANEL_COUNT; i++) {
        if (!g_ctx[i] || !g_ui_wins[i]) continue;
        if (wid != SDL_GetWindowID(g_ui_wins[i])) continue;
        ImGui::SetCurrentContext(g_ctx[i]);
        g_last_event[i] = SDL_GetTicks();   /* panel has pending input to draw */
        /* Time-warp rate keys ('>' '<' and the arrow keys) work even when a
         * panel window has the keyboard focus (a freshly-shown panel can
         * take focus on X11): forward them to the game as a one-shot rate
         * change, unless ImGui is actively editing text and wants the
         * keyboard (the NumWidget overlay).  The game handles the same keys
         * directly when IT has focus, so nothing is double-applied. */
        if (e->type == SDL_KEYDOWN && g_ui_st) {
            SDL_Keycode k = e->key.keysym.sym;
            int up = g_ui_st->warp_key_up, up2 = g_ui_st->warp_key_up2;
            int dn = g_ui_st->warp_key_down, dn2 = g_ui_st->warp_key_down2;
            int delta = (k == up || (up2 && k == up2)) ? +1 :
                        (k == dn || (dn2 && k == dn2)) ? -1 : 0;
            if (delta != 0 && !ImGui::GetIO().WantCaptureKeyboard) {
                SDL_LockMutex(g_ui_st->mutex);
                g_ui_st->warp_rate_delta += delta;
                g_ui_st->version++;
                SDL_UnlockMutex(g_ui_st->mutex);
                return;
            }
        }
        ImGui_ImplSDL2_ProcessEvent(e);
        return;
    }
}

/* Per-panel render cadence.  Hidden panels are skipped entirely.  Every VISIBLE
 * panel re-renders at the display cadence (~60 fps) so the live readouts (sim
 * clock, ship |v|, frame names, burn state) track the sim, and immediately on
 * input (hover/click feedback) or an animation tick (orbit AUTO bar, warp
 * countdown).  The 8 ms gate caps the rate; with no panels visible the thread
 * idles at the 500 ms background cadence instead (see ui_thread_main). */
static void render_all_panels(UIState *st, bool *any_change) {
    consume_panel_toggles(st);
    /* The GAME thread shows/hides panels by writing panel_want[] directly
     * (e.g. opening the BUILD designer, or hiding it when the sim session
     * starts), bypassing set_panel_visible - so the UI-side show statics
     * would go stale and short-circuit a later UI-initiated close (the
     * header x button calls set_panel_visible, which no-ops when its static
     * already reads the requested value).  Re-sync the statics from the
     * game's requests every pass. */
    for (int i = 0; i < PANEL_COUNT; i++) {
        bool want;
        SDL_LockMutex(st->mutex);
        want = st->panel_want[i];
        SDL_UnlockMutex(st->mutex);
        if (*panel_show(i) != want) {
            *panel_show(i) = want;
            if (want) g_shown[i] = false;   /* force a fresh paint */
        }
    }
    const Uint32 now = SDL_GetTicks();
    for (int i = 0; i < PANEL_COUNT; i++) {
        if (!g_ctx[i] || !g_ui_wins[i] || !g_ui_rens[i]) continue;
        const bool shown = (SDL_GetWindowFlags(g_ui_wins[i]) & SDL_WINDOW_SHOWN) != 0;
        if (!shown) { g_shown[i] = false; continue; }
        const bool need =
            !g_shown[i] ||                              /* just shown */
            g_last_event[i] > g_last_render[i] ||       /* pending input */
            now - g_last_render[i] >= 8 ||              /* live cadence (>=60 fps) */
            panels_need_animation(st);                  /* AUTO / countdown */
        g_shown[i] = true;
        if (!need) continue;
        g_last_render[i] = now;
        ImGui::SetCurrentContext(g_ctx[i]);
        ImGui_ImplSDL2_NewFrame();
        ImGui_ImplSDLRenderer2_NewFrame();
        /* Panels are fixed-size (see PANEL_SIZE): the ImGui window is pinned
         * to the OS window size and resize is disabled, so there is no
         * content -> window feedback to fight anymore. */
        ImGui::NewFrame();
        switch (i) {
        case PANEL_MAIN:   ui_main_panel(st, any_change); break;
        case PANEL_FIRING: ui_firing_panel(st, any_change); break;
        case PANEL_FRAME:  ui_frame_panel(st, any_change); break;
        case PANEL_ORBIT:  ui_orbit_panel(st, any_change); break;
        case PANEL_ASS:    ui_ass_panel(st, any_change); break;
        case PANEL_WARP:   ui_warp_panel(st, any_change); break;
        }
        ImGui::Render();
        /* Clear to transparent when the ARGB visual is active; the panel
         * colour below is the fallback when per-pixel alpha is unavailable. */
        SDL_SetRenderDrawColor(g_ui_rens[i], 0x36, 0x37, 0x37, 0);
        SDL_RenderClear(g_ui_rens[i]);
        ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), g_ui_rens[i]);
        SDL_RenderPresent(g_ui_rens[i]);
    }
    if (g_ctx[PANEL_MAIN]) ImGui::SetCurrentContext(g_ctx[PANEL_MAIN]);
    /* The OS windows are shown/hidden by the game thread
     * (ui_sync_panel_windows); the UI thread only decides the desired
     * visibility and renders. */
}

/* ------------------------------------------------------------------ */
/* UI thread: owns the ImGui contexts + render loop.  The windows and  */
/* renderers are created in the MAIN thread (ui_start) because SDL2's  */
/* X11 video driver is not thread-safe: two threads creating windows   */
/* concurrently deadlock on SDL's internal locks.                      */
/* ------------------------------------------------------------------ */
struct UiThreadArg {
    UIState *st;
};
static UiThreadArg g_uarg;

static int ui_thread_main(void *arg) {
    UIState *st = ((UiThreadArg *)arg)->st;

    /* One Dear ImGui context per panel window. */
    for (int i = 0; i < PANEL_COUNT; i++) {
        if (!g_ui_wins[i] || !g_ui_rens[i]) continue;
        g_ctx[i] = ImGui::CreateContext();
        ImGui::SetCurrentContext(g_ctx[i]);
        ImGui::GetIO().IniFilename = NULL;   /* fixed layout; nothing to persist */
        ImGui_ImplSDL2_InitForSDLRenderer(g_ui_wins[i], g_ui_rens[i]);
        ImGui_ImplSDLRenderer2_Init(g_ui_rens[i]);
        setup_fonts();
        setup_style();
    }
    if (g_ctx[PANEL_MAIN]) ImGui::SetCurrentContext(g_ctx[PANEL_MAIN]);
    fprintf(stderr, "ui: panel windows up (%d)\n", (int)st->n_windows);

    /* Warm-up: paint every panel a few times so the first frame is complete
     * even before any input arrives. */
    for (int r = 0; r < 3; r++) {
        bool any = false;
        render_all_panels(st, &any);
    }

    while (true) {
        bool running;
        SDL_LockMutex(st->mutex); running = st->running; SDL_UnlockMutex(st->mutex);
        if (!running) break;

        /* Drain forwarded events.  The wait doubles as the idle render cadence:
         * a visible panel re-renders at ~60 fps so the live readouts track the
         * sim (the game pushes telemetry every frame while time flows); with no
         * panel visible the thread idles at the 500 ms background cadence. */
        SDL_LockMutex(g_ev_mutex);
        SDL_CondWaitTimeout(g_ev_cond, g_ev_mutex,
                            ui_needs_fast_cadence(st) ? 16 : 500);
        while (g_ev_head != g_ev_tail) {
            SDL_Event e = g_ev_ring[g_ev_tail];
            g_ev_tail = (g_ev_tail + 1) & 127;
            dispatch_event(&e);
        }
        SDL_UnlockMutex(g_ev_mutex);

        /* Re-check before rendering: ui_stop may have set running=false while
         * the thread was draining events, and skipping the render here lets
         * the thread exit without one last (possibly X11-blocking) pass. */
        SDL_LockMutex(st->mutex); running = st->running; SDL_UnlockMutex(st->mutex);
        if (!running) break;

        /* Render the visible panels at the display cadence (~60 fps).  These
         * are small windows, so the cost is trivial, and the panels never
         * resize (fixed sizes), so there is no surface-rebuild race anymore. */
        {
            bool any = false;
            render_all_panels(st, &any);

            if (any) {
                SDL_Event ev;
                memset(&ev, 0, sizeof(ev));
                ev.type = SDL_USEREVENT;       /* wake the game's idle wait */
                SDL_PushEvent(&ev);
            }
        }
    }

    for (int i = 0; i < PANEL_COUNT; i++) {
        if (!g_ctx[i]) continue;
        ImGui::SetCurrentContext(g_ctx[i]);
        ImGui_ImplSDLRenderer2_Shutdown();
        ImGui_ImplSDL2_Shutdown();
        ImGui::DestroyContext();
        g_ctx[i] = NULL;
    }
    g_ui_exited = true;   /* the stop-join polls this before reaping resources */
    return 0;   /* windows & renderers are destroyed by ui_stop (main thread) */
}
/* ------------------------------------------------------------------ */
/* C API (called from the game thread).                                */
/* ------------------------------------------------------------------ */
void ui_start(UIState *st) {
    g_ui_hung = false;               /* a new run is fresh */
    g_ui_exited = false;
    memset(st, 0, sizeof(*st));
    st->frame_request = -1;          /* nothing selected until the UI says so */
    st->firing_frame_request = -1;
    st->warp_to_request = WARP_TO_NOREQ;
    st->panel_want[PANEL_MAIN] = true;   /* only the main panel starts visible */
    g_ui_st = st;
    st->mutex = SDL_CreateMutex();
    g_ev_mutex = SDL_CreateMutex();
    g_ev_cond = SDL_CreateCond();
    g_ev_head = g_ev_tail = 0;

    /* Create the panel windows + renderers HERE, in the main thread:
     * SDL2's X11 video driver is not thread-safe and two threads creating
     * windows concurrently deadlock.  Each panel is its own borderless,
     * always-on-top, per-pixel-transparent OS window that the user can drag
     * anywhere; the UI thread only renders them. */
    maybe_enable_x11_transparency();
    static const char *titles[PANEL_COUNT] = {T("title_main"), T("title_firing"),
                                              T("title_frame"), T("title_orbit"),
                                              T("title_ass"),   T("title_warp")};
    static const int px[PANEL_COUNT] = {40, 40, 480, 820, 40, 880};
    static const int py[PANEL_COUNT] = {40, 470, 40, 40, 320, 40};
    for (int i = 0; i < PANEL_COUNT; i++) {
        /* Fixed size at creation and never resized afterwards: the panels
         * must not be dynamically resized (see PANEL_SIZE). */
        g_ui_wins[i] = SDL_CreateWindow(
            titles[i], px[i], py[i], (int)PANEL_SIZE[i].x, (int)PANEL_SIZE[i].y,
            SDL_WINDOW_BORDERLESS | SDL_WINDOW_ALWAYS_ON_TOP |
            SDL_WINDOW_SKIP_TASKBAR);
        if (!g_ui_wins[i]) {
            fprintf(stderr, "ui: SDL_CreateWindow(%s) failed: %s\n",
                    titles[i], SDL_GetError());
            break;
        }
        /* Software renderer on purpose: it draws into the ARGB window surface
         * (real per-pixel transparency) without needing a GL context. */
        g_ui_rens[i] = SDL_CreateRenderer(g_ui_wins[i], -1, SDL_RENDERER_SOFTWARE);
        if (!g_ui_rens[i]) {
            fprintf(stderr, "ui: SDL_CreateRenderer(%s) failed: %s\n",
                    titles[i], SDL_GetError());
            SDL_DestroyWindow(g_ui_wins[i]);
            g_ui_wins[i] = NULL;
            break;
        }
        SDL_SetRenderDrawBlendMode(g_ui_rens[i], SDL_BLENDMODE_BLEND);
        st->window_ids[st->n_windows++] = SDL_GetWindowID(g_ui_wins[i]);
    }
    if (st->n_windows == 0) {
        st->running = false;
        return;
    }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");

    g_uarg.st = st;
    st->running = true;
    g_thread = SDL_CreateThread(ui_thread_main, "ui", &g_uarg);
    if (!g_thread) {
        fprintf(stderr, "ui: SDL_CreateThread failed: %s\n", SDL_GetError());
        st->running = false;
    }
}

void ui_stop(UIState *st) {
    if (!st->mutex) return;   /* already stopped (e.g. Title Screen teardown) */
    SDL_LockMutex(st->mutex);
    st->running = false;
    SDL_UnlockMutex(st->mutex);
    if (g_ev_cond) SDL_CondBroadcast(g_ev_cond);
    if (g_thread) {
        /* Bounded join: the thread must fully exit before its windows,
         * renderers and mutexes can be torn down, but SDL_WaitThread has no
         * timeout and a thread stuck in a video-driver call (X11) would
         * freeze the Title Screen forever.  Wait a short grace period for
         * g_ui_exited; if it never appears, LEAK the UI (the stuck thread
         * still owns the resources) and disable the UI instead of freezing. */
        for (int i = 0; i < 250 && !g_ui_exited; i++)
            SDL_Delay(10);              /* up to ~2.5 s */
        if (g_ui_exited) {
            SDL_WaitThread(g_thread, NULL);
            g_thread = NULL;
        } else {
            g_ui_hung = true;
            fprintf(stderr, "ui: thread did not stop in time - UI disabled\n");
        }
    }
    if (g_ui_hung) {
        /* The thread is stuck and still owns every resource: leave them
         * alone (leak) and make the game's UI guards reject all use. */
        st->mutex = NULL;
        g_ev_cond = NULL;
        g_ev_mutex = NULL;
        return;
    }
    /* Destroy windows + renderers here (main thread): SDL cleanup is not
     * thread-safe either. */
    for (int i = 0; i < PANEL_COUNT; i++) {
        if (g_ui_rens[i]) { SDL_DestroyRenderer(g_ui_rens[i]); g_ui_rens[i] = NULL; }
        if (g_ui_wins[i]) { SDL_DestroyWindow(g_ui_wins[i]); g_ui_wins[i] = NULL; }
    }
    SDL_DestroyMutex(st->mutex);
    st->mutex = NULL;
    if (g_ev_cond) { SDL_DestroyCond(g_ev_cond); g_ev_cond = NULL; }
    if (g_ev_mutex) { SDL_DestroyMutex(g_ev_mutex); g_ev_mutex = NULL; }
}

bool ui_has_window(UIState *st, Uint32 window_id) {
    bool has = false;
    SDL_LockMutex(st->mutex);
    for (int i = 0; i < st->n_windows; i++)
        if (st->window_ids[i] == window_id) { has = true; break; }
    SDL_UnlockMutex(st->mutex);
    return has;
}

void ui_forward_event(const SDL_Event *e) {
    if (!g_ev_mutex) return;
    SDL_LockMutex(g_ev_mutex);
    int next = (g_ev_head + 1) & 127;
    if (next != g_ev_tail) {        /* drop if the ring is full */
        g_ev_ring[g_ev_head] = *e;
        g_ev_head = next;
    }
    SDL_CondSignal(g_ev_cond);
    SDL_UnlockMutex(g_ev_mutex);
}

void ui_request_stop(UIState *st) {
    SDL_LockMutex(st->mutex);
    st->running = false;
    SDL_UnlockMutex(st->mutex);
    if (g_ev_cond) SDL_CondBroadcast(g_ev_cond);
}

bool ui_poll(UIState *st, uint64_t *last_seen, UIState *out) {
    bool changed = false;
    SDL_LockMutex(st->mutex);
    if (st->version != *last_seen) {
        *out = *st;
        *last_seen = st->version;
        changed = true;
    }
    SDL_UnlockMutex(st->mutex);
    return changed;
}

void ui_feedback(UIState *st, const char *fmt, ...) {
    va_list ap;
    SDL_LockMutex(st->mutex);
    va_start(ap, fmt);
    vsnprintf(st->last_action, sizeof(st->last_action), fmt, ap);
    va_end(ap);
    st->version++;
    if (g_ev_cond) SDL_CondSignal(g_ev_cond);
    SDL_UnlockMutex(st->mutex);
}

void ui_update_telemetry(UIState *st, double sim_time, double ship_vel_mag,
                         int current_frame, int current_firing_frame,
                         const char *current_frame_name, int pred_exp,
                         int body_pred_exp,
                         double fuel_kg, double dry_mass, double thrust,
                         double isp, double burn_duration, double dv_used,
                         double twr, int burn_state, bool engine_solid,
                         double skin_temp, double skin_temp_max) {
    SDL_LockMutex(st->mutex);
    st->sim_time = sim_time;
    st->ship_vel_mag = ship_vel_mag;
    st->current_frame = current_frame;
    st->current_firing_frame = current_firing_frame;
    snprintf(st->current_frame_name, sizeof(st->current_frame_name), "%s",
             current_frame_name ? current_frame_name : "");
    st->pred_exp = pred_exp;
    st->body_pred_exp = body_pred_exp;
    st->fuel_kg = fuel_kg;
    st->dry_mass = dry_mass;
    st->thrust = thrust;
    st->isp = isp;
    st->burn_duration = burn_duration;
    st->dv_used = dv_used;
    st->twr = twr;
    st->burn_state = burn_state;
    st->engine_solid = engine_solid;
    st->skin_temp = skin_temp;
    st->skin_temp_max = skin_temp_max;
    if (g_ev_cond) SDL_CondSignal(g_ev_cond);
    SDL_UnlockMutex(st->mutex);
}

void ui_update_plan(UIState *st, int plan_len, const double *node_times,
                    const double *node_dv_mag, const bool *node_anomalous,
                    int focus_node, const double focus_dv[3],
                    double focus_offset, double focus_pe_alt,
                    double focus_inc) {
    SDL_LockMutex(st->mutex);
    st->plan_len = plan_len < 0 ? 0 : plan_len;
    /* Grow the dynamic node arrays to fit (plans are unlimited). */
    if (st->plan_len > st->node_cap) {
        int ncap = st->node_cap > 0 ? st->node_cap : 8;
        while (ncap < st->plan_len) ncap *= 2;
        st->node_times = (double *)realloc(st->node_times,
                                           sizeof(double) * (size_t)ncap);
        st->node_dv_mag = (double *)realloc(st->node_dv_mag,
                                            sizeof(double) * (size_t)ncap);
        st->node_anomalous = (bool *)realloc(st->node_anomalous,
                                             sizeof(bool) * (size_t)ncap);
        if (st->node_times && st->node_dv_mag && st->node_anomalous)
            st->node_cap = ncap;
    }
    for (int i = 0; i < st->plan_len && i < st->node_cap; i++) {
        st->node_times[i] = node_times[i];
        st->node_dv_mag[i] = node_dv_mag[i];
        st->node_anomalous[i] = node_anomalous[i];
    }
    st->focus_node = focus_node;
    for (int i = 0; i < 3; i++) st->focus_dv[i] = focus_dv[i];
    st->focus_offset = focus_offset;
    st->focus_pe_alt = focus_pe_alt;
    st->focus_inc = focus_inc;
    if (g_ev_cond) SDL_CondSignal(g_ev_cond);
    SDL_UnlockMutex(st->mutex);
}

void ui_update_warp_state(UIState *st, double warp_rate, int warp_to_active,
                          double warp_to_remaining, bool node_armed,
                          int auto_burn_state) {
    SDL_LockMutex(st->mutex);
    st->warp_rate = warp_rate;
    st->warp_to_active = warp_to_active;
    st->warp_to_remaining = warp_to_remaining;
    st->node_armed = node_armed;
    st->auto_burn_state = auto_burn_state;
    if (g_ev_cond) SDL_CondSignal(g_ev_cond);
    SDL_UnlockMutex(st->mutex);
}

void ui_set_firing_frames(UIState *st, const char names[][40], int n) {
    SDL_LockMutex(st->mutex);
    st->n_firing_frames = n > 64 ? 64 : n;
    for (int i = 0; i < st->n_firing_frames; i++)
        snprintf(st->firing_names[i], sizeof(st->firing_names[i]), "%s",
                 names[i]);
    st->version++;
    if (g_ev_cond) SDL_CondSignal(g_ev_cond);
    SDL_UnlockMutex(st->mutex);
}

void ui_set_bodies(UIState *st, const char names[][40], int n, int ship_index) {
    SDL_LockMutex(st->mutex);
    st->n_body_names = n > 64 ? 64 : n;
    for (int i = 0; i < st->n_body_names; i++)
        snprintf(st->body_names[i], sizeof(st->body_names[i]), "%s", names[i]);
    st->ship_index = ship_index;
    st->version++;
    if (g_ev_cond) SDL_CondSignal(g_ev_cond);
    SDL_UnlockMutex(st->mutex);
}

void ui_set_warp_keys(UIState *st, int up, int up2, int down, int down2) {
    if (!st) return;
    SDL_LockMutex(st->mutex);
    st->warp_key_up = up;
    st->warp_key_up2 = up2;
    st->warp_key_down = down;
    st->warp_key_down2 = down2;
    SDL_UnlockMutex(st->mutex);
}

void ui_set_frames(UIState *st, const UIFrameRow *rows, int n) {
    SDL_LockMutex(st->mutex);
    st->n_frame_rows = n > UI_MAX_FRAME_ROWS ? UI_MAX_FRAME_ROWS : n;
    for (int i = 0; i < st->n_frame_rows; i++) {
        st->frame_rows[i].slot = rows[i].slot;
        st->frame_rows[i].depth = rows[i].depth;
        st->frame_rows[i].expand_key = rows[i].expand_key;
        snprintf(st->frame_rows[i].label, sizeof(st->frame_rows[i].label),
                 "%s", rows[i].label);
    }
    st->version++;
    if (g_ev_cond) SDL_CondSignal(g_ev_cond);
    SDL_UnlockMutex(st->mutex);
}

void ui_clear_commands(UIState *st) {
    SDL_LockMutex(st->mutex);
    bool any = st->warp_rate_delta != 0 ||
               st->frame_request >= 0 ||
               st->firing_frame_request >= 0 || st->pred_exp_delta != 0 ||
               st->body_pred_exp_delta != 0 ||
               st->warp_to_request != WARP_TO_NOREQ ||
               st->focus_node_request >= 0 || st->node_insert ||
               st->node_delete || st->opt_request || st->opt_cancel ||
               st->auto_burn_request;
    if (any) {
        st->warp_rate_delta = 0;
        st->frame_request = -1;
        st->firing_frame_request = -1;
        st->pred_exp_delta = 0;
        st->body_pred_exp_delta = 0;
        st->warp_to_request = WARP_TO_NOREQ;
        st->focus_node_request = -1;
        st->node_insert = false;
        st->node_delete = false;
        st->opt_request = false;
        st->opt_cancel = false;
        st->auto_burn_request = false;
        st->version++;
        if (g_ev_cond) SDL_CondSignal(g_ev_cond);
    }
    SDL_UnlockMutex(st->mutex);
}

void ui_request_panel(UIState *st, int panel) {
    SDL_LockMutex(st->mutex);
    st->toggle_panel = panel;
    st->version++;
    SDL_UnlockMutex(st->mutex);
    if (g_ev_cond) SDL_CondSignal(g_ev_cond);
}

void ui_wake(UIState *st) {
    (void)st;
    if (g_ev_cond) SDL_CondBroadcast(g_ev_cond);
}


