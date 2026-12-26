#include "PAL_Window.h"
#include "PAL_Icon.h"
extern void Platform_AddKeyEvent(unsigned char scanCode, bool isDown);
extern void Platform_ResetKeys(void);
#define Drawable X11_Drawable
#define Status X11_Status
#define None X11_None
#define Bool X11_Bool
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/Xatom.h>
#undef Drawable
#undef Status
#undef None
#undef Bool
#include "win.h"
#include "GameClient/KeyDefs.h"

#include "Win32Device/GameClient/Win32Mouse.h"
extern Win32Mouse *TheWin32Mouse;
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>

#include <wayland-client.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>
#include "xdg-shell-client-protocol.h"

static PlatformWindowInfo s_info = {
    nullptr, 0, 800, 600, 800, 600, true, true, false, nullptr, nullptr
};

static Atom s_wmDeleteMessage = 0;

// Linux input-event-codes.h defines KEY_UP/KEY_DOWN/... as evdev codes, which
// shadow the game's DIK_* KEY_* values from KeyDefs.h.  Only the three mouse
// button codes are needed here, so keep them local.
static const uint32_t EVDEV_BTN_LEFT = 0x110;
static const uint32_t EVDEV_BTN_RIGHT = 0x111;
static const uint32_t EVDEV_BTN_MIDDLE = 0x112;

static unsigned char X11KeyToScanCode(KeySym keysym, unsigned int keycode)
{
    switch (keysym) {
        case XK_Escape: return KEY_ESC;
        case XK_Return: return KEY_ENTER;
        case XK_BackSpace: return KEY_BACKSPACE;
        case XK_Tab: return KEY_TAB;
        case XK_space: return KEY_SPACE;
        case XK_Left: return KEY_LEFT;
        case XK_Right: return KEY_RIGHT;
        case XK_Up: return KEY_UP;
        case XK_Down: return KEY_DOWN;
        case XK_Home: return KEY_HOME;
        case XK_End: return KEY_END;
        case XK_Page_Up: return KEY_PGUP;
        case XK_Page_Down: return KEY_PGDN;
        case XK_Insert: return KEY_INS;
        case XK_Delete: return KEY_DEL;
        case XK_F1: return KEY_F1;
        case XK_F2: return KEY_F2;
        case XK_F3: return KEY_F3;
        case XK_F4: return KEY_F4;
        case XK_F5: return KEY_F5;
        case XK_F6: return KEY_F6;
        case XK_F7: return KEY_F7;
        case XK_F8: return KEY_F8;
        case XK_F9: return KEY_F9;
        case XK_F10: return KEY_F10;
        case XK_F11: return KEY_F11;
        case XK_F12: return KEY_F12;
        case XK_Shift_L: return KEY_LSHIFT;
        case XK_Shift_R: return KEY_RSHIFT;
        case XK_Control_L: return KEY_LCTRL;
        case XK_Control_R: return KEY_RCTRL;
        case XK_Alt_L: return KEY_LALT;
        case XK_Alt_R: return KEY_RALT;
        case XK_Caps_Lock: return KEY_CAPS;
        default:
            // Wayland keycodes are evdev+8.  If the compositor did not supply an XKB
            // keymap, keysyms are NoSymbol and the direct scancode fallback would send
            // evdev codes where the engine expects DIK_* codes for arrows.  Map the
            // four arrows explicitly so camera scrolling works on that path too.
            if (keysym == NoSymbol) {
                switch (keycode) {
                    case 111: return KEY_UP;
                    case 116: return KEY_DOWN;
                    case 113: return KEY_LEFT;
                    case 114: return KEY_RIGHT;
                    default: break;
                }
            }
            if (keycode >= 8 && keycode <= 255) {
                return (unsigned char)(keycode - 8);
            }
            return KEY_NONE;
    }
}

// ---- native Wayland window and input ---------------------------------------------------------

struct WaylandState {
    wl_display *display = nullptr;
    wl_registry *registry = nullptr;
    wl_compositor *compositor = nullptr;
    wl_shm *shm = nullptr;
    xdg_wm_base *wmBase = nullptr;
    wl_seat *seat = nullptr;
    wl_keyboard *keyboard = nullptr;
    wl_pointer *pointer = nullptr;
    wl_output *output = nullptr;
    wl_surface *surface = nullptr;
    xdg_surface *xdgSurface = nullptr;
    xdg_toplevel *toplevel = nullptr;
    wl_surface *cursorSurface = nullptr;
    wl_cursor_theme *cursorTheme = nullptr;
    wl_cursor *cursor = nullptr;
    xkb_context *xkbContext = nullptr;
    xkb_keymap *xkbKeymap = nullptr;
    xkb_state *xkbState = nullptr;
    int configuredWidth = 0;
    int configuredHeight = 0;
    int outputWidth = 0;
    int outputHeight = 0;
    int pointerX = 0;
    int pointerY = 0;
    bool configured = false;
    bool fullscreen = false;
    wl_registry_listener registryListener = {};
    xdg_wm_base_listener wmBaseListener = {};
    xdg_surface_listener xdgSurfaceListener = {};
    xdg_toplevel_listener xdgToplevelListener = {};
    wl_seat_listener seatListener = {};
    wl_keyboard_listener keyboardListener = {};
    wl_pointer_listener pointerListener = {};
    wl_output_listener outputListener = {};
};

