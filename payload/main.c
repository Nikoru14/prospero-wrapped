/* Prospero Wrapped payload.
 *
 * A small HTTP server that runs on a jailbroken PS5 (sent to an ELF loader). It serves the Wrapped
 * web app and a read-only API that the app uses to build each user's year in review:
 *
 *   GET  /                 the web app (embedded at build time)
 *   GET  /api/users        local users: [{id (8 hex), uid, name}]
 *   POST /api/sql?db=X     run ONE read-only SQL statement on app.db (X=app) or the system logger's
 *                          session log (X=sl2); body = the SQL. Answers {columns, rows}.
 *   GET  /api/ls?path=P    list a folder under an allowed root
 *   GET  /api/file?path=P  a file under /user/appmeta/ (icons, param.json), or a param.json under
 *                          /system_data/priv/appmeta/ (names of games no longer installed)
 *   GET  /api/avatar?id=H  a user's profile picture from the system's profile cache
 *   GET  /api/quit         stop the payload
 *
 * Nothing is ever written to the console: databases are opened read-only.
 *
 * Where the data lives (learned from phantomptr/ps5upload, read on 13.60 consoles there):
 *   - app.db has one table per user with titleId + playedTimeOnConsole (seconds, lifetime).
 *   - sl2_log.db tbl_log holds one JSON document per finished session (event ApplicationSessionEndBi).
 *
 * HOST_BUILD compiles the same code for Linux so it can be tested against a fake console tree:
 * every console path is prefixed with $WRAPPED_ROOT.
 */
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "sqlite3.h"
#include "assets.h"

#define PORT 8686
#ifndef WRAPPED_VERSION
#define WRAPPED_VERSION "dev"
#endif
#define APP_DB "/system_data/priv/mms/app.db"
#define SL2_DB "/system_data/priv/system_logger2/nobackup/database/sl2_log.db"
#define USER_HOME "/user/home"
#define MAX_REQ (256 * 1024)
#define MAX_ROWS 200000
#define MAX_JSON (48u << 20)
#define MAX_FILE (16u << 20)

#ifdef HOST_BUILD
static int user_name(int uid, char *out, size_t cap) {
    snprintf(out, cap, "User %08x", uid);
    return 0;
}
static void notify(const char *msg) { fprintf(stderr, "[notify] %s\n", msg); }
static int g_elevated = 1;
#else
#include <ps5/kernel.h>
int sceUserServiceInitialize(void *params);
int sceUserServiceGetUserName(int user_id, char *name, size_t size);
typedef struct {
    char useless1[45];
    char message[3075];
} notify_request_t;
int sceKernelSendNotificationRequest(int device, notify_request_t *req, size_t size, int blocking);

static int user_name(int uid, char *out, size_t cap) {
    out[0] = '\0';
    return sceUserServiceGetUserName(uid, out, cap) == 0 ? 0 : -1;
}
static void notify(const char *msg) {
    notify_request_t req;
    memset(&req, 0, sizeof req);
    snprintf(req.message, sizeof req.message, "%s", msg);
    sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
}

/* Root credentials, every Sony capability, the system authid, and the process re-rooted at the
 * real filesystem root: without them /system_data/priv cannot be read. Same sequence as
 * phantomptr/ps5upload (runtime_apply_ucred_jailbreak); needs a loader with kernel R/W. */
static int g_elevated = -1;
static void elevate(void) {
    static const uint8_t caps[16] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                     0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    static const uint8_t attrs[32] = {0, 0, 0, 0x80};
    int rc = 0;
    rc |= kernel_set_ucred_uid(-1, 0);
    rc |= kernel_set_ucred_ruid(-1, 0);
    rc |= kernel_set_ucred_svuid(-1, 0);
    rc |= kernel_set_ucred_rgid(-1, 0);
    rc |= kernel_set_ucred_svgid(-1, 0);
    rc |= kernel_set_ucred_caps(-1, caps);
    rc |= kernel_set_ucred_attrs(-1, attrs);
    rc |= kernel_set_ucred_authid(-1, 0x4800000000000006ull);
    intptr_t root = kernel_get_root_vnode();
    if (root) {
        rc |= kernel_set_proc_rootdir(-1, root);
        rc |= kernel_set_proc_jaildir(-1, root);
    } else rc = -1;
    g_elevated = rc == 0 ? 1 : 0;
}
#endif

