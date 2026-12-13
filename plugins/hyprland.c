/*
    Hyprland support plugin for wl_shimeji

    Reports Hyprland's focused window (tiled or floating) as the "active IE",
    so mascots can walk on it, climb its sides and hang from it. Fullscreen
    windows are not reported.

    - Listens to .socket2.sock events to know when to re-query the focused
      window; Hyprland sends no events while a window is dragged or resized,
      so the focused window is also polled (~8 Hz) while one is reported.
    - Moves requested by mascots (carrying, throwing) apply to floating
      windows only (movewindowpixel, or hl.dsp.window.move on Hyprland
      0.57+); for tiled windows the move is refused and mascots let go.
    - Exports wl_shimeji_plugin_workarea from monitors[].reserved, so
      wl_shimeji knows how panels shift its overlay.
    - Provides the pointer position (j/cursorpos) for cursor-aware behaviours.

    GPL-2.0-only, like wl_shimeji.
*/

#include "common.h"

#include <glob.h>

#define PLUGIN_NAME    "HyprlandSupport"
#define PLUGIN_VERSION "1.0.0"
#define PLUGIN_AUTHOR  "wl-shimeji-nix"
#define PLUGIN_DESC    "Hyprland IPC: focused window as interactive environment"

#define OWN_MOVE_GRACE_NS (250LL * 1000 * 1000)
#define RECONNECT_NS      (2000LL * 1000 * 1000)
#define POLL_TICKS        3 // wl_shimeji ticks every 40 ms
#define REQ_TIMEOUT_MS    100
#define MAX_MONITORS      16
#define MAX_MOVED         32

struct monitor { int x, y, w, h; int reserved[4]; };

static set_cursor_pos_func set_cursor_cb;
static set_active_ie_func set_ie_cb;
static window_moved_hint_func moved_hint_cb;

static char req_path[108], ev_path[108];
static int ev_fd = -1;
static int64_t last_connect_ns;
static char *evbuf;
static size_t ev_len, ev_cap;

static bool window_dirty = true, monitors_dirty = true;
static unsigned tick_no;

static struct monitor monitors[MAX_MONITORS];
static int n_monitors;

// The focused window as last queried (or as we optimistically moved it)
static bool cur_active, cur_floating;
static char cur_addr[32];
static int cur_x, cur_y, cur_w, cur_h;
static int64_t moved_ns;

// What we last told wl_shimeji
static bool rep_active;
static char rep_addr[32];
static int rep_x, rep_y, rep_w, rep_h;

// Windows mascots moved, for restore
static struct { char addr[32]; int x, y; } orig[MAX_MOVED];
static int n_orig;

/* ---------- IPC ---------- */

// One request per connection, as hyprctl does. Returns a malloc'd reply.
static char *request(const char *req)
{
    int fd = unix_connect(req_path);
    if (fd < 0) return NULL;
    set_timeout(fd, REQ_TIMEOUT_MS);
    char *reply = write_all(fd, req, strlen(req)) ? read_reply(fd, 0, NULL) : NULL;
    close(fd);
    return reply;
}

static jv *request_json(const char *req)
{
    char *reply = request(req);
    if (!reply) return NULL;
    jv *v = jparse(reply, strlen(reply));
    free(reply);
    return v;
}

static bool set_paths(const char *dir)
{
    int a = snprintf(req_path, sizeof(req_path), "%s/.socket.sock", dir);
    int b = snprintf(ev_path, sizeof(ev_path), "%s/.socket2.sock", dir);
    return a > 0 && (size_t)a < sizeof(req_path) && b > 0 && (size_t)b < sizeof(ev_path);
}

// Does the instance in dir serve our Wayland display? Its hyprland.lock
// holds the compositor's pid, then its WAYLAND_DISPLAY.
static bool serves_our_display(const char *dir)
{
    const char *wd = getenv("WAYLAND_DISPLAY");
    if (!wd || !*wd) return true; // can't tell
    char path[300], line[128] = {0};
    snprintf(path, sizeof(path), "%s/hyprland.lock", dir);
    FILE *f = fopen(path, "r");
    if (!f) return true; // older Hyprland: can't tell
    bool ok = true;
    if (fgets(line, sizeof(line), f) && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\n")] = 0;
        ok = !strcmp(line, wd);
    }
    fclose(f);
    return ok;
}

