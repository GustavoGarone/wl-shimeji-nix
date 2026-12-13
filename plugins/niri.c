/*
    niri support plugin for wl_shimeji

    Follows niri's IPC event stream and reports the most recently focused
    floating window on a visible workspace as the "active IE", so mascots can
    walk on it, climb its sides and hang from it. Tiled windows are not
    reported: niri's IPC gives no on-screen position for them.

    Moves requested by mascots (carrying, throwing) are sent as relative
    MoveFloatingWindow actions.

    niri's IPC doesn't expose the work area (the output minus panels), so
    this plugin doesn't export wl_shimeji_plugin_workarea; wl_shimeji then
    uses its workarea_offset_x/y settings.

    GPL-2.0-only, like wl_shimeji.
*/

#include "common.h"

#include <glob.h>

#define PLUGIN_NAME    "NiriSupport"
#define PLUGIN_VERSION "1.0.0"
#define PLUGIN_AUTHOR  "wl-shimeji-nix"
#define PLUGIN_DESC    "niri IPC: floating windows as interactive environment"

// Ignore niri's layout reports for a window this long after we moved it, so
// reports that predate our moves don't fight the positions just requested.
#define OWN_MOVE_GRACE_NS (250LL * 1000 * 1000)
#define RECONNECT_NS      (2000LL * 1000 * 1000)

struct win {
    uint64_t id, ws;
    bool floating, has_pos;
    double tx, ty;      // tile position in the workspace view (output-local)
    double ox, oy;      // window offset inside its tile
    int w, h;
    double fts;         // focus timestamp, seconds
    int64_t moved_ns;   // last time we moved it
    bool has_orig;      // position before mascots moved it, for restore
    double orig_tx, orig_ty;
    // Latest layout niri reported while we were moving the window; applied
    // once our moves settle (niri may clamp positions, so it's the truth).
    bool pending, p_has_pos;
    double p_tx, p_ty, p_ox, p_oy;
    int p_w, p_h;
};

struct wspace { uint64_t id; char output[64]; bool active; };
struct output { char name[64]; int x, y, w, h; };

static set_active_ie_func set_ie_cb;
static window_moved_hint_func moved_hint_cb;

static char sock_path[108];
static int ev_fd = -1, cmd_fd = -1;
static int64_t last_connect_ns;

static char *buf;
static size_t buf_len, buf_cap;

static struct win *wins;
static size_t n_wins, cap_wins;
static struct wspace *wss;
static size_t n_wss, cap_wss;
static struct output *outs;
static size_t n_outs, cap_outs;
static bool overview_open;
static bool dirty;

// What we last told wl_shimeji
static bool rep_active;
static uint64_t rep_id;
static int rep_x, rep_y, rep_w, rep_h;

#define GROW(arr, n, cap) \
    ((n) < (cap) || ((arr) = realloc((arr), ((cap) = (cap) ? (cap) * 2 : 16) * sizeof(*(arr)))))

static double jtimestamp(jv *ts)
{
    if (jnull(ts)) return 0;
    return (double)ju64(jget(ts, "secs")) + jnum(jget(ts, "nanos")) / 1e9;
}

/* ---------- state ---------- */

static struct win *win_find(uint64_t id)
{
    for (size_t i = 0; i < n_wins; i++)
        if (wins[i].id == id) return &wins[i];
    return NULL;
}

static struct wspace *ws_find(uint64_t id)
{
    for (size_t i = 0; i < n_wss; i++)
        if (wss[i].id == id) return &wss[i];
    return NULL;
}

static struct output *out_find(const char *name)
{
    for (size_t i = 0; i < n_outs; i++)
        if (!strcmp(outs[i].name, name)) return &outs[i];
    return NULL;
}

static void commit_layout(struct win *w)
{
    if (!w->pending) return;
    w->pending = false;
    w->has_pos = w->p_has_pos;
    if (w->p_has_pos) {
        w->tx = w->p_tx;
        w->ty = w->p_ty;
    }
    w->ox = w->p_ox;
    w->oy = w->p_oy;
    w->w = w->p_w;
    w->h = w->p_h;
    dirty = true;
}