/* Console paths, prefixed with $WRAPPED_ROOT on a host build. */
static char g_root[512] = "";
static void cpath(char *out, size_t cap, const char *path) { snprintf(out, cap, "%s%s", g_root, path); }

/* ── growable buffer ─────────────────────────────────────────────────── */

typedef struct {
    char *p;
    size_t n, cap;
    int bad; /* out of memory or over MAX_JSON */
} buf_t;

static void bput(buf_t *b, const char *s, size_t n) {
    if (b->bad) return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        while (b->n + n + 1 > cap) cap *= 2;
        char *p = cap > MAX_JSON ? NULL : realloc(b->p, cap);
        if (!p) {
            b->bad = 1;
            return;
        }
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = '\0';
}
static void bputs(buf_t *b, const char *s) { bput(b, s, strlen(s)); }
static void bprintf(buf_t *b, const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n > 0) bput(b, tmp, (size_t)n < sizeof tmp ? (size_t)n : sizeof tmp - 1);
}
static void bjson(buf_t *b, const char *s) {
    bput(b, "\"", 1);
    for (const unsigned char *c = (const unsigned char *)s; c && *c; c++) {
        if (*c == '"') bput(b, "\\\"", 2);
        else if (*c == '\\') bput(b, "\\\\", 2);
        else if (*c < 0x20) bprintf(b, "\\u%04x", *c);
        else bput(b, (const char *)c, 1);
    }
    bput(b, "\"", 1);
}

/* ── HTTP helpers ────────────────────────────────────────────────────── */

static void send_all(int fd, const void *p, size_t n) {
    const char *c = p;
    while (n) {
        ssize_t w = send(fd, c, n, 0);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) continue;
            return;
        }
        c += w;
        n -= (size_t)w;
    }
}

static void respond(int fd, int code, const char *ctype, const void *body, size_t n) {
    const char *msg = code == 200 ? "OK" : code == 400 ? "Bad Request" : code == 403 ? "Forbidden"
                    : code == 404 ? "Not Found" : "Internal Server Error";
    char head[512];
    int h = snprintf(head, sizeof head,
                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                     "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\n\r\n",
                     code, msg, ctype, n);
    send_all(fd, head, (size_t)h);
    if (body && n) send_all(fd, body, n);
}

static void respond_err(int fd, int code, const char *err) {
    buf_t b = {0};
    bputs(&b, "{\"error\":");
    bjson(&b, err);
    bputs(&b, "}");
    respond(fd, code, "application/json", b.p, b.n);
    free(b.p);
}

static void respond_buf(int fd, buf_t *b) {
    if (b->bad) respond_err(fd, 500, "answer too large");
    else respond(fd, 200, "application/json", b->p, b->n);
}

/* Decoded value of `key` from a query string. */
static int qparam(const char *query, const char *key, char *out, size_t cap) {
    size_t kl = strlen(key);
    for (const char *p = query; p && *p;) {
        const char *end = strchr(p, '&');
        if (!end) end = p + strlen(p);
        if ((size_t)(end - p) > kl && !strncmp(p, key, kl) && p[kl] == '=') {
            size_t o = 0;
            for (const char *c = p + kl + 1; c < end && o + 1 < cap; c++) {
                if (*c == '+') out[o++] = ' ';
                else if (*c == '%' && c + 2 < end && isxdigit((unsigned char)c[1]) && isxdigit((unsigned char)c[2])) {
                    char hex[3] = {c[1], c[2], 0};
                    out[o++] = (char)strtol(hex, NULL, 16);
                    c += 2;
                } else out[o++] = *c;
            }
            out[o] = '\0';
            return 0;
        }
        p = *end ? end + 1 : end;
    }
    return -1;
}

/* A path the API may read: absolute, no "." or ".." parts, under one of `roots`. */
static int path_ok(const char *p, const char *const *roots) {
    if (p[0] != '/' || strstr(p, "/.") || strstr(p, "//")) return 0;
    for (; *roots; roots++) { /* the root itself, or anything below it */
        size_t n = strlen(*roots);
        if (!strncmp(p, *roots, n) && (p[n] == '\0' || p[n] == '/')) return 1;
    }
    return 0;
}

static const char *const LS_ROOTS[] = {"/user/home", "/user/appmeta", "/user/trophy2", "/user/trophy",
                                       "/system_data/priv/mms", NULL};