static WaylandState s_wl;

static void wayland_send_mouse(int x, int y, UINT msg, WPARAM wParam, DWORD time)
{
    if (s_info.gameWidth > 0 && s_info.width > 0 && s_info.width != s_info.gameWidth) {
        x = (int)((long long)x * s_info.gameWidth / s_info.width);
    }
    if (s_info.gameHeight > 0 && s_info.height > 0 && s_info.height != s_info.gameHeight) {
        y = (int)((long long)y * s_info.gameHeight / s_info.height);
    }
    LPARAM lParam = (LPARAM)(((y & 0xFFFF) << 16) | (x & 0xFFFF));
    if (TheWin32Mouse) {
        TheWin32Mouse->addWin32Event(msg, wParam, lParam, time);
    }
}

static uint32_t wayland_xkb_mods = 0;

static unsigned char wayland_key_to_scan_code(xkb_keysym_t sym, uint32_t keycode)
{
    return X11KeyToScanCode((KeySym)sym, keycode);
}

static void wayland_pointer_enter(void *, wl_pointer *pointer, uint32_t serial, wl_surface *, wl_fixed_t sx, wl_fixed_t sy)
{
    if (s_wl.cursorSurface && s_wl.cursor && s_wl.cursor->image_count > 0) {
        wl_cursor_image *image = s_wl.cursor->images[0];
        wl_pointer_set_cursor(pointer, serial, s_wl.cursorSurface, image->hotspot_x, image->hotspot_y);
        wl_surface_attach(s_wl.cursorSurface, wl_cursor_image_get_buffer(image), 0, 0);
        wl_surface_damage(s_wl.cursorSurface, 0, 0, image->width, image->height);
        wl_surface_commit(s_wl.cursorSurface);
    }
    s_wl.pointerX = wl_fixed_to_int(sx);
    s_wl.pointerY = wl_fixed_to_int(sy);
    wayland_send_mouse(s_wl.pointerX, s_wl.pointerY, WM_MOUSEMOVE, 0, 0);
}

static void wayland_pointer_leave(void *, wl_pointer *, uint32_t, wl_surface *)
{
}

static void wayland_pointer_motion(void *, wl_pointer *, uint32_t time, wl_fixed_t sx, wl_fixed_t sy)
{
    s_wl.pointerX = wl_fixed_to_int(sx);
    s_wl.pointerY = wl_fixed_to_int(sy);
    wayland_send_mouse(s_wl.pointerX, s_wl.pointerY, WM_MOUSEMOVE, 0, (DWORD)time);
}

static void wayland_pointer_button(void *, wl_pointer *, uint32_t serial, uint32_t time, uint32_t button, uint32_t state)
{
    (void)serial;
    const bool down = (state == WL_POINTER_BUTTON_STATE_PRESSED);
    UINT msg = 0;
    if (button == EVDEV_BTN_LEFT) msg = down ? WM_LBUTTONDOWN : WM_LBUTTONUP;
    else if (button == EVDEV_BTN_RIGHT) msg = down ? WM_RBUTTONDOWN : WM_RBUTTONUP;
    else if (button == EVDEV_BTN_MIDDLE) msg = down ? WM_MBUTTONDOWN : WM_MBUTTONUP;
    if (msg) {
        wayland_send_mouse(s_wl.pointerX, s_wl.pointerY, msg, 0, (DWORD)time);
    }
}

static void wayland_pointer_axis(void *, wl_pointer *, uint32_t time, uint32_t axis, wl_fixed_t value)
{
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL || value == 0) {
        return;
    }
    const double v = wl_fixed_to_double(value);
    const WPARAM wParam = (v > 0) ? (WPARAM)((-120) << 16) : (WPARAM)(120 << 16);
    wayland_send_mouse(s_wl.pointerX, s_wl.pointerY, WM_MOUSEWHEEL, wParam, (DWORD)time);
}

static void wayland_pointer_frame(void *, wl_pointer *)
{
}