static void apply_layout(struct win *w, jv *layout)
{
    if (jnull(layout)) return;

    double a, b;
    w->p_has_pos = jpair(jget(layout, "tile_pos_in_workspace_view"), &w->p_tx, &w->p_ty);
    if (jpair(jget(layout, "window_offset_in_tile"), &a, &b)) {
        w->p_ox = a;
        w->p_oy = b;
    }
    if (jpair(jget(layout, "window_size"), &a, &b)) {
        w->p_w = (int)a;
        w->p_h = (int)b;
    }
    w->pending = true;

    // While a mascot is moving the window, keep our own optimistic position.
    if (w->moved_ns && now_ns() - w->moved_ns < OWN_MOVE_GRACE_NS) return;
    commit_layout(w);
}

static void upsert_window(jv *jw)
{
    if (jnull(jw)) return;
    uint64_t id = ju64(jget(jw, "id"));
    struct win *w = win_find(id);
    if (!w) {
        if (!GROW(wins, n_wins, cap_wins)) return;
        w = &wins[n_wins++];
        memset(w, 0, sizeof(*w));
        w->id = id;
    }
    jv *jws = jget(jw, "workspace_id");
    w->ws = jnull(jws) ? 0 : ju64(jws);
    w->floating = jbool(jget(jw, "is_floating"));
    w->fts = jtimestamp(jget(jw, "focus_timestamp"));
    apply_layout(w, jget(jw, "layout"));
}

static void remove_window(uint64_t id)
{
    for (size_t i = 0; i < n_wins; i++) {
        if (wins[i].id == id) {
            wins[i] = wins[--n_wins];
            return;
        }
    }
}

// Blocking request on a fresh connection; only used for the rare Outputs query.
static void query_outputs(void)
{
    int fd = unix_connect(sock_path);
    if (fd < 0) return;
    set_timeout(fd, 300);
    static const char req[] = "\"Outputs\"\n";
    char *reply = write_all(fd, req, sizeof(req) - 1) ? read_reply(fd, '\n', NULL) : NULL;
    close(fd);
    if (!reply) return;

    jv *root = jparse(reply, strlen(reply));
    free(reply);
    jv *map = jget(jget(root, "Ok"), "Outputs");
    if (map && map->type == json_type_object) {
        n_outs = 0;
        for (struct json_object_element_s *e = ((struct json_object_s *)map->payload)->start; e; e = e->next) {
            jv *lg = jget(e->value, "logical");
            if (jnull(lg)) continue; // disabled output
            if (!GROW(outs, n_outs, cap_outs)) break;
            struct output *o = &outs[n_outs++];
            size_t len = e->name->string_size < sizeof(o->name) - 1 ? e->name->string_size : sizeof(o->name) - 1;
            memcpy(o->name, e->name->string, len);
            o->name[len] = 0;
            o->x = (int)jnum(jget(lg, "x"));
            o->y = (int)jnum(jget(lg, "y"));
            o->w = (int)jnum(jget(lg, "width"));
            o->h = (int)jnum(jget(lg, "height"));
        }
    }
    free(root);
}