static const char *const FILE_ROOTS[] = {"/user/appmeta", NULL};
/* The system's own copy of each game's metadata; only its param.json files are served. */
static const char *const META_ROOTS[] = {"/system_data/priv/appmeta", NULL};

static int ends_with(const char *s, const char *tail) {
    size_t n = strlen(s), t = strlen(tail);
    return n >= t && !strcmp(s + n - t, tail);
}

/* ── /api/users and profiles ─────────────────────────────────────────── */

/* The system's profile cache for a user: avatar.png, picture.png and online.json (PSN details). */
static void profile_path(char *out, size_t cap, unsigned uid, const char *file) {
    char p[160];
    snprintf(p, sizeof p, "/system_data/priv/cache/profile/0x%08X/%s", uid, file);
    cpath(out, cap, p);
}

/* Copy the string value of "key" in a small JSON text into out ("" when missing). */
static void json_field(const char *text, const char *key, char *out, size_t cap) {
    out[0] = '\0';
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = text ? strstr(text, pat) : NULL;
    if (!p) return;
    p += strlen(pat);
    while (*p == ' ' || *p == ':' || *p == '\t') p++;
    if (*p != '"') return;
    p++;
    size_t o = 0;
    while (*p && *p != '"' && o + 1 < cap) {
        if (*p == '\\' && p[1]) p++;
        out[o++] = *p++;
    }
    out[o] = '\0';
}

static char *read_small(const char *path, size_t max) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    char *buf = malloc(max + 1);
    ssize_t n = buf ? read(fd, buf, max) : -1;
    close(fd);
    if (n < 0) {
        free(buf);
        return NULL;
    }
    buf[n] = '\0';
    return buf;
}

static void api_avatar(int fd, const char *query) {
    char id[16] = "";
    qparam(query, "id", id, sizeof id);
    int ok = strlen(id) == 8;
    for (int i = 0; ok && i < 8; i++) ok = isxdigit((unsigned char)id[i]) != 0;
    if (!ok) {
        respond_err(fd, 400, "bad user id");
        return;
    }
    unsigned uid = (unsigned)strtoul(id, NULL, 16);
    const char *names[] = {"avatar.png", "picture.png"};
    for (int k = 0; k < 2; k++) {
        char path[700];
        profile_path(path, sizeof path, uid, names[k]);
        int in = open(path, O_RDONLY);
        struct stat sb;
        if (in < 0) continue;
        if (fstat(in, &sb) == 0 && S_ISREG(sb.st_mode) && sb.st_size > 0 && sb.st_size < MAX_FILE) {
            char *data = malloc((size_t)sb.st_size);
            ssize_t got = 0, r;
            while (data && got < sb.st_size && (r = read(in, data + got, (size_t)(sb.st_size - got))) > 0) got += r;
            close(in);
            if (data && got == sb.st_size) respond(fd, 200, "image/png", data, (size_t)got);
            else respond_err(fd, 500, "cannot read avatar");
            free(data);
            return;
        }
        close(in);
    }
    respond_err(fd, 404, "no avatar");
}


static void api_users(int fd) {
    char dir[600];
    cpath(dir, sizeof dir, USER_HOME);
    DIR *d = opendir(dir);
    if (!d) {
        respond_err(fd, 500, "cannot open /user/home: is the payload running with full privileges?");
        return;
    }
    buf_t b = {0};
    bprintf(&b, "{\"elevated\":%s,\"users\":[", g_elevated == 1 ? "true" : "false");
    int first = 1;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strlen(e->d_name) != 8) continue;
        int hex = 1;
        for (int i = 0; i < 8; i++) hex &= isxdigit((unsigned char)e->d_name[i]) != 0;
        if (!hex) continue;
        unsigned uid = (unsigned)strtoul(e->d_name, NULL, 16);
        char name[64] = "";
        user_name((int)uid, name, sizeof name);
        bprintf(&b, "%s{\"id\":", first ? "" : ",");
        bjson(&b, e->d_name);
        bprintf(&b, ",\"uid\":%u,\"name\":", uid);
        bjson(&b, name);
        char path[700], online_id[64] = "", fname[64] = "", lname[64] = "";
        profile_path(path, sizeof path, uid, "online.json");
        char *oj = read_small(path, 65536);
        json_field(oj, "onlineId", online_id, sizeof online_id);
        json_field(oj, "firstName", fname, sizeof fname);
        json_field(oj, "lastName", lname, sizeof lname);
        free(oj);
        bputs(&b, ",\"onlineId\":");
        bjson(&b, online_id);
        bputs(&b, ",\"firstName\":");
        bjson(&b, fname);
        bputs(&b, ",\"lastName\":");
        bjson(&b, lname);
        int has_avatar = 0;
        profile_path(path, sizeof path, uid, "avatar.png");
        has_avatar |= access(path, R_OK) == 0;
        profile_path(path, sizeof path, uid, "picture.png");
        has_avatar |= access(path, R_OK) == 0;
        bprintf(&b, ",\"avatar\":%s}", has_avatar ? "true" : "false");
        first = 0;
    }
    closedir(d);
    bputs(&b, "]}");
    respond_buf(fd, &b);
    free(b.p);
}