// $XDG_RUNTIME_DIR/hypr/$HYPRLAND_INSTANCE_SIGNATURE; when the signature
// isn't in the service environment, the live instance serving our display.
// The signature is ignored when it belongs to another compositor (nested
// sessions inherit it).
static bool find_instance(void)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return false;
    char dir[256];

    const char *sig = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    if (sig && *sig) {
        snprintf(dir, sizeof(dir), "%s/hypr/%s", rt, sig);
        if (serves_our_display(dir)) return set_paths(dir);
    }

    char pattern[256];
    snprintf(pattern, sizeof(pattern), "%s/hypr/*/.socket2.sock", rt);
    glob_t g;
    if (glob(pattern, 0, NULL, &g)) return false;
    bool found = false;
    for (size_t i = 0; i < g.gl_pathc && !found; i++) {
        snprintf(dir, sizeof(dir), "%s", g.gl_pathv[i]);
        *strrchr(dir, '/') = 0;
        if (!serves_our_display(dir) || !getenv("WAYLAND_DISPLAY")) continue;
        int fd = unix_connect(g.gl_pathv[i]);
        if (fd < 0) continue;
        close(fd);
        found = set_paths(dir);
    }
    globfree(&g);
    return found;
}

static void connect_events(void)
{
    last_connect_ns = now_ns();
    ev_fd = unix_connect(ev_path);
    if (ev_fd < 0) return;
    set_nonblock(ev_fd);
    ev_len = 0;
    window_dirty = monitors_dirty = true;
}

// Hyprland 0.57 replaced dispatchers with Lua (hl.dsp.*); older releases
// take "movewindowpixel". Try the old form first, remember what works.
static enum { DISPATCH_UNKNOWN, DISPATCH_LEGACY, DISPATCH_LUA } dispatch_mode;

static bool move_window(const char *addr, int x, int y)
{
    for (int attempt = 0; attempt < 2; attempt++) {
        bool lua = dispatch_mode == DISPATCH_LUA || (dispatch_mode == DISPATCH_UNKNOWN && attempt == 1);
        char req[192];
        if (lua)
            snprintf(req, sizeof(req), "/dispatch hl.dsp.window.move({ x = %d, y = %d, window = \"address:%s\" })", x,
                     y, addr);
        else
            snprintf(req, sizeof(req), "/dispatch movewindowpixel exact %d %d,address:%s", x, y, addr);
        char *reply = request(req);
        bool ok = reply && !strncmp(reply, "ok", 2);
        free(reply);
        if (ok) {
            dispatch_mode = lua ? DISPATCH_LUA : DISPATCH_LEGACY;
            return true;
        }
        if (dispatch_mode != DISPATCH_UNKNOWN) return false;
    }
    return false;
}

/* ---------- state ---------- */

static void query_monitors(void)
{
    jv *root = request_json("j/monitors");
    if (!root || root->type != json_type_array) {
        free(root);
        return;
    }
    n_monitors = 0;
    JFOR(el, root) {
        if (n_monitors == MAX_MONITORS) break;
        jv *m = el->value;
        struct monitor *o = &monitors[n_monitors++];
        double scale = jnum(jget(m, "scale"));
        if (scale <= 0) scale = 1;
        int transform = (int)jnum(jget(m, "transform"));
        // width/height are the mode's pixels; wl_shimeji works in logical ones.
        double w = jnum(jget(m, "width")) / scale, h = jnum(jget(m, "height")) / scale;
        if (transform & 1) {
            double t = w;
            w = h;
            h = t;
        }
        o->x = (int)jnum(jget(m, "x"));
        o->y = (int)jnum(jget(m, "y"));
        o->w = (int)(w + 0.5);
        o->h = (int)(h + 0.5);
        jv *r = jget(m, "reserved");
        for (int i = 0; i < 4; i++) o->reserved[i] = (int)jnum(jidx(r, (size_t)i));
    }
    free(root);
}