static void handle_event(jv *ev)
{
    jv *e;

    if ((e = jget(ev, "WindowsChanged"))) {
        n_wins = 0;
        JFOR(el, jget(e, "windows")) upsert_window(el->value);
    } else if ((e = jget(ev, "WindowOpenedOrChanged"))) {
        upsert_window(jget(e, "window"));
    } else if ((e = jget(ev, "WindowClosed"))) {
        remove_window(ju64(jget(e, "id")));
    } else if ((e = jget(ev, "WindowFocusTimestampChanged"))) {
        struct win *w = win_find(ju64(jget(e, "id")));
        if (w) w->fts = jtimestamp(jget(e, "focus_timestamp"));
    } else if ((e = jget(ev, "WindowLayoutsChanged"))) {
        JFOR(el, jget(e, "changes")) {
            struct win *w = win_find(ju64(jidx(el->value, 0)));
            if (w) apply_layout(w, jidx(el->value, 1));
        }
    } else if ((e = jget(ev, "WorkspacesChanged"))) {
        n_wss = 0;
        JFOR(el, jget(e, "workspaces")) {
            if (!GROW(wss, n_wss, cap_wss)) break;
            struct wspace *s = &wss[n_wss++];
            s->id = ju64(jget(el->value, "id"));
            jstr(jget(el->value, "output"), s->output, sizeof(s->output));
            s->active = jbool(jget(el->value, "is_active"));
        }
        query_outputs(); // outputs may have been added or removed
    } else if ((e = jget(ev, "WorkspaceActivated"))) {
        struct wspace *s = ws_find(ju64(jget(e, "id")));
        if (s) {
            for (size_t i = 0; i < n_wss; i++)
                if (!strcmp(wss[i].output, s->output)) wss[i].active = false;
            s->active = true;
        }
    } else if ((e = jget(ev, "OverviewOpenedOrClosed"))) {
        overview_open = jbool(jget(e, "is_open"));
    } else {
        return;
    }
    dirty = true;
}

static bool global_pos(const struct win *w, int *x, int *y)
{
    struct wspace *s = ws_find(w->ws);
    if (!s || !s->active) return false;
    struct output *o = out_find(s->output);
    if (!o) return false;
    *x = o->x + (int)(w->tx + w->ox);
    *y = o->y + (int)(w->ty + w->oy);
    return true;
}

static struct win *pick_active(int *x, int *y)
{
    if (overview_open) return NULL;
    struct win *best = NULL;
    int bx = 0, by = 0;
    for (size_t i = 0; i < n_wins; i++) {
        struct win *w = &wins[i];
        int gx, gy;
        if (!w->floating || !w->has_pos || w->w <= 0 || w->h <= 0) continue;
        if (!global_pos(w, &gx, &gy)) continue;
        if (!best || w->fts > best->fts) {
            best = w;
            bx = gx;
            by = gy;
        }
    }
    *x = bx;
    *y = by;
    return best;
}

static void report(void)
{
    int x = 0, y = 0;
    struct win *w = pick_active(&x, &y);
    bool active = w != NULL;

    if (active == rep_active &&
        (!active || (w->id == rep_id && x == rep_x && y == rep_y && w->w == rep_w && w->h == rep_h)))
        return;

    // The window changed under the mascots (another window, or moved or
    // resized by the user rather than by a mascot): carrying mascots let go.
    if (rep_active) {
        bool same = active && w->id == rep_id;
        bool own_move = same && w->moved_ns && now_ns() - w->moved_ns < OWN_MOVE_GRACE_NS * 2;
        if (!own_move) moved_hint_cb();
    }

    if (active && (!rep_active || w->id != rep_id))
        DEBUG("[NiriSupport] active window %llu at %d,%d %dx%d", (unsigned long long)w->id, x, y, w->w, w->h);

    rep_active = active;
    rep_id = active ? w->id : 0;
    rep_x = x;
    rep_y = y;
    rep_w = active ? w->w : 0;
    rep_h = active ? w->h : 0;
    set_ie_cb(active, rep_x, rep_y, rep_w, rep_h);
}

/* ---------- connection ---------- */