static void wayland_keyboard_keymap(void *, wl_keyboard *, uint32_t format, int32_t fd, uint32_t size)
{
    if (format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
        void *map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (map != MAP_FAILED) {
            if (!s_wl.xkbContext) {
                s_wl.xkbContext = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
            }
            xkb_keymap *km = xkb_keymap_new_from_string(s_wl.xkbContext, (const char *)map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
            if (km) {
                xkb_state *ks = xkb_state_new(km);
                if (ks) {
                    if (s_wl.xkbState) xkb_state_unref(s_wl.xkbState);
                    if (s_wl.xkbKeymap) xkb_keymap_unref(s_wl.xkbKeymap);
                    s_wl.xkbKeymap = km;
                    s_wl.xkbState = ks;
                } else {
                    xkb_keymap_unref(km);
                }
            }
            munmap(map, size);
        }
    }
    close(fd);
}

static void wayland_keyboard_enter(void *, wl_keyboard *, uint32_t, wl_surface *, wl_array *)
{
    s_info.isActive = true;
    if (TheWin32Mouse) {
        TheWin32Mouse->lostFocus(FALSE);
    }
}

static void wayland_keyboard_leave(void *, wl_keyboard *, uint32_t, wl_surface *)
{
    s_info.isActive = false;
    if (TheWin32Mouse) {
        TheWin32Mouse->lostFocus(TRUE);
    }
    Platform_ResetKeys();
}

static void wayland_keyboard_key(void *, wl_keyboard *, uint32_t, uint32_t time, uint32_t key, uint32_t state)
{
    const bool down = (state == WL_KEYBOARD_KEY_STATE_PRESSED);
    xkb_keysym_t sym = XKB_KEY_NoSymbol;
    if (s_wl.xkbState) {
        sym = xkb_state_key_get_one_sym(s_wl.xkbState, key + 8);
    }
    const unsigned char scanCode = wayland_key_to_scan_code(sym, key + 8);
    if (scanCode != KEY_NONE) {
        Platform_AddKeyEvent(scanCode, down);
    }
    if (s_wl.xkbState) {
        xkb_state_update_key(s_wl.xkbState, key + 8, down ? XKB_KEY_DOWN : XKB_KEY_UP);
    }
    (void)time;
}

static void wayland_keyboard_modifiers(void *, wl_keyboard *, uint32_t, uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group)
{
    wayland_xkb_mods = depressed | latched | locked | group;
    if (s_wl.xkbState) {
        xkb_state_update_mask(s_wl.xkbState, depressed, latched, locked, 0, 0, group);
    }
}

static void wayland_keyboard_repeat_info(void *, wl_keyboard *, int32_t, int32_t)
{
}

static void wayland_seat_capabilities(void *, wl_seat *seat, uint32_t caps)
{
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !s_wl.pointer) {
        s_wl.pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(s_wl.pointer, &s_wl.pointerListener, &s_wl);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && s_wl.pointer) {
        if (wl_proxy_get_version((wl_proxy *)s_wl.pointer) >= 3) wl_pointer_release(s_wl.pointer);
        s_wl.pointer = nullptr;
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !s_wl.keyboard) {
        s_wl.keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(s_wl.keyboard, &s_wl.keyboardListener, &s_wl);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && s_wl.keyboard) {
        if (wl_proxy_get_version((wl_proxy *)s_wl.keyboard) >= 3) wl_keyboard_release(s_wl.keyboard);
        s_wl.keyboard = nullptr;
    }
}

static void wayland_seat_name(void *, wl_seat *, const char *)
{
}

static void wayland_xdg_wm_base_ping(void *, xdg_wm_base *wmBase, uint32_t serial)
{
    xdg_wm_base_pong(wmBase, serial);
}

static void wayland_output_geometry(void *, wl_output *, int32_t, int32_t, int32_t, int32_t, int32_t, const char *, const char *, int32_t)
{
}

static void wayland_output_mode(void *, wl_output *, uint32_t flags, int32_t width, int32_t height, int32_t)
{
    if ((flags & WL_OUTPUT_MODE_CURRENT) && width > 0 && height > 0) {
        s_wl.outputWidth = width;
        s_wl.outputHeight = height;
    }
}

static void wayland_output_done(void *, wl_output *)
{
}

static void wayland_output_scale(void *, wl_output *, int32_t)
{
}

static void wayland_xdg_surface_configure(void *, xdg_surface *surface, uint32_t serial)
{
    xdg_surface_ack_configure(surface, serial);
    s_wl.configured = true;
    if (s_wl.configuredWidth > 0 && s_wl.configuredHeight > 0) {
        s_info.width = s_wl.configuredWidth;
        s_info.height = s_wl.configuredHeight;
    }
}

static void wayland_xdg_toplevel_configure(void *, xdg_toplevel *, int32_t width, int32_t height, wl_array *states)
{
    s_wl.fullscreen = false;
    if (states && states->data) {
        const uint32_t *list = (const uint32_t *)states->data;
        for (size_t i = 0; i < states->size / sizeof(uint32_t); ++i) {
            if (list[i] == XDG_TOPLEVEL_STATE_FULLSCREEN) {
                s_wl.fullscreen = true;
            }
        }
    }
    if (width > 0 && height > 0) {
        s_wl.configuredWidth = width;
        s_wl.configuredHeight = height;
    }
}

static void wayland_xdg_toplevel_close(void *, xdg_toplevel *)
{
    s_info.shouldQuit = true;
    PostQuitMessage(0);
}

static void wayland_xdg_toplevel_configure_bounds(void *, xdg_toplevel *, int32_t, int32_t)
{
}