static void query_window(void)
{
    jv *w = request_json("j/activewindow");
    if (!w) return; // keep the last known state on a failed request

    char addr[32] = {0};
    jstr(jget(w, "address"), addr, sizeof(addr));
    jv *fs = jget(w, "fullscreen");
    // fullscreen is a mode (bit 1: maximized, bit 2: fullscreen) on current
    // Hyprland, a bool on older releases.
    bool fullscreen = fs && (fs->type == json_type_true || ((int)jnum(fs) & 2));
    double x, y, ww, hh;
    bool ok = addr[0] && jpair(jget(w, "at"), &x, &y) && jpair(jget(w, "size"), &ww, &hh) && ww > 0 && hh > 0 &&
              !fullscreen && !jbool(jget(w, "hidden")) && (jnull(jget(w, "mapped")) || jbool(jget(w, "mapped")));

    // Right after our own moves Hyprland may still report the old position.
    bool keep_pos = ok && cur_active && !strcmp(addr, cur_addr) && now_ns() - moved_ns < OWN_MOVE_GRACE_NS;

    cur_active = ok;
    cur_floating = ok && jbool(jget(w, "floating"));
    snprintf(cur_addr, sizeof(cur_addr), "%s", ok ? addr : "");
    if (ok && !keep_pos) {
        cur_x = (int)x;
        cur_y = (int)y;
    }
    cur_w = ok ? (int)ww : 0;
    cur_h = ok ? (int)hh : 0;
    free(w);
}

static void query_cursor(void)
{
    jv *c = request_json("j/cursorpos");
    if (!c) return;
    jv *x = jget(c, "x"), *y = jget(c, "y");
    if (x && y) set_cursor_cb((int32_t)jnum(x), (int32_t)jnum(y));
    free(c);
}

static void report(void)
{
    if (cur_active == rep_active &&
        (!cur_active || (!strcmp(cur_addr, rep_addr) && cur_x == rep_x && cur_y == rep_y && cur_w == rep_w &&
                         cur_h == rep_h)))
        return;

    // Another window, or this one moved or resized by the user rather than
    // by a mascot: carrying mascots let go.
    if (rep_active) {
        bool same = cur_active && !strcmp(cur_addr, rep_addr);
        bool own_move = same && now_ns() - moved_ns < OWN_MOVE_GRACE_NS * 2;
        if (!own_move) moved_hint_cb();
    }

    rep_active = cur_active;
    snprintf(rep_addr, sizeof(rep_addr), "%s", cur_addr);
    rep_x = cur_x;
    rep_y = cur_y;
    rep_w = cur_w;
    rep_h = cur_h;
    set_ie_cb(rep_active, rep_x, rep_y, rep_w, rep_h);
}

static void handle_event(const char *line)
{
    const char *sep = strstr(line, ">>");
    if (!sep) return;
    size_t n = (size_t)(sep - line);
#define IS(name) (n == sizeof(name) - 1 && !memcmp(line, name, n))
    if (IS("monitoradded") || IS("monitoraddedv2") || IS("monitorremoved") || IS("monitorremovedv2") ||
        IS("configreloaded") || IS("openlayer") || IS("closelayer")) {
        // Bars come and go with layers; reserved areas follow them.
        monitors_dirty = true;
        window_dirty = true;
    } else if (IS("activewindowv2") || IS("openwindow") || IS("closewindow") || IS("movewindowv2") ||
               IS("changefloatingmode") || IS("fullscreen") || IS("workspacev2") || IS("focusedmonv2") ||
               IS("activespecial") || IS("activespecialv2") || IS("minimized") || IS("pin")) {
        window_dirty = true;
    }
#undef IS
}

/* ---------- plugin entry points ---------- */

int wl_shimeji_plugin_init(plugin_t *self, set_cursor_pos_func set_cursor, set_active_ie_func set_ie,
                           window_moved_hint_func moved_hint)
{
    if (!find_instance()) {
        DEBUG("[HyprlandSupport] no Hyprland instance found, not running under Hyprland");
        return -1;
    }

    set_cursor_cb = set_cursor;
    set_ie_cb = set_ie;
    moved_hint_cb = moved_hint;

    connect_events();
    if (ev_fd < 0) {
        WARN("[HyprlandSupport] could not connect to %s", ev_path);
        return -1;
    }

    return plugin_init(self, PLUGIN_NAME, PLUGIN_VERSION, PLUGIN_AUTHOR, PLUGIN_DESC,
                       version_to_i64(WL_SHIMEJI_PLUGIN_TARGET_VERSION));
}