/* ── /api/sql ────────────────────────────────────────────────────────── */

static int try_open(const char *path, int flags, sqlite3 **db, char *err, size_t cap, const char *how) {
    *db = NULL;
    int rc = sqlite3_open_v2(path, db, flags, NULL);
    if (rc == SQLITE_OK) {
        sqlite3_busy_timeout(*db, 3000);
        sqlite3_stmt *st = NULL;
        rc = sqlite3_prepare_v2(*db, "SELECT 1 FROM sqlite_master LIMIT 1", -1, &st, NULL);
        if (rc == SQLITE_OK) {
            rc = sqlite3_step(st);
            sqlite3_finalize(st);
            if (rc == SQLITE_ROW || rc == SQLITE_DONE) return 0;
        }
    }
    size_t l = strlen(err);
    snprintf(err + l, cap - l, "%s%s: %s (%d, errno %d)", l ? "; " : "", how,
             *db ? sqlite3_errmsg(*db) : "open failed", rc, *db ? sqlite3_system_errno(*db) : errno);
    if (*db) sqlite3_close(*db);
    *db = NULL;
    return -1;
}

static int copy_file(const char *src, const char *dst) {
    int in = open(src, O_RDONLY);
    if (in < 0) return -1;
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) {
        close(in);
        return -1;
    }
    char buf[65536];
    ssize_t r;
    int rc = 0;
    while ((r = read(in, buf, sizeof buf)) > 0)
        if (write(out, buf, (size_t)r) != r) {
            rc = -1;
            break;
        }
    if (r < 0) rc = -1;
    close(in);
    close(out);
    return rc;
}

/* Read-only open: directly, then as an immutable snapshot, then from a private copy of the file
 * (and its write-ahead log) in /data/prospero-wrapped. On failure `err` says what each try hit. */
static int open_ro(const char *path, const char *tag, sqlite3 **db, char *err, size_t cap) {
    err[0] = '\0';
    if (access(path, R_OK) != 0) {
        snprintf(err, cap, "cannot read %s (errno %d: %s)%s", path, errno, strerror(errno),
                 g_elevated == 1 ? "" : "; privilege elevation failed: is kstuff/kernel R/W loaded?");
        return -1;
    }
    if (try_open(path, SQLITE_OPEN_READONLY, db, err, cap, "read-only") == 0) return 0;
    char uri[700];
    snprintf(uri, sizeof uri, "file:%s?immutable=1", path);
    if (try_open(uri, SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, db, err, cap, "immutable") == 0) return 0;

    char dir[600], copy[700], src_wal[700], dst_wal[720];
    cpath(dir, sizeof dir, "/data/prospero-wrapped");
    mkdir(dir, 0755);
    snprintf(copy, sizeof copy, "%s/%s.db", dir, tag);
    snprintf(src_wal, sizeof src_wal, "%s-wal", path);
    snprintf(dst_wal, sizeof dst_wal, "%s-wal", copy);
    unlink(dst_wal);
    if (copy_file(path, copy) != 0) {
        size_t l = strlen(err);
        snprintf(err + l, cap - l, "; copy to %s failed (errno %d)", copy, errno);
        return -1;
    }
    copy_file(src_wal, dst_wal); /* may not exist */
    return try_open(copy, SQLITE_OPEN_READONLY, db, err, cap, "copy");
}