static void wayland_xdg_toplevel_wm_capabilities(void *, xdg_toplevel *, wl_array *)
{
}

static void wayland_registry_global(void *, wl_registry *registry, uint32_t name, const char *interface, uint32_t version)
{
    if (strcmp(interface, wl_compositor_interface.name) == 0 && !s_wl.compositor) {
        uint32_t v = version < 4 ? version : 4;
        s_wl.compositor = (wl_compositor *)wl_registry_bind(registry, name, &wl_compositor_interface, v);
    } else if (strcmp(interface, wl_shm_interface.name) == 0 && !s_wl.shm) {
        s_wl.shm = (wl_shm *)wl_registry_bind(registry, name, &wl_shm_interface, 1);
    } else if (strcmp(interface, xdg_wm_base_interface.name) == 0 && !s_wl.wmBase) {
        uint32_t v = version < 4 ? version : 4;
        s_wl.wmBase = (xdg_wm_base *)wl_registry_bind(registry, name, &xdg_wm_base_interface, v);
        xdg_wm_base_add_listener(s_wl.wmBase, &s_wl.wmBaseListener, &s_wl);
    } else if (strcmp(interface, wl_seat_interface.name) == 0 && !s_wl.seat) {
        uint32_t v = version < 4 ? version : 4;
        s_wl.seat = (wl_seat *)wl_registry_bind(registry, name, &wl_seat_interface, v);
        wl_seat_add_listener(s_wl.seat, &s_wl.seatListener, &s_wl);
    } else if (strcmp(interface, wl_output_interface.name) == 0 && !s_wl.output) {
        uint32_t v = version < 3 ? version : 3;
        s_wl.output = (wl_output *)wl_registry_bind(registry, name, &wl_output_interface, v);
        wl_output_add_listener(s_wl.output, &s_wl.outputListener, &s_wl);
    }
}

static void wayland_registry_global_remove(void *, wl_registry *, uint32_t)
{
}

static void wayland_init_listeners()
{
    s_wl.registryListener.global = wayland_registry_global;
    s_wl.registryListener.global_remove = wayland_registry_global_remove;
    s_wl.wmBaseListener.ping = wayland_xdg_wm_base_ping;
    s_wl.xdgSurfaceListener.configure = wayland_xdg_surface_configure;
    s_wl.xdgToplevelListener.configure = wayland_xdg_toplevel_configure;
    s_wl.xdgToplevelListener.close = wayland_xdg_toplevel_close;
    s_wl.xdgToplevelListener.configure_bounds = wayland_xdg_toplevel_configure_bounds;
    s_wl.xdgToplevelListener.wm_capabilities = wayland_xdg_toplevel_wm_capabilities;
    s_wl.seatListener.capabilities = wayland_seat_capabilities;
    s_wl.seatListener.name = wayland_seat_name;
    s_wl.keyboardListener.keymap = wayland_keyboard_keymap;
    s_wl.keyboardListener.enter = wayland_keyboard_enter;
    s_wl.keyboardListener.leave = wayland_keyboard_leave;
    s_wl.keyboardListener.key = wayland_keyboard_key;
    s_wl.keyboardListener.modifiers = wayland_keyboard_modifiers;
    s_wl.keyboardListener.repeat_info = wayland_keyboard_repeat_info;
    s_wl.pointerListener.enter = wayland_pointer_enter;
    s_wl.pointerListener.leave = wayland_pointer_leave;
    s_wl.pointerListener.motion = wayland_pointer_motion;
    s_wl.pointerListener.button = wayland_pointer_button;
    s_wl.pointerListener.axis = wayland_pointer_axis;
    s_wl.pointerListener.frame = wayland_pointer_frame;
    s_wl.outputListener.geometry = wayland_output_geometry;
    s_wl.outputListener.mode = wayland_output_mode;
    s_wl.outputListener.done = wayland_output_done;
    s_wl.outputListener.scale = wayland_output_scale;
}

