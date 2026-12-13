/*
    Helpers shared by the compositor plugins: JSON access on top of
    wl_shimeji's bundled json.h (sheredom), Unix sockets, monotonic time.

    GPL-2.0-only, like wl_shimeji.
*/

#ifndef WL_SHIMEJI_NIX_PLUGIN_COMMON_H
#define WL_SHIMEJI_NIX_PLUGIN_COMMON_H

#define _GNU_SOURCE

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include <wl_shimeji/plugins.h>
#include "json.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

typedef struct json_value_s jv;

static inline int64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

/* ---------- JSON ---------- */

// Parse a buffer; free() the result (json.h allocates it in one block).
static inline jv *jparse(const char *s, size_t len)
{
    return json_parse(s, len);
}

static inline bool jkey_eq(const struct json_string_s *k, const char *key)
{
    size_t n = strlen(key);
    return k->string_size == n && !memcmp(k->string, key, n);
}

static inline jv *jget(const jv *o, const char *key)
{
    if (!o || o->type != json_type_object) return NULL;
    for (struct json_object_element_s *e = ((struct json_object_s *)o->payload)->start; e; e = e->next)
        if (jkey_eq(e->name, key)) return e->value;
    return NULL;
}

static inline bool jnull(const jv *v) { return !v || v->type == json_type_null; }

static inline double jnum(const jv *v)
{
    if (!v || v->type != json_type_number) return 0;
    const struct json_number_s *n = v->payload;
    char tmp[64];
    size_t len = n->number_size < sizeof(tmp) - 1 ? n->number_size : sizeof(tmp) - 1;
    memcpy(tmp, n->number, len);
    tmp[len] = 0;
    return strtod(tmp, NULL);
}

static inline uint64_t ju64(const jv *v)
{
    if (!v || v->type != json_type_number) return 0;
    const struct json_number_s *n = v->payload;
    char tmp[32];
    size_t len = n->number_size < sizeof(tmp) - 1 ? n->number_size : sizeof(tmp) - 1;
    memcpy(tmp, n->number, len);
    tmp[len] = 0;
    return strtoull(tmp, NULL, 10);
}

static inline bool jbool(const jv *v)
{
    if (!v) return false;
    if (v->type == json_type_true) return true;
    if (v->type == json_type_number) return jnum(v) != 0;
    return false;
}

// Copy a string value into dst (always NUL-terminated); false if not a string.
static inline bool jstr(const jv *v, char *dst, size_t cap)
{
    if (!cap) return false;
    dst[0] = 0;
    if (!v || v->type != json_type_string) return false;
    const struct json_string_s *s = v->payload;
    size_t len = s->string_size < cap - 1 ? s->string_size : cap - 1;
    memcpy(dst, s->string, len);
    dst[len] = 0;
    return true;
}

static inline struct json_array_element_s *jfirst(const jv *a)
{
    if (!a || a->type != json_type_array) return NULL;
    return ((struct json_array_s *)a->payload)->start;
}

#define JFOR(el, arr) for (struct json_array_element_s *el = jfirst(arr); el; el = el->next)

static inline jv *jidx(const jv *a, size_t i)
{
    struct json_array_element_s *e = jfirst(a);
    while (e && i--) e = e->next;
    return e ? e->value : NULL;
}

static inline bool jpair(const jv *a, double *x, double *y)
{
    jv *v0 = jidx(a, 0), *v1 = jidx(a, 1);
    if (!v0 || !v1 || v0->type != json_type_number || v1->type != json_type_number) return false;
    *x = jnum(v0);
    *y = jnum(v1);
    return true;
}

/* ---------- sockets ---------- */

static inline int unix_connect(const char *path)
{
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    if (strlen(path) >= sizeof(addr.sun_path)) return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    strcpy(addr.sun_path, path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static inline bool write_all(int fd, const char *s, size_t len)
{
    while (len) {
        ssize_t n = write(fd, s, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        s += n;
        len -= (size_t)n;
    }
    return true;
}

static inline void set_nonblock(int fd)
{
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
}

static inline void set_timeout(int fd, long ms)
{
    struct timeval tv = { .tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

// Read until EOF, until `until` is seen (if not 0), or timeout. Returns a
// malloc'd NUL-terminated buffer (caller frees) or NULL.
static inline char *read_reply(int fd, char until, size_t *out_len)
{
    size_t len = 0, cap = 8192;
    char *buf = malloc(cap);
    if (!buf) return NULL;
    for (;;) {
        if (cap - len < 4096) {
            char *nb = realloc(buf, cap * 2);
            if (!nb) break;
            buf = nb;
            cap *= 2;
        }
        ssize_t n = read(fd, buf + len, cap - len - 1);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        len += (size_t)n;
        if (until && memchr(buf + len - n, until, (size_t)n)) break;
    }
    if (!len) {
        free(buf);
        return NULL;
    }
    buf[len] = 0;
    if (out_len) *out_len = len;
    return buf;
}

#endif