int wl_shimeji_plugin_tick(plugin_t *self)
{
    UNUSED(self);
    tick_no++;

    if (ev_fd < 0 && now_ns() - last_connect_ns > RECONNECT_NS) connect_events();

    while (ev_fd >= 0) {
        if (ev_cap - ev_len < 8192) {
            char *nb = realloc(evbuf, ev_cap ? ev_cap * 2 : 16384);
            if (!nb) break;
            evbuf = nb;
            ev_cap = ev_cap ? ev_cap * 2 : 16384;
        }
        ssize_t n = read(ev_fd, evbuf + ev_len, ev_cap - ev_len - 1);
        if (n > 0) {
            ev_len += (size_t)n;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) break;
        WARN("[HyprlandSupport] event socket closed (%s), reconnecting", n == 0 ? "EOF" : strerror(errno));
        close(ev_fd);
        ev_fd = -1;
        cur_active = false;
        break;
    }

    size_t start = 0;
    for (size_t i = 0; i < ev_len; i++) {
        if (evbuf[i] != '\n') continue;
        evbuf[i] = 0;
        handle_event(evbuf + start);
        start = i + 1;
    }
    if (start) {
        memmove(evbuf, evbuf + start, ev_len - start);
        ev_len -= start;
    }

    if (ev_fd >= 0) {
        if (monitors_dirty) {
            monitors_dirty = false;
            query_monitors();
        }
        // Drags and resizes send no events: poll while a window is reported.
        if (window_dirty || (rep_active && tick_no % POLL_TICKS == 0)) {
            window_dirty = false;
            query_window();
        }
        if (tick_no % POLL_TICKS == 1) query_cursor();
    }

    report();
    return 0;
}

// Called from inside wl_shimeji's environment tick with its lock held:
// never call back into wl_shimeji from here.
int wl_shimeji_plugin_move(plugin_t *self, int x, int y)
{
    UNUSED(self);
    if (!cur_active || !cur_floating) return -1; // tiled windows stay put
    if (x == cur_x && y == cur_y) return 0;

    if (!move_window(cur_addr, x, y)) return -1;

    int i;
    for (i = 0; i < n_orig; i++)
        if (!strcmp(orig[i].addr, cur_addr)) break;
    if (i == n_orig && n_orig < MAX_MOVED) {
        snprintf(orig[n_orig].addr, sizeof(orig[n_orig].addr), "%s", cur_addr);
        orig[n_orig].x = cur_x;
        orig[n_orig].y = cur_y;
        n_orig++;
    }

    cur_x = x;
    cur_y = y;
    moved_ns = now_ns();
    return 0;
}

// Put windows that mascots moved back where they were.
int wl_shimeji_plugin_restore(plugin_t *self)
{
    UNUSED(self);
    int moved = 0;
    for (int i = 0; i < n_orig; i++)
        if (move_window(orig[i].addr, orig[i].x, orig[i].y)) moved++;
    n_orig = 0;
    window_dirty = true;
    return moved ? 0 : -1;
}

int wl_shimeji_plugin_activate(plugin_t *self)
{
    UNUSED(self);
    window_dirty = true;
    return 0;
}

int wl_shimeji_plugin_workarea(plugin_t *self, const char *output_name, int32_t x, int32_t y, int32_t width,
                               int32_t height, int32_t insets[4])
{
    UNUSED(self);
    UNUSED(output_name);
    for (int i = 0; i < n_monitors; i++) {
        const struct monitor *m = &monitors[i];
        // Fractional logical sizes round differently here and in wl_shimeji.
        if (m->x != x || m->y != y || abs(m->w - width) > 1 || abs(m->h - height) > 1) continue;
        for (int k = 0; k < 4; k++) insets[k] = m->reserved[k]; // left, top, right, bottom
        return 0;
    }
    return -1;
}

void wl_shimeji_plugin_deinit(plugin_t *self)
{
    if (ev_fd >= 0) close(ev_fd);
    ev_fd = -1;
    free(evbuf);
    evbuf = NULL;
    ev_len = ev_cap = 0;
    plugin_deinit(self);
}