static void wayland_cleanup()
{
    if (s_wl.xkbState) xkb_state_unref(s_wl.xkbState);
    if (s_wl.xkbKeymap) xkb_keymap_unref(s_wl.xkbKeymap);
    if (s_wl.xkbContext) xkb_context_unref(s_wl.xkbContext);
    s_wl.xkbState = nullptr;
    s_wl.xkbKeymap = nullptr;
    s_wl.xkbContext = nullptr;
    if (s_wl.keyboard) {
        if (wl_proxy_get_version((wl_proxy *)s_wl.keyboard) >= 3) wl_keyboard_release(s_wl.keyboard);
        s_wl.keyboard = nullptr;
    }
    if (s_wl.pointer) {
        if (wl_proxy_get_version((wl_proxy *)s_wl.pointer) >= 3) wl_pointer_release(s_wl.pointer);
        s_wl.pointer = nullptr;
    }
    if (s_wl.seat) wl_seat_destroy(s_wl.seat);
    if (s_wl.output && wl_proxy_get_version((wl_proxy *)s_wl.output) >= 3) wl_output_release(s_wl.output);
    if (s_wl.cursorTheme) wl_cursor_theme_destroy(s_wl.cursorTheme);
    if (s_wl.cursorSurface) wl_surface_destroy(s_wl.cursorSurface);
    if (s_wl.toplevel) xdg_toplevel_destroy(s_wl.toplevel);
    if (s_wl.xdgSurface) xdg_surface_destroy(s_wl.xdgSurface);
    if (s_wl.surface) wl_surface_destroy(s_wl.surface);
    if (s_wl.wmBase) xdg_wm_base_destroy(s_wl.wmBase);
    if (s_wl.shm) wl_shm_destroy(s_wl.shm);
    if (s_wl.compositor) wl_compositor_destroy(s_wl.compositor);
    if (s_wl.registry) wl_registry_destroy(s_wl.registry);
    if (s_wl.display) {
        wl_display_flush(s_wl.display);
        wl_display_disconnect(s_wl.display);
    }
    s_wl = WaylandState();
    s_info.waylandDisplay = nullptr;
    s_info.waylandSurface = nullptr;
}

static bool wayland_wanted()
{
    const char *e = getenv("GENERALS_WINDOW");
    if (e && e[0]) {
        if (strcmp(e, "x11") == 0) return false;
        if (strcmp(e, "wayland") == 0) return true;
    }
    if (getenv("WAYLAND_DISPLAY") == nullptr || getenv("XDG_RUNTIME_DIR") == nullptr) return false;
    return true;
}

static bool wayland_create_window(const char *title, int width, int height, bool windowed)
{
    wl_display *display = wl_display_connect(nullptr);
    if (!display) return false;
    wayland_init_listeners();
    s_wl.display = display;
    s_wl.registry = wl_display_get_registry(display);
    wl_registry_add_listener(s_wl.registry, &s_wl.registryListener, &s_wl);
    wl_display_roundtrip(display);
    if (!s_wl.compositor || !s_wl.wmBase) {
        wayland_cleanup();
        return false;
    }
    s_wl.xkbContext = xkb_context_new(XKB_CONTEXT_NO_FLAGS);

    s_wl.surface = wl_compositor_create_surface(s_wl.compositor);
    s_wl.xdgSurface = xdg_wm_base_get_xdg_surface(s_wl.wmBase, s_wl.surface);
    xdg_surface_add_listener(s_wl.xdgSurface, &s_wl.xdgSurfaceListener, &s_wl);
    s_wl.toplevel = xdg_surface_get_toplevel(s_wl.xdgSurface);
    xdg_toplevel_add_listener(s_wl.toplevel, &s_wl.xdgToplevelListener, &s_wl);
    xdg_toplevel_set_title(s_wl.toplevel, title ? title : "Command and Conquer Generals");
    xdg_toplevel_set_app_id(s_wl.toplevel, "generals");
    if (windowed && width > 0 && height > 0) {
        xdg_toplevel_set_min_size(s_wl.toplevel, width, height);
        xdg_toplevel_set_max_size(s_wl.toplevel, width, height);
    }
    if (!windowed) {
        xdg_toplevel_set_fullscreen(s_wl.toplevel, nullptr);
    }

    if (s_wl.compositor && s_wl.shm) {
        s_wl.cursorSurface = wl_compositor_create_surface(s_wl.compositor);
        s_wl.cursorTheme = wl_cursor_theme_load(nullptr, 24, s_wl.shm);
        if (s_wl.cursorTheme) {
            s_wl.cursor = wl_cursor_theme_get_cursor(s_wl.cursorTheme, "left_ptr");
            if (!s_wl.cursor) s_wl.cursor = wl_cursor_theme_get_cursor(s_wl.cursorTheme, "default");
        }
    }

    wl_surface_commit(s_wl.surface);
    wl_display_flush(display);
    for (int i = 0; i < 8 && !s_wl.configured; ++i) {
        if (wl_display_roundtrip(display) < 0) break;
    }

    s_info.waylandDisplay = display;
    s_info.waylandSurface = s_wl.surface;
    s_info.width = s_wl.configuredWidth > 0 ? s_wl.configuredWidth : (width > 0 ? width : 800);
    s_info.height = s_wl.configuredHeight > 0 ? s_wl.configuredHeight : (height > 0 ? height : 600);
    s_info.gameWidth = width > 0 ? width : s_info.width;
    s_info.gameHeight = height > 0 ? height : s_info.height;
    s_info.isWindowed = windowed;
    s_info.isActive = true;
    s_info.shouldQuit = false;
    ApplicationHWnd = (HWND)(uintptr_t)s_wl.surface;
    return true;
}

static void wayland_pump_events()
{
    if (!s_wl.display) return;
    if (wl_display_prepare_read(s_wl.display) == 0) {
        struct pollfd pfd;
        pfd.fd = wl_display_get_fd(s_wl.display);
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, 0) > 0) {
            wl_display_read_events(s_wl.display);
        } else {
            wl_display_cancel_read(s_wl.display);
        }
    }
    wl_display_dispatch_pending(s_wl.display);
    wl_display_flush(s_wl.display);
}