// NIRI_SOCKET, else the socket niri creates for this Wayland display
// ($XDG_RUNTIME_DIR/niri.<display>.<pid>.sock): systemd user services don't
// always get NIRI_SOCKET imported.
static bool find_socket(void)
{
    const char *wd = getenv("WAYLAND_DISPLAY");
    const char *p = getenv("NIRI_SOCKET");
    if (p && *p) {
        // niri names it niri.<display>.<pid>.sock; another display's socket
        // was inherited from an outer session (e.g. a nested compositor).
        const char *base = strrchr(p, '/') ? strrchr(p, '/') + 1 : p;
        char prefix[128];
        snprintf(prefix, sizeof(prefix), "niri.%s.", wd ? wd : "");
        if (!wd || !*wd || strncmp(base, "niri.", 5) || !strncmp(base, prefix, strlen(prefix))) {
            snprintf(sock_path, sizeof(sock_path), "%s", p);
            return strlen(p) < sizeof(sock_path);
        }
    }

    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return false;
    char pattern[256];
    snprintf(pattern, sizeof(pattern), "%s/niri.%s.*.sock", rt, wd && *wd ? wd : "*");

    glob_t g;
    if (glob(pattern, 0, NULL, &g)) return false;
    bool found = false;
    // Newest pids sort last; prefer a socket that accepts connections.
    for (size_t i = g.gl_pathc; i-- > 0 && !found;) {
        int fd = unix_connect(g.gl_pathv[i]);
        if (fd < 0) continue;
        close(fd);
        snprintf(sock_path, sizeof(sock_path), "%s", g.gl_pathv[i]);
        found = strlen(g.gl_pathv[i]) < sizeof(sock_path);
    }
    globfree(&g);
    return found;
}

static void connect_events(void)
{
    last_connect_ns = now_ns();
    int fd = unix_connect(sock_path);
    if (fd < 0) return;
    static const char req[] = "\"EventStream\"\n";
    if (!write_all(fd, req, sizeof(req) - 1)) {
        close(fd);
        return;
    }
    set_nonblock(fd);
    ev_fd = fd;
    buf_len = 0;
    query_outputs();
}

static void drain_cmd_replies(void)
{
    if (cmd_fd < 0) return;
    char tmp[4096];
    for (;;) {
        ssize_t n = read(cmd_fd, tmp, sizeof(tmp));
        if (n > 0) continue;
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
        close(cmd_fd); // EOF or error; reconnect on the next move
        cmd_fd = -1;
        return;
    }
}

static bool send_move(uint64_t id, int dx, int dy)
{
    if (cmd_fd < 0) {
        cmd_fd = unix_connect(sock_path);
        if (cmd_fd < 0) return false;
        set_nonblock(cmd_fd);
    }
    char req[256];
    int len = snprintf(req, sizeof(req),
                       "{\"Action\":{\"MoveFloatingWindow\":{\"id\":%llu,"
                       "\"x\":{\"AdjustFixed\":%d},\"y\":{\"AdjustFixed\":%d}}}}\n",
                       (unsigned long long)id, dx, dy);
    if (!write_all(cmd_fd, req, (size_t)len)) {
        close(cmd_fd);
        cmd_fd = -1;
        return false;
    }
    return true;
}

/* ---------- plugin entry points ---------- */

int wl_shimeji_plugin_init(plugin_t *self, set_cursor_pos_func set_cursor, set_active_ie_func set_ie,
                           window_moved_hint_func moved_hint)
{
    UNUSED(set_cursor); // niri's IPC doesn't expose the pointer position

    if (!find_socket()) {
        DEBUG("[NiriSupport] no niri IPC socket, not running under niri");
        return -1;
    }

    set_ie_cb = set_ie;
    moved_hint_cb = moved_hint;

    connect_events();
    if (ev_fd < 0) {
        WARN("[NiriSupport] could not connect to niri at %s", sock_path);
        return -1;
    }

    return plugin_init(self, PLUGIN_NAME, PLUGIN_VERSION, PLUGIN_AUTHOR, PLUGIN_DESC,
                       version_to_i64(WL_SHIMEJI_PLUGIN_TARGET_VERSION));
}