static void api_sql(int fd, const char *query, const char *body) {
    char which[16] = "", path[600];
    qparam(query, "db", which, sizeof which);
    if (!strcmp(which, "app")) cpath(path, sizeof path, APP_DB);
    else if (!strcmp(which, "sl2")) cpath(path, sizeof path, SL2_DB);
    else {
        respond_err(fd, 400, "db must be app or sl2");
        return;
    }
    sqlite3 *db;
    char err[1200];
    if (open_ro(path, which, &db, err, sizeof err) != 0) {
        respond_err(fd, 500, err);
        return;
    }
    sqlite3_stmt *st = NULL;
    const char *tail = NULL;
    if (sqlite3_prepare_v2(db, body, -1, &st, &tail) != SQLITE_OK || !st) {
        respond_err(fd, 400, sqlite3_errmsg(db));
        sqlite3_close(db);
        return;
    }
    while (tail && isspace((unsigned char)*tail)) tail++;
    if ((tail && *tail && strcmp(tail, ";")) || !sqlite3_stmt_readonly(st)) {
        respond_err(fd, 400, "one read-only statement only");
        sqlite3_finalize(st);
        sqlite3_close(db);
        return;
    }
    buf_t b = {0};
    int nc = sqlite3_column_count(st);
    bputs(&b, "{\"columns\":[");
    for (int i = 0; i < nc; i++) {
        if (i) bputs(&b, ",");
        bjson(&b, sqlite3_column_name(st, i));
    }
    bputs(&b, "],\"rows\":[");
    int rows = 0, rc;
    while (rows < MAX_ROWS && !b.bad && (rc = sqlite3_step(st)) == SQLITE_ROW) {
        bputs(&b, rows ? ",[" : "[");
        for (int i = 0; i < nc; i++) {
            if (i) bputs(&b, ",");
            switch (sqlite3_column_type(st, i)) {
            case SQLITE_INTEGER: bprintf(&b, "%lld", (long long)sqlite3_column_int64(st, i)); break;
            case SQLITE_FLOAT: {
                double v = sqlite3_column_double(st, i);
                if (v != v || v > 1e300 || v < -1e300) bputs(&b, "null");
                else bprintf(&b, "%.17g", v);
                break;
            }
            case SQLITE_TEXT: bjson(&b, (const char *)sqlite3_column_text(st, i)); break;
            case SQLITE_BLOB: bprintf(&b, "{\"blob\":%d}", sqlite3_column_bytes(st, i)); break;
            default: bputs(&b, "null");
            }
        }
        bputs(&b, "]");
        rows++;
    }
    bprintf(&b, "],\"truncated\":%s}", rows >= MAX_ROWS ? "true" : "false");
    sqlite3_finalize(st);
    sqlite3_close(db);
    respond_buf(fd, &b);
    free(b.p);
}

/* ── /api/ls and /api/file ───────────────────────────────────────────── */

static void api_ls(int fd, const char *query) {
    char p[512], full[1100];
    if (qparam(query, "path", p, sizeof p) != 0 || !path_ok(p, LS_ROOTS)) {
        respond_err(fd, 403, "path not allowed");
        return;
    }
    cpath(full, sizeof full, p);
    DIR *d = opendir(full);
    if (!d) {
        respond_err(fd, 404, "cannot open folder");
        return;
    }
    buf_t b = {0};
    bputs(&b, "{\"entries\":[");
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < 5000) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char f[1400];
        struct stat sb;
        snprintf(f, sizeof f, "%s/%s", full, e->d_name);
        if (stat(f, &sb) != 0) memset(&sb, 0, sizeof sb);
        bputs(&b, n ? ",{\"name\":" : "{\"name\":");
        bjson(&b, e->d_name);
        bprintf(&b, ",\"dir\":%s,\"size\":%lld,\"mtime\":%lld}", S_ISDIR(sb.st_mode) ? "true" : "false",
                (long long)sb.st_size, (long long)sb.st_mtime);
        n++;
    }
    closedir(d);
    bputs(&b, "]}");
    respond_buf(fd, &b);
    free(b.p);
}