static void wayland_set_fullscreen(bool fullscreen)
{
    if (!s_wl.toplevel) return;
    if (fullscreen) xdg_toplevel_set_fullscreen(s_wl.toplevel, nullptr);
    else xdg_toplevel_unset_fullscreen(s_wl.toplevel);
    wl_display_flush(s_wl.display);
    s_info.isWindowed = !fullscreen;
}

static void wayland_resize_window(int width, int height)
{
    if (!s_wl.toplevel || width <= 0 || height <= 0) return;
    if (s_info.isWindowed) {
        xdg_toplevel_set_min_size(s_wl.toplevel, width, height);
        xdg_toplevel_set_max_size(s_wl.toplevel, width, height);
        s_info.width = width;
        s_info.height = height;
    }
    s_info.gameWidth = width;
    s_info.gameHeight = height;
    wl_display_flush(s_wl.display);
}

bool Platform_CreateWindow(const char *title, int width, int height, bool windowed)
{
    if (s_info.x11Display != nullptr || s_info.waylandDisplay != nullptr) {
        return true;
    }

    if (wayland_wanted() && wayland_create_window(title, width, height, windowed)) {
        return true;
    }

    const char *displayName = getenv("DISPLAY");
    if (!displayName || displayName[0] == '\0') {
        // Headless environment
        s_info.width = width;
        s_info.height = height;
        s_info.isWindowed = windowed;
        s_info.isActive = true;
        s_info.shouldQuit = false;
        return true;
    }

    Display *display = XOpenDisplay(displayName);
    if (!display) {
        return false;
    }

    int screen = DefaultScreen(display);
    Window root = RootWindow(display, screen);

    unsigned long black = BlackPixel(display, screen);
    unsigned long white = WhitePixel(display, screen);

    Window window = XCreateSimpleWindow(
        display, root,
        0, 0, width, height, 0,
        black, black
    );

    if (!window) {
        XCloseDisplay(display);
        return false;
    }

    XStoreName(display, window, title ? title : "Command and Conquer Generals");
    XClassHint classHint;
    char resName[] = "generals";
    char className[] = "generals";
    classHint.res_name = resName;
    classHint.res_class = className;
    XSetClassHint(display, window, &classHint);
    Atom netWmIcon = XInternAtom(display, "_NET_WM_ICON", False);
    XChangeProperty(display, window, netWmIcon, XA_CARDINAL, 32, PropModeReplace,
                    (const unsigned char *)kWindowIconData, kWindowIconDataCount);


    s_wmDeleteMessage = XInternAtom(display, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(display, window, &s_wmDeleteMessage, 1);

    long eventMask = ExposureMask | KeyPressMask | KeyReleaseMask |
                     ButtonPressMask | ButtonReleaseMask | PointerMotionMask |
                     FocusChangeMask | StructureNotifyMask;
    XSelectInput(display, window, eventMask);

    if (!windowed) {
        Atom wmState = XInternAtom(display, "_NET_WM_STATE", False);
        Atom wmFullscreen = XInternAtom(display, "_NET_WM_STATE_FULLSCREEN", False);
        XChangeProperty(display, window, wmState, XA_ATOM, 32, PropModeReplace,
                        (unsigned char *)&wmFullscreen, 1);
    }

    XMapWindow(display, window);
    // Raise it above whatever the launcher left on screen. A window the compositor considers
    // occluded is not composited at all, and a present that waits for the compositor (every
    // blocking present mode does) then stalls until the driver times out.
    XRaiseWindow(display, window);
    XFlush(display);

    s_info.x11Display = display;
    s_info.x11Window = window;
    s_info.width = width;
    s_info.height = height;
    s_info.gameWidth = width;
    s_info.gameHeight = height;
    s_info.isWindowed = windowed;
    s_info.isActive = true;
    s_info.shouldQuit = false;


    if (!windowed) {
        Platform_SetFullscreen(true);
    }
    ApplicationHWnd = (HWND)(uintptr_t)window;

    return true;
}

void Platform_PumpEvents(void)
{
    if (s_info.waylandDisplay != nullptr) {
        wayland_pump_events();
        return;
    }
    if (!s_info.x11Display) {
        return;
    }

    Display *display = (Display *)s_info.x11Display;
    while (XPending(display)) {
        XEvent ev;
        XNextEvent(display, &ev);

        switch (ev.type) {
            case ClientMessage:
                if ((Atom)ev.xclient.data.l[0] == s_wmDeleteMessage) {
                    s_info.shouldQuit = true;
                    PostQuitMessage(0);
                }
                break;

            case ConfigureNotify:
                s_info.width = ev.xconfigure.width;
                s_info.height = ev.xconfigure.height;
                break;

            case FocusIn:
                s_info.isActive = true;
                if (TheWin32Mouse) {
                    TheWin32Mouse->lostFocus(FALSE);
                }
                break;

            case FocusOut:
                s_info.isActive = false;
                if (TheWin32Mouse) {
                    TheWin32Mouse->lostFocus(TRUE);
                }
                Platform_ResetKeys();
                break;

            case MotionNotify: {
                int x = ev.xmotion.x;
                int y = ev.xmotion.y;
                if (s_info.gameWidth > 0 && s_info.width > 0 && s_info.width != s_info.gameWidth) {
                    x = (int)((long long)x * s_info.gameWidth / s_info.width);
                }
                if (s_info.gameHeight > 0 && s_info.height > 0 && s_info.height != s_info.gameHeight) {
                    y = (int)((long long)y * s_info.gameHeight / s_info.height);
                }
                LPARAM lParam = (LPARAM)(((y & 0xFFFF) << 16) | (x & 0xFFFF));
                DWORD time = (DWORD)ev.xmotion.time;
                if (TheWin32Mouse) {
                    TheWin32Mouse->addWin32Event(WM_MOUSEMOVE, 0, lParam, time);
                }
                break;
            }

            case ButtonPress:
            case ButtonRelease: {
                bool isDown = (ev.type == ButtonPress);
                int x = ev.xbutton.x;
                int y = ev.xbutton.y;
                if (s_info.gameWidth > 0 && s_info.width > 0 && s_info.width != s_info.gameWidth) {
                    x = (int)((long long)x * s_info.gameWidth / s_info.width);
                }
                if (s_info.gameHeight > 0 && s_info.height > 0 && s_info.height != s_info.gameHeight) {
                    y = (int)((long long)y * s_info.gameHeight / s_info.height);
                }
                LPARAM lParam = (LPARAM)(((y & 0xFFFF) << 16) | (x & 0xFFFF));
                DWORD time = (DWORD)ev.xbutton.time;

                UINT msg = 0;
                WPARAM wParam = 0;

                switch (ev.xbutton.button) {
                    case 1: // Left
                        msg = isDown ? WM_LBUTTONDOWN : WM_LBUTTONUP;
                        break;
                    case 2: // Middle
                        msg = isDown ? WM_MBUTTONDOWN : WM_MBUTTONUP;
                        break;
                    case 3: // Right
                        msg = isDown ? WM_RBUTTONDOWN : WM_RBUTTONUP;
                        break;
                    case 4: // Wheel Up
                        if (isDown) {
                            msg = WM_MOUSEWHEEL;
                            wParam = (WPARAM)(120 << 16);
                        }
                        break;
                    case 5: // Wheel Down
                        if (isDown) {
                            msg = WM_MOUSEWHEEL;
                            wParam = (WPARAM)((-120) << 16);
                        }
                        break;
                    default:
                        break;
                }

                if (msg != 0 && TheWin32Mouse) {
                    TheWin32Mouse->addWin32Event(msg, wParam, lParam, time);
                }
                break;
            }

            case KeyPress:
            case KeyRelease: {
                bool isDown = (ev.type == KeyPress);
                KeySym keysym = XLookupKeysym(&ev.xkey, 0);
                unsigned char scanCode = X11KeyToScanCode(keysym, ev.xkey.keycode);
                if (scanCode != KEY_NONE) {
                    Platform_AddKeyEvent(scanCode, isDown);
                }
                break;
            }

            default:
                break;
        }
    }
}

void Platform_DestroyWindow(void)
{
    if (s_info.waylandDisplay != nullptr) {
        wayland_cleanup();
    }
    if (s_info.x11Display) {
        Display *display = (Display *)s_info.x11Display;
        if (s_info.x11Window) {
            XDestroyWindow(display, (Window)s_info.x11Window);
            s_info.x11Window = 0;
        }
        XCloseDisplay(display);
        s_info.x11Display = nullptr;
    }
    s_info.isActive = false;
    s_info.shouldQuit = false;
    ApplicationHWnd = nullptr;
}

PlatformWindowInfo *Platform_GetWindowInfo(void)
{
    return &s_info;
}

bool Platform_IsWindowCreated(void)
{
    return s_info.x11Display != nullptr || s_info.waylandDisplay != nullptr || s_info.isActive;
}

void Platform_SetFullscreen(bool fullscreen)
{
    if (s_info.waylandDisplay != nullptr) {
        wayland_set_fullscreen(fullscreen);
        return;
    }
    if (!s_info.x11Display || !s_info.x11Window) return;
    Display *display = (Display *)s_info.x11Display;
    Window window = (Window)s_info.x11Window;
    Window root = RootWindow(display, DefaultScreen(display));

    Atom wmState = XInternAtom(display, "_NET_WM_STATE", False);
    Atom wmFullscreen = XInternAtom(display, "_NET_WM_STATE_FULLSCREEN", False);

    XEvent xev = {};
    xev.type = ClientMessage;
    xev.xclient.window = window;
    xev.xclient.message_type = wmState;
    xev.xclient.format = 32;
    xev.xclient.data.l[0] = fullscreen ? 1 : 0; // 1 = _NET_WM_STATE_ADD, 0 = _NET_WM_STATE_REMOVE
    xev.xclient.data.l[1] = wmFullscreen;
    xev.xclient.data.l[2] = 0;
    xev.xclient.data.l[3] = 1;

    XSendEvent(display, root, False, SubstructureRedirectMask | SubstructureNotifyMask, &xev);
    XFlush(display);
    s_info.isWindowed = !fullscreen;
}

void Platform_ResizeWindow(int width, int height)
{
    if (s_info.waylandDisplay != nullptr) {
        wayland_resize_window(width, height);
        return;
    }
    if (!s_info.x11Display || !s_info.x11Window || width <= 0 || height <= 0) return;
    Display *display = (Display *)s_info.x11Display;
    Window window = (Window)s_info.x11Window;
    XResizeWindow(display, window, (unsigned int)width, (unsigned int)height);
    XFlush(display);
    s_info.width = width;
    s_info.height = height;
    s_info.gameWidth = width;
    s_info.gameHeight = height;
}

void Platform_SetGameResolution(int width, int height)
{
    if (width > 0) s_info.gameWidth = width;
    if (height > 0) s_info.gameHeight = height;
}

static int GetCardinalProperty(Display *display, Window w, const char *name, unsigned long *out, int maxItems)
{
    Atom atom = XInternAtom(display, name, True);
    if (atom == 0) return 0;
    Atom actualType = 0;
    int actualFormat = 0;
    unsigned long nitems = 0, bytesAfter = 0;
    unsigned char *data = nullptr;
    if (XGetWindowProperty(display, w, atom, 0, maxItems, False, XA_CARDINAL,
                           &actualType, &actualFormat, &nitems, &bytesAfter, &data) != Success)
        return 0;
    int n = 0;
    if (data && actualFormat == 32)
    {
        n = (int)nitems;
        if (n > maxItems) n = maxItems;
        for (int i = 0; i < n; ++i) out[i] = (unsigned long)((long *)data)[i];
    }
    if (data) XFree(data);
    return n;
}

bool Platform_FitWindowedResolution(int *width, int *height)
{
    if (!width || !height || *width <= 0 || *height <= 0) return false;
    if (s_info.waylandDisplay != nullptr) {
        if (s_wl.outputWidth <= 0 || s_wl.outputHeight <= 0) return false;
        const int maxW = s_wl.outputWidth - 80;
        const int maxH = s_wl.outputHeight - 120;
        if (maxW <= 0 || maxH <= 0) return false;
        bool changed = false;
        if (*width > maxW) { *width = maxW; changed = true; }
        if (*height > maxH) { *height = maxH; changed = true; }
        return changed;
    }
    if (!s_info.x11Display || !s_info.x11Window) return false;
    Display *display = (Display *)s_info.x11Display;
    Window window = (Window)s_info.x11Window;
    int screen = DefaultScreen(display);
    Window root = RootWindow(display, screen);

    int workW = DisplayWidth(display, screen), workH = DisplayHeight(display, screen);
    unsigned long workArea[64];
    int waCount = GetCardinalProperty(display, root, "_NET_WORKAREA", workArea, 64);
    if (waCount >= 4)
    {
        unsigned long desktop[1] = { 0 };
        int cur = (GetCardinalProperty(display, root, "_NET_CURRENT_DESKTOP", desktop, 1) == 1) ? (int)desktop[0] : 0;
        int off = (cur >= 0 && (cur + 1) * 4 <= waCount) ? cur * 4 : 0;
        if (workArea[off + 2] > 0 && workArea[off + 3] > 0)
        {
            workW = (int)workArea[off + 2];
            workH = (int)workArea[off + 3];
        }
    }

    // The frame around the client area (caption, borders) is extra space the window needs.
    unsigned long frame[4] = { 0, 0, 0, 0 };
    bool haveFrame = (GetCardinalProperty(display, window, "_NET_FRAME_EXTENTS", frame, 4) == 4);
    if (haveFrame && frame[0] + frame[1] + frame[2] + frame[3] == 0)
        haveFrame = false;
    if (!haveFrame)
    {
        // A fullscreen or never decorated window has no frame extents yet; the window manager
        // adds the caption once it is made windowed. Reserve room for a typical caption and
        // borders instead of assuming none, or the caption pushes the bottom off the work area.
        // left, right, top, bottom
        frame[0] = 4; frame[1] = 4; frame[2] = 48; frame[3] = 4;
    }
    const int maxW = workW - (int)(frame[0] + frame[1]);
    const int maxH = workH - (int)(frame[2] + frame[3]);
    if (maxW <= 0 || maxH <= 0) return false;

    bool changed = false;
    if (*width > maxW) { *width = maxW; changed = true; }
    if (*height > maxH) { *height = maxH; changed = true; }
    return changed;
}