int wl_shimeji_plugin_tick(plugin_t *self)
{
    UNUSED(self);

    if (ev_fd < 0) {
        if (now_ns() - last_connect_ns > RECONNECT_NS) connect_events();
        if (ev_fd < 0) return 0;
    }

    for (;;) {
        if (buf_cap - buf_len < 65536) {
            char *nb = realloc(buf, buf_cap ? buf_cap * 2 : 131072);
            if (!nb) break;
            buf = nb;
            buf_cap = buf_cap ? buf_cap * 2 : 131072;
        }
        ssize_t n = read(ev_fd, buf + buf_len, buf_cap - buf_len);
        if (n > 0) {
            buf_len += (size_t)n;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) break;
        // niri went away (restart, crash): drop state and retry later
        WARN("[NiriSupport] event stream closed (%s), reconnecting", n == 0 ? "EOF" : strerror(errno));
        close(ev_fd);
        ev_fd = -1;
        n_wins = n_wss = 0;
        dirty = true;
        break;
    }

    size_t start = 0;
    for (size_t i = 0; i < buf_len; i++) {
        if (buf[i] != '\n') continue;
        jv *ev = jparse(buf + start, i - start);
        if (ev) {
            handle_event(ev);
            free(ev);
        }
        start = i + 1;
    }
    memmove(buf, buf + start, buf_len - start);
    buf_len -= start;

    drain_cmd_replies();

    // Moves have settled: take niri's word for where the windows ended up.
    int64_t now = now_ns();
    for (size_t i = 0; i < n_wins; i++)
        if (wins[i].pending && now - wins[i].moved_ns >= OWN_MOVE_GRACE_NS) commit_layout(&wins[i]);

    if (dirty) {
        dirty = false;
        report();
    }
    return 0;
}

// Called from inside wl_shimeji's environment tick with its lock held:
// never call back into wl_shimeji from here.
int wl_shimeji_plugin_move(plugin_t *self, int x, int y)
{
    UNUSED(self);
    if (!rep_active) return -1;
    struct win *w = win_find(rep_id);
    if (!w) return -1;

    // wl_shimeji asks for an absolute position; several mascots may ask in
    // the same tick, so measure from our latest (optimistic) position, not
    // from what was last reported.
    int cx, cy;
    if (!global_pos(w, &cx, &cy)) return -1;
    int dx = x - cx, dy = y - cy;
    if (!dx && !dy) return 0;

    if (!send_move(w->id, dx, dy)) return -1;

    if (!w->has_orig) {
        w->has_orig = true;
        w->orig_tx = w->tx;
        w->orig_ty = w->ty;
    }
    w->tx += dx;
    w->ty += dy;
    w->moved_ns = now_ns();
    dirty = true; // reported on the next tick, outside the lock
    return 0;
}

// Put windows that mascots moved back where they were.
int wl_shimeji_plugin_restore(plugin_t *self)
{
    UNUSED(self);
    int moved = 0;
    for (size_t i = 0; i < n_wins; i++) {
        struct win *w = &wins[i];
        if (!w->has_orig) continue;
        int dx = (int)(w->orig_tx - w->tx), dy = (int)(w->orig_ty - w->ty);
        w->has_orig = false;
        if (!dx && !dy) continue;
        if (!send_move(w->id, dx, dy)) break;
        w->tx += dx;
        w->ty += dy;
        w->moved_ns = now_ns();
        moved++;
    }
    dirty = true;
    return moved ? 0 : -1;
}

int wl_shimeji_plugin_activate(plugin_t *self)
{
    UNUSED(self);
    dirty = true;
    return 0;
}

void wl_shimeji_plugin_deinit(plugin_t *self)
{
    if (ev_fd >= 0) close(ev_fd);
    if (cmd_fd >= 0) close(cmd_fd);
    ev_fd = cmd_fd = -1;
    free(buf);
    buf = NULL;
    buf_len = buf_cap = 0;
    free(wins);
    wins = NULL;
    n_wins = cap_wins = 0;
    free(wss);
    wss = NULL;
    n_wss = cap_wss = 0;
    free(outs);
    outs = NULL;
    n_outs = cap_outs = 0;
    plugin_deinit(self);
}