static void api_file(int fd, const char *query) {
    char p[512], full[1100];
    if (qparam(query, "path", p, sizeof p) != 0 ||
        !(path_ok(p, FILE_ROOTS) || (path_ok(p, META_ROOTS) && ends_with(p, "/param.json")))) {
        respond_err(fd, 403, "path not allowed");
        return;
    }
    cpath(full, sizeof full, p);
    int in = open(full, O_RDONLY);
    struct stat sb;
    if (in < 0 || fstat(in, &sb) != 0 || !S_ISREG(sb.st_mode) || sb.st_size > MAX_FILE) {
        if (in >= 0) close(in);
        respond_err(fd, 404, "no such file");
        return;
    }
    char *data = malloc((size_t)sb.st_size + 1);
    ssize_t got = 0;
    while (data && got < sb.st_size) {
        ssize_t r = read(in, data + got, (size_t)(sb.st_size - got));
        if (r <= 0) break;
        got += r;
    }
    close(in);
    const char *ext = strrchr(p, '.');
    const char *ct = !ext ? "application/octet-stream" : !strcmp(ext, ".png") ? "image/png"
                   : !strcmp(ext, ".jpg") ? "image/jpeg" : !strcmp(ext, ".json") ? "application/json"
                   : "application/octet-stream";
    if (data) respond(fd, 200, ct, data, (size_t)got);
    else respond_err(fd, 500, "out of memory");
    free(data);
}

/* ── request loop ────────────────────────────────────────────────────── */

static void handle(int fd) {
    struct timeval tv = {10, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    char *req = malloc(MAX_REQ + 1);
    if (!req) return;
    size_t n = 0;
    char *hend = NULL;
    while (n < MAX_REQ && !hend) {
        ssize_t r = recv(fd, req + n, MAX_REQ - n, 0);
        if (r <= 0) goto out;
        n += (size_t)r;
        req[n] = '\0';
        hend = strstr(req, "\r\n\r\n");
    }
    if (!hend) goto out;

    size_t clen = 0;
    for (char *h = req; h && h < hend;) {
        if (!strncasecmp(h, "Content-Length:", 15)) clen = strtoul(h + 15, NULL, 10);
        char *nl = strstr(h, "\r\n");
        h = nl ? nl + 2 : NULL;
    }
    char *body = hend + 4;
    size_t have = n - (size_t)(body - req);
    if (clen > MAX_REQ - (size_t)(body - req)) {
        respond_err(fd, 400, "request too large");
        goto out;
    }
    while (have < clen) {
        ssize_t r = recv(fd, body + have, clen - have, 0);
        if (r <= 0) goto out;
        have += (size_t)r;
    }
    body[clen] = '\0';

    char method[8] = "", target[2048] = "";
    if (sscanf(req, "%7s %2047s", method, target) != 2) goto out;
    char *query = strchr(target, '?');
    if (query) *query++ = '\0';
    else query = "";

    if (!strcmp(method, "GET") && (!strcmp(target, "/") || !strcmp(target, "/index.html")))
        respond(fd, 200, "text/html; charset=utf-8", index_html, index_html_len);
    else if (!strcmp(target, "/data.js"))
        respond(fd, 200, "text/javascript", "/* live mode: data comes from the console */", 44);
    else if (!strcmp(target, "/api/users")) api_users(fd);
    else if (!strcmp(method, "POST") && !strcmp(target, "/api/sql")) api_sql(fd, query, body);
    else if (!strcmp(target, "/api/ls")) api_ls(fd, query);
    else if (!strcmp(target, "/api/file")) api_file(fd, query);
    else if (!strcmp(target, "/api/avatar")) api_avatar(fd, query);
    else if (!strcmp(target, "/api/quit")) {
        respond(fd, 200, "application/json", "{\"ok\":true}", 11);
        notify("Prospero Wrapped stopped");
        free(req);
        close(fd);
        exit(0);
    } else respond_err(fd, 404, "not found");
out:
    free(req);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
#ifdef HOST_BUILD
    const char *root = getenv("WRAPPED_ROOT");
    if (root) snprintf(g_root, sizeof g_root, "%s", root);
#else
    elevate();
    sceUserServiceInitialize(NULL);
#endif
    int port = PORT;
    const char *ps = getenv("WRAPPED_PORT");
    if (ps && atoi(ps) > 0) port = atoi(ps);

    int srv = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (srv < 0 || bind(srv, (struct sockaddr *)&addr, sizeof addr) != 0 || listen(srv, 32) != 0) {
        notify("Prospero Wrapped: port 8686 is busy (already running?)");
        return 1;
    }
    char msg[128];
    snprintf(msg, sizeof msg, "Prospero Wrapped %s is running\nOpen http://<PS5 IP>:%d on your phone or PC", WRAPPED_VERSION, port);
    notify(msg);

    for (;;) {
        int c = accept(srv, NULL, NULL);
        if (c < 0) {
            if (errno == EINTR) continue;
            usleep(100000);
            continue;
        }
        handle(c);
        close(c);
    }
}
