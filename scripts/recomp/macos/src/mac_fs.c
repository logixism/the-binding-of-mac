/* mac_fs.c -- the guest's CRT stdio, Win32 file, find and shell-file calls, on
 * the disk.
 *
 * TWO LAYERS. The installed game is read-only here: nothing in this file opens,
 * creates, renames or deletes anything below it. The user root takes every
 * write. The guest's game directory is the union of the two, the user root in
 * front, so a file "written into the game folder" lands in the user root and is
 * what the next read finds. A game file the guest deletes is recorded in
 * <user root>/.game-files-deleted and stops being visible.
 *
 *   C:\isaac              union: user root over the game folder
 *   C:\Users\isaac\Documents\My Games\Binding of Isaac Repentance+
 *                         the user root (saves, options.ini, log.txt)
 *   C:\temp               <user root>/temp
 *   C:\workshop           Steam's Workshop downloads, read-only: the game copies
 *                         a subscribed mod from there into its mods folder
 *
 * At every start the game deletes <save folder>/mods, where an old version kept
 * its mods (0x009c90c1 in v1.9.7.22). The save folder is the user root, and
 * <user root>/mods is where the player's mods are, so that one name does not
 * exist when it is reached through the save folder.
 *
 * Everything else a guest path can name does not exist. ".." is resolved on the
 * text of the path, and a symbolic link is followed only to a target inside the
 * same roots (for a write: inside the user root).
 *
 * Errors travel as Win32 codes; errno values are derived from them. Main thread
 * only, like all guest code. */
#include "isaac_host.h"
#include "shim_decls.h"
#include "mac_platform.h"

#include <copyfile.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <removefile.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define ERRNO_CELL_VA   (ISAAC_TEB_VA + 0x800u)
#define LASTERR_CELL_VA (ISAAC_TEB_VA + 0x34u)
#define IOB_BASE_VA     (ISAAC_TEB_VA + 0x900u)      /* host_shims_crt.c: stdin, stdout, stderr */
#define IOB_STRIDE      64u

enum {
    W_OK_ = 0, W_NOFILE = 2, W_NOPATH = 3, W_TOOMANY = 4, W_DENIED = 5, W_BADHANDLE = 6, W_NOMEM = 8,
    W_NOMOREFILES = 18, W_SHARING = 32, W_LOCKED = 33, W_EXISTS = 80, W_BADPARAM = 87, W_FULL = 112,
    W_BADNAME = 123, W_NOTEMPTY = 145, W_NOTLOCKED = 158, W_ALREADY = 183, W_NAMELONG = 206, W_IO = 1117
};

static void set_err(uint32_t e) { isaac_w32(LASTERR_CELL_VA, e); }
static void set_errno(uint32_t e) { isaac_w32(ERRNO_CELL_VA, e); }

static uint32_t win_from_errno(int e) {
    switch (e) {
    case 0: return W_OK_;
    case ENOENT: return W_NOFILE;
    case ENOTDIR: return W_NOPATH;
    case EACCES: case EPERM: case EROFS: case EISDIR: case ELOOP: return W_DENIED;
    case EEXIST: return W_ALREADY;
    case ENOTEMPTY: return W_NOTEMPTY;
    case ENOSPC: case EDQUOT: return W_FULL;
    case EMFILE: case ENFILE: return W_TOOMANY;
    case ENAMETOOLONG: return W_NAMELONG;
    case ENOMEM: return W_NOMEM;
    case EINVAL: return W_BADPARAM;
    default: return W_IO;
    }
}
/* the CRT's own table (_dosmaperr), for the codes above */
static uint32_t crt_errno(uint32_t w) {
    switch (w) {
    case W_OK_: return 0;
    case W_NOFILE: case W_NOPATH: case W_NAMELONG: return 2;     /* ENOENT */
    case W_TOOMANY: return 24;                                   /* EMFILE */
    case W_DENIED: case W_SHARING: case W_LOCKED: return 13;     /* EACCES */
    case W_NOMEM: return 12;
    case W_EXISTS: case W_ALREADY: return 17;                    /* EEXIST */
    case W_FULL: return 28;                                      /* ENOSPC */
    case W_NOTEMPTY: return 41;                                  /* ENOTEMPTY, MSVC's number */
    case W_IO: return 5;
    default: return 22;                                          /* EINVAL */
    }
}

static int fs_trace(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("ISAAC_FS_TRACE"); v = e && *e && *e != '0'; }
    return v;
}

/* ------------------------------------------------------------- roots ---- */

typedef struct { char path[PATH_MAX]; size_t len; int ok, case_sensitive; } root_t;
static root_t g_user, g_game, g_shop;

static char **g_gone;                       /* deleted game files, lowercase, relative */
static unsigned g_gone_n, g_gone_cap;
#define GONE_FILE ".game-files-deleted"

static int root_set(root_t *r, const char *path) {
    if (!realpath(path, r->path)) return 0;
    r->len = strlen(r->path);
    r->case_sensitive = pathconf(r->path, _PC_CASE_SENSITIVE) == 1;
    r->ok = 1;
    return 1;
}
static int inside(const root_t *r, const char *path) {
    return r->ok && !strncmp(path, r->path, r->len) && (path[r->len] == '/' || !path[r->len]);
}
static int make_dirs(char *p) {
    for (char *s = p + 1; *s; ++s)
        if (*s == '/') { *s = 0; int bad = mkdir(p, 0755) != 0 && errno != EEXIST; *s = '/'; if (bad) return 0; }
    return mkdir(p, 0755) == 0 || errno == EEXIST;
}
static void lower(char *s) { for (; *s; ++s) *s = (char)tolower((unsigned char)*s); }

static int gone_add(const char *rel) {
    if (g_gone_n == g_gone_cap) {
        unsigned c = g_gone_cap ? g_gone_cap * 2u : 16u;
        char **p = realloc(g_gone, c * sizeof *p);
        if (!p) return 0;
        g_gone = p; g_gone_cap = c;
    }
    char *s = strdup(rel);
    if (!s) return 0;
    lower(s);
    g_gone[g_gone_n++] = s;
    return 1;
}
static void gone_load(void) {
    char p[PATH_MAX + 32], line[PATH_MAX];
    snprintf(p, sizeof p, "%s/" GONE_FILE, g_user.path);
    FILE *f = fopen(p, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (*line) gone_add(line);
    }
    fclose(f);
}
/* 1 if the game file `rel`, or a directory above it, was deleted by the guest */
static int gone(const char *rel) {
    for (unsigned i = 0; i < g_gone_n; ++i) {
        size_t n = strlen(g_gone[i]);
        if (!strncasecmp(rel, g_gone[i], n) && (!rel[n] || rel[n] == '/')) return 1;
    }
    return 0;
}
static uint32_t gone_record(const char *rel) {
    if (gone(rel)) return 0;
    if (!gone_add(rel)) return W_NOMEM;
    char p[PATH_MAX + 32], t[PATH_MAX + 40];
    snprintf(p, sizeof p, "%s/" GONE_FILE, g_user.path);
    snprintf(t, sizeof t, "%s.tmp", p);
    FILE *f = fopen(t, "w");
    int ok = f != NULL;
    for (unsigned i = 0; ok && i < g_gone_n; ++i) ok = fprintf(f, "%s\n", g_gone[i]) > 0;
    if (f && fclose(f)) ok = 0;
    if (ok && rename(t, p) == 0) return 0;
    uint32_t e = win_from_errno(errno);
    free(g_gone[--g_gone_n]);
    unlink(t);
    return e;
}

static void fs_init(void) {
    static int done;
    if (done) return;
    done = 1;
    const char *home = getenv("HOME"), *e;
    char p[PATH_MAX];
    if (!home) home = "";
    if ((e = getenv("ISAAC_GAME_DIR")) && *e) snprintf(p, sizeof p, "%s", e);
    else snprintf(p, sizeof p, "%s/Library/Application Support/Steam/steamapps/common/The Binding of Isaac Rebirth", home);
    if (!root_set(&g_game, p)) isaac_log("[isaac][fs] NO GAME FOLDER at %s: %s", p, strerror(errno));

    if ((e = getenv("ISAAC_SAVE_DIR")) && *e) snprintf(p, sizeof p, "%s", e);
    else snprintf(p, sizeof p, "%s/Library/Application Support/Binding of Isaac Repentance+", home);
    /* A user root in the game folder would make every save a write there.
     * Looked at before the directory is made: its nearest existing parent. */
    char near[PATH_MAX], real[PATH_MAX];
    snprintf(near, sizeof near, "%s", p);
    while (!realpath(near, real)) {
        char *s = strrchr(near, '/');
        if (!s) { snprintf(near, sizeof near, "."); continue; }
        if (s == near) s[1] = 0; else *s = 0;
    }
    if (inside(&g_game, real))
        isaac_log("[isaac][fs] the save folder %s is inside the game folder: NOTHING WILL BE SAVED", p);
    else if (!make_dirs(p) || !root_set(&g_user, p))
        isaac_log("[isaac][fs] cannot make the save folder %s (%s): NOTHING WILL BE SAVED", p, strerror(errno));
    else {
        if (inside(&g_user, g_game.path)) {
            isaac_log("[isaac][fs] the save folder %s contains the game folder: NOTHING WILL BE SAVED", p);
            g_user.ok = 0;
        } else {
            gone_load();
            snprintf(p, sizeof p, "%s/mods", g_user.path);
            mkdir(p, 0755);
        }
    }
    /* a GUI process starts with 256 descriptors */
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur < 2048) {
        rl.rlim_cur = rl.rlim_max < 2048 ? rl.rlim_max : 2048;
        setrlimit(RLIMIT_NOFILE, &rl);
    }
    atexit(isaac_fs_flush_all);
    isaac_log("[isaac][fs] game folder %s (read-only); saves and mods in %s",
              g_game.ok ? g_game.path : "(none)", g_user.ok ? g_user.path : "(none)");
}
/* Steam makes this folder with the first download, maybe while the game runs */
static root_t *shop_root(void) {
    if (!g_shop.ok) {
        char p[PATH_MAX + 64];
        const char *e = getenv("ISAAC_WORKSHOP_DIR");
        if (e && *e) snprintf(p, sizeof p, "%s", e);
        else snprintf(p, sizeof p, "%s/../../workshop/content/250900", g_game.path);
        root_set(&g_shop, p);
    }
    return &g_shop;
}

/* ------------------------------------------------- guest path -> place ---- */

typedef enum { AT_NOWHERE, AT_ABOVE, AT_SAVE, AT_GAME, AT_SHOP } where_t;
typedef struct { where_t at; uint32_t err; char rel[PATH_MAX]; } place;   /* rel: below its root, "" = the root */

static const struct { const char *guest; where_t at; const char *sub; } g_mounts[] = {
    { "c:/isaac", AT_GAME, "" },
    { "c:/users/isaac/documents/my games/binding of isaac repentance+", AT_SAVE, "" },
    { "c:/temp", AT_SAVE, "temp" },
    { "c:/workshop", AT_SHOP, "" },
};

/* Drive, separators, ".", ".." and trailing dots as Windows reads them, then
 * the mount. The guest's own spelling is kept; matching ignores case. */
static void locate(const char *p, place *o) {
    char c[PATH_MAX];
    size_t n = 0;
    fs_init();
    o->at = AT_NOWHERE; o->err = W_NOPATH; o->rel[0] = 0;
    if (!strncmp(p, "\\\\?\\", 4)) p += 4;
    if (!*p) return;
    if ((p[0] == '/' || p[0] == '\\') && (p[1] == '/' || p[1] == '\\')) return;       /* \\server\share */
    if (isalpha((unsigned char)p[0]) && p[1] == ':') {
        c[0] = (char)tolower((unsigned char)p[0]); c[1] = ':'; n = 2;
        p += 2;
        if (*p != '/' && *p != '\\' && c[0] == 'c') { memcpy(c + n, "/isaac", 6); n += 6; }
    } else {
        memcpy(c, "c:", 2); n = 2;
        if (*p != '/' && *p != '\\') { memcpy(c + n, "/isaac", 6); n += 6; }
    }
    while (*p) {
        while (*p == '/' || *p == '\\') ++p;
        const char *s = p;
        while (*p && *p != '/' && *p != '\\') {
            unsigned char ch = (unsigned char)*p++;
            if (ch < 32 || strchr("<>:\"|?*", ch)) { o->err = W_BADNAME; return; }
        }
        size_t k = (size_t)(p - s);
        if (!k || (k == 1 && s[0] == '.')) continue;
        if (k == 2 && s[0] == '.' && s[1] == '.') {
            while (n > 2 && c[--n] != '/') {}
            continue;
        }
        while (k && (s[k - 1] == '.' || s[k - 1] == ' ')) --k;
        if (!k) continue;
        if (n + k + 2 >= sizeof c - 64) { o->err = W_NAMELONG; return; }
        c[n++] = '/';
        memcpy(c + n, s, k); n += k;
    }
    c[n] = 0;
    for (unsigned i = 0; i < sizeof g_mounts / sizeof g_mounts[0]; ++i) {
        const char *g = g_mounts[i].guest;
        size_t gl = strlen(g);
        if (n < gl && !strncasecmp(g, c, n) && g[n] == '/') { o->at = AT_ABOVE; continue; }
        if (strncasecmp(c, g, gl) || (c[gl] && c[gl] != '/')) continue;
        const char *rest = c[gl] ? c + gl + 1 : "";
        o->at = g_mounts[i].at;
        if (*g_mounts[i].sub) snprintf(o->rel, sizeof o->rel, "%s%s%s", g_mounts[i].sub, *rest ? "/" : "", rest);
        else snprintf(o->rel, sizeof o->rel, "%s", rest);
        /* the old mods folder the game empties at every start: see the top */
        if (g_mounts[i].at == AT_SAVE && !*g_mounts[i].sub && !strncasecmp(rest, "mods", 4) &&
            (!rest[4] || rest[4] == '/')) o->at = AT_NOWHERE;
        break;
    }
    if (o->at != AT_NOWHERE) o->err = 0;
}
/* a guest string argument; 0 with *o an error place if it is unusable */
static int locate_arg(uint32_t va, const char *what, char *text, size_t cap, place *o) {
    if (!isaac_guest_cstr(va, text, cap, what) || strlen(text) + 1 >= cap) {
        o->at = AT_NOWHERE; o->err = va ? W_NAMELONG : W_BADPARAM; o->rel[0] = 0;
        text[0] = 0;
        return 0;
    }
    locate(text, o);
    return o->at != AT_NOWHERE;
}

/* ------------------------------------------------- place -> host file ---- */

/* The host path of root/rel as it is spelled on disk, and its stat. Where the
 * volume tells case apart, each missing name is looked for in its directory.
 * Returns 0 or an errno; on ENOENT `out` is where the file would be made. */
static int disk_find(const root_t *r, const char *rel, char *out, struct stat *st) {
    if (!r->ok) return ENOENT;
    if (snprintf(out, PATH_MAX, "%s%s%s", r->path, *rel ? "/" : "", rel) >= PATH_MAX) return ENAMETOOLONG;
    if (fstatat(AT_FDCWD, out, st, AT_SYMLINK_NOFOLLOW_ANY) == 0) return 0;
    if (errno == ENOENT && r->case_sensitive) {
        size_t n = r->len;
        const char *s = rel;
        int missing = 0;
        while (*s) {
            size_t k = strcspn(s, "/");
            out[n] = '/'; memcpy(out + n + 1, s, k); out[n + 1 + k] = 0;
            struct stat t;
            if (!missing && lstat(out, &t) != 0) {
                missing = 1;
                out[n] = 0;
                DIR *d = opendir(out);
                struct dirent *e;
                out[n] = '/';
                while (d && (e = readdir(d)))
                    if (strlen(e->d_name) == k && !strncasecmp(e->d_name, s, k)) {
                        memcpy(out + n + 1, e->d_name, k); missing = 0; break;
                    }
                if (d) closedir(d);
            }
            n += 1 + k;
            s += k;
            if (*s) ++s;
        }
        if (missing) return ENOENT;
        if (fstatat(AT_FDCWD, out, st, AT_SYMLINK_NOFOLLOW_ANY) == 0) return 0;
    }
    if (errno != ELOOP) return errno;
    char real[PATH_MAX];
    if (!realpath(out, real)) return errno;
    if (!inside(&g_user, real) && !inside(&g_game, real) && !inside(&g_shop, real)) {
        isaac_log("[isaac][fs] %s is a link to %s, outside the game's folders: refused", out, real);
        return EACCES;
    }
    strcpy(out, real);
    return fstatat(AT_FDCWD, out, st, AT_SYMLINK_NOFOLLOW_ANY) == 0 ? 0 : errno;
}

typedef struct { int up, lo; struct stat us, ls; char upath[PATH_MAX], lpath[PATH_MAX]; } found;

/* Both layers' answers for a place. An upper file hides whatever the game has
 * under that name; an upper directory merges with a game directory only. */
static uint32_t find_place(const place *p, found *f) {
    f->up = f->lo = 0;
    f->upath[0] = f->lpath[0] = 0;
    if (p->at == AT_NOWHERE) return p->err;
    if (p->at == AT_ABOVE) return 0;
    int e1 = ENOENT, e2 = ENOENT;
    if (p->at != AT_SHOP) f->up = !(e1 = disk_find(&g_user, p->rel, f->upath, &f->us));
    if (p->at == AT_SHOP) f->lo = !(e2 = disk_find(shop_root(), p->rel, f->lpath, &f->ls));
    else if (p->at == AT_GAME && !gone(p->rel)) f->lo = !(e2 = disk_find(&g_game, p->rel, f->lpath, &f->ls));
    if (f->up && f->lo && !(S_ISDIR(f->us.st_mode) && S_ISDIR(f->ls.st_mode))) f->lo = 0;
    if (f->up || f->lo) return 0;
    return win_from_errno(e1 != ENOENT ? e1 : e2);
}
static const struct stat *found_stat(const found *f) { return f->up ? &f->us : f->lo ? &f->ls : NULL; }
static int found_dir(const place *p, const found *f) {
    const struct stat *s = found_stat(f);
    return p->at == AT_ABOVE || (s && S_ISDIR(s->st_mode));
}
static void parent_of(const place *p, place *o) {
    *o = *p;
    char *s = strrchr(o->rel, '/');
    if (s) *s = 0; else o->rel[0] = 0;
}

/* Where a write to `p` goes: its path in the user root, below directories that
 * exist there (made now where only the game has them). */
static uint32_t upper_path(const place *p, char *out) {
    struct stat st;
    if (p->at == AT_NOWHERE) return p->err;
    if (p->at == AT_ABOVE || p->at == AT_SHOP || !*p->rel) return W_DENIED;
    if (!g_user.ok) return W_DENIED;
    place dir;
    found f;
    parent_of(p, &dir);
    /* the temp folder has no guest call that would make it */
    if (p->at == AT_SAVE && !strcasecmp(dir.rel, "temp")) {
        snprintf(out, PATH_MAX, "%s/temp", g_user.path);
        mkdir(out, 0755);
    }
    uint32_t e = find_place(&dir, &f);
    if (e) return e == W_NOFILE ? W_NOPATH : e;
    if (!found_dir(&dir, &f)) return W_NOPATH;
    if (!f.up) {
        /* mirror the game's directories, top down, in the game's spelling */
        char rel[PATH_MAX], host[PATH_MAX];
        const char *lrel = inside(&g_game, f.lpath) ? f.lpath + g_game.len + 1 : dir.rel;
        snprintf(rel, sizeof rel, "%s", lrel);
        for (char *s = rel;; ++s) {
            if (*s && *s != '/') continue;
            char keep = *s;
            *s = 0;
            int de = disk_find(&g_user, rel, host, &st);
            if (de == ENOENT ? mkdir(host, 0755) != 0 : de || !S_ISDIR(st.st_mode)) return de == ENOENT ? win_from_errno(errno) : W_DENIED;
            *s = keep;
            if (!keep) break;
        }
        strcpy(f.upath, host);
    }
    if (!inside(&g_user, f.upath)) return W_DENIED;          /* a link that leaves the user root */
    int de = disk_find(&g_user, p->rel, out, &st);
    if (de && de != ENOENT) return win_from_errno(de);
    return inside(&g_user, out) ? 0 : W_DENIED;
}

/* src -> dst through a temporary beside dst, so dst is whole or untouched */
static uint32_t copy_file(const char *src, const char *dst) {
    char tmp[PATH_MAX + 16];
    snprintf(tmp, sizeof tmp, "%s.isaac-tmp", dst);
    unlink(tmp);
    if (copyfile(src, tmp, NULL, COPYFILE_CLONE) != 0 || chmod(tmp, 0644) != 0 || rename(tmp, dst) != 0) {
        uint32_t e = win_from_errno(errno);
        isaac_log("[isaac][fs] copying %s to %s: %s", src, dst, strerror(errno));
        unlink(tmp);
        return e;
    }
    return 0;
}

/* ---------------------------------------------------------- open files ---- */

#define OF_MAX    512u
#define OF_TOKEN  0x100u                                   /* _fileno values */
#define HFILE_VA  (ISAAC_HANDLE_BASE + 0x30000u)           /* HANDLEs, stride 16 */
#define HFIND_VA  (ISAAC_HANDLE_BASE + 0x38000u)
#define RBUF      65536u
#define WBUF      16384u
#define A_READ    1u                                       /* access and share bits, FILE_SHARE_* order */
#define A_WRITE   2u
#define A_DELETE  4u

typedef struct {
    uint8_t used, handle, access, share, app, text, eof, err, locked;
    uint8_t push_len;                /* raw bytes the pushed-back character stands for */
    uint8_t last_len;                /* raw bytes of the character read last */
    int     push;                    /* -1, or one byte */
    int     fd;
    uint32_t fp;
    dev_t   dev;
    ino_t   ino;
    int64_t pos;                     /* where the guest is, in raw file bytes */
    int64_t roff, woff;
    uint32_t rlen, wlen;
    uint8_t *rbuf, *wbuf;
} ofile;
static ofile g_of[OF_MAX];

static ofile *of_new(void) {
    for (unsigned i = 0; i < OF_MAX; ++i)
        if (!g_of[i].used) {
            g_of[i] = (ofile){ .used = 1, .push = -1, .fd = -1 };
            return &g_of[i];
        }
    return NULL;
}
static uint32_t of_idx(const ofile *o) { return (uint32_t)(o - g_of); }
static ofile *of_fp(uint32_t fp) {
    if (!fp || (fp & 3u) || !isaac_is_guest_range(fp, 0x14u)) return NULL;
    uint32_t i = isaac_r32(fp + 0x10u) - OF_TOKEN;
    return i < OF_MAX && g_of[i].used && g_of[i].fp == fp ? &g_of[i] : NULL;
}
static ofile *of_handle(uint32_t h) {
    uint32_t i = (h - HFILE_VA) / 16u;
    return h >= HFILE_VA && !(h & 15u) && i < OF_MAX && g_of[i].used ? &g_of[i] : NULL;
}
static int std_index(uint32_t fp) {
    uint32_t d = fp - IOB_BASE_VA;
    return d < 3u * IOB_STRIDE && !(d % IOB_STRIDE) ? (int)(d / IOB_STRIDE) : -1;
}

/* Windows' sharing rule, both ways, against every handle on the same file */
static int sharing_conflict(const struct stat *st, unsigned access, unsigned share) {
    for (unsigned i = 0; i < OF_MAX; ++i)
        if (g_of[i].used && g_of[i].ino == st->st_ino && g_of[i].dev == st->st_dev &&
            ((access & ~g_of[i].share) || (g_of[i].access & ~share))) return 1;
    return 0;
}

typedef struct { uint8_t access, share, create, excl, trunc, append; } how_t;

/* The one place files are opened. *existed: the file was there before. */
static uint32_t open_place(const place *p, how_t how, ofile *o, int *existed) {
    found f;
    char path[PATH_MAX];
    uint32_t e = find_place(p, &f);
    if (e && !(e == W_NOFILE && how.create)) return e;
    *existed = !e;
    if (!e && found_dir(p, &f)) return W_DENIED;
    if (!e && how.excl) return W_EXISTS;
    const int writes = how.access & A_WRITE;
    if (!e && sharing_conflict(found_stat(&f), how.access, how.share)) return W_SHARING;
    if (!writes && !e) snprintf(path, sizeof path, "%s", f.up ? f.upath : f.lpath);
    else {
        if ((e = upper_path(p, path))) return e;
        if (!f.up && f.lo && !how.trunc && (e = copy_file(f.lpath, path))) return e;
    }
    int flags = O_CLOEXEC | O_NOFOLLOW_ANY | (writes ? (how.access & A_READ ? O_RDWR : O_WRONLY) : O_RDONLY);
    if (how.create && !*existed) flags |= O_CREAT;
    if (f.lo && !f.up && writes && how.trunc) flags |= O_CREAT;         /* replaces a game file */
    if (how.trunc) flags |= O_TRUNC;
    if (how.append) flags |= O_APPEND;
    int fd = open(path, flags, 0644);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) {
        e = win_from_errno(errno);
        if (fd >= 0) close(fd);
        return e;
    }
    o->fd = fd; o->dev = st.st_dev; o->ino = st.st_ino;
    o->access = how.access; o->share = how.share; o->app = how.append;
    return 0;
}

static int of_flush(ofile *o) {
    uint32_t done = 0;
    while (done < o->wlen) {
        ssize_t n = o->app ? write(o->fd, o->wbuf + done, o->wlen - done)
                           : pwrite(o->fd, o->wbuf + done, o->wlen - done, o->woff + done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            uint32_t e = win_from_errno(n ? errno : ENOSPC);
            isaac_log("[isaac][fs] WRITE FAILED: %u bytes lost (%s)", o->wlen - done, strerror(errno));
            set_err(e); set_errno(crt_errno(e));
            o->err = 1; o->wlen = 0;
            return 0;
        }
        done += (uint32_t)n;
    }
    o->wlen = 0;
    return 1;
}
void isaac_fs_flush_all(void) {
    for (unsigned i = 0; i < OF_MAX; ++i)
        if (g_of[i].used && g_of[i].wlen) of_flush(&g_of[i]);
}
static int of_close(ofile *o) {
    int ok = of_flush(o);
    if (o->fd >= 0 && close(o->fd) != 0) ok = 0;
    free(o->rbuf); free(o->wbuf);
    o->used = 0;
    return ok;
}

/* n bytes at o->pos; short at the end of the file or on an error (o->err) */
static uint32_t of_pread(ofile *o, void *dst, uint32_t n, int64_t at) {
    uint32_t done = 0;
    while (done < n) {
        uint32_t k = n - done < (1u << 30) ? n - done : 1u << 30;
        ssize_t r = pread(o->fd, (uint8_t *)dst + done, k, at + done);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) {
            isaac_log("[isaac][fs] READ FAILED at %lld: %s", (long long)(at + done), strerror(errno));
            uint32_t e = win_from_errno(errno);
            set_err(e); set_errno(crt_errno(e));
            o->err = 1;
        }
        if (r <= 0) break;
        done += (uint32_t)r;
    }
    return done;
}
/* the buffer holds o->pos afterwards; the bytes from there, 0 at the end */
static uint32_t of_fill(ofile *o) {
    if (o->pos >= o->roff && o->pos < o->roff + o->rlen) return (uint32_t)(o->roff + o->rlen - o->pos);
    if (!o->rbuf && !(o->rbuf = malloc(RBUF))) { o->err = 1; return 0; }
    o->roff = o->pos;
    o->rlen = of_pread(o, o->rbuf, RBUF, o->pos);
    return o->rlen;
}
static int of_begin_read(ofile *o) {
    if (!(o->access & A_READ)) { o->err = 1; set_errno(9u); return 0; }
    return !o->wlen || of_flush(o);
}
static int of_getc(ofile *o) {
    if (o->push >= 0) {
        int c = o->push;
        o->push = -1; o->pos += o->push_len; o->last_len = o->push_len;
        return c;
    }
    if (!of_fill(o)) { o->eof = !o->err; return -1; }
    int c = o->rbuf[o->pos - o->roff];
    o->last_len = 1;
    if (o->text) {
        if (c == 0x1a) { o->eof = 1; return -1; }                /* Ctrl-Z ends a text file */
        if (c == '\r') {
            const int64_t at = o->pos++;
            int lf = of_fill(o) && o->rbuf[o->pos - o->roff] == '\n';
            o->pos = at;
            if (lf) { c = '\n'; o->last_len = 2; }
        }
    }
    o->pos += o->last_len;
    return c;
}
static uint32_t of_read(ofile *o, uint8_t *dst, uint32_t want) {
    uint32_t got = 0;
    if (o->text) {
        for (int c; got < want && (c = of_getc(o)) >= 0;) dst[got++] = (uint8_t)c;
        return got;
    }
    if (want && o->push >= 0) dst[got++] = (uint8_t)of_getc(o);
    while (got < want) {
        uint32_t left = want - got, have;
        if (left >= RBUF && !(o->pos >= o->roff && o->pos < o->roff + o->rlen)) {
            have = of_pread(o, dst + got, left, o->pos);         /* straight into the guest */
            o->pos += have; got += have;
            break;
        }
        if (!(have = of_fill(o))) break;
        if (have > left) have = left;
        memcpy(dst + got, o->rbuf + (o->pos - o->roff), have);
        o->pos += have; got += have;
    }
    if (got) o->last_len = 1;
    if (got < want && !o->err) o->eof = 1;
    return got;
}

static int of_raw_write(ofile *o, const uint8_t *src, uint32_t n) {
    if (o->wlen && !o->app && o->pos != o->woff + o->wlen && !of_flush(o)) return 0;
    if (!o->wbuf && !(o->wbuf = malloc(WBUF))) { o->err = 1; return 0; }
    if (!o->wlen) {
        if (o->app) { struct stat st; o->pos = fstat(o->fd, &st) == 0 ? st.st_size : 0; }
        o->woff = o->pos;
    }
    while (n) {
        uint32_t k = WBUF - o->wlen < n ? WBUF - o->wlen : n;
        memcpy(o->wbuf + o->wlen, src, k);
        o->wlen += k; o->pos += k; src += k; n -= k;
        if (o->wlen == WBUF) {
            if (!of_flush(o)) return 0;
            o->woff = o->pos;
        }
    }
    return 1;
}
static int of_write(ofile *o, const uint8_t *src, uint32_t n) {
    if (!(o->access & A_WRITE)) { o->err = 1; set_errno(9u); return 0; }
    o->push = -1; o->rlen = 0;
    if (!o->text) return of_raw_write(o, src, n);
    while (n) {
        const uint8_t *nl = memchr(src, '\n', n);
        uint32_t k = nl ? (uint32_t)(nl - src) : n;
        if (k && !of_raw_write(o, src, k)) return 0;
        if (!nl) break;
        if (!of_raw_write(o, (const uint8_t *)"\r\n", 2u)) return 0;
        src += k + 1u; n -= k + 1u;
    }
    return 1;
}

/* ------------------------------------------------------------- stdio ---- */

static uint32_t crt_fail(uint32_t win) {
    set_err(win); set_errno(crt_errno(win));
    return 0;
}

/* fopen/freopen into a slot; 0 or a Win32 code (the slot is then untouched) */
static uint32_t fopen_place(const place *p, const char *mode, ofile *o) {
    how_t h = { .share = A_READ | A_WRITE };
    while (*mode == ' ') ++mode;
    const char kind = *mode;
    if (kind != 'r' && kind != 'w' && kind != 'a') return W_BADPARAM;
    const int update = strchr(mode, '+') != NULL;
    h.access = (uint8_t)(kind == 'r' ? A_READ | (update ? A_WRITE : 0) : A_WRITE | (update ? A_READ : 0));
    h.create = kind != 'r';
    h.trunc = kind == 'w';
    h.append = kind == 'a';
    h.excl = kind == 'w' && strchr(mode, 'x') != NULL;
    int existed;
    uint32_t e = open_place(p, h, o, &existed);
    if (!e) o->text = strchr(mode, 'b') == NULL;                 /* the exe leaves _fmode at text */
    return e;
}
static uint32_t iobuf_new(ofile *o) {
    uint32_t fp = isaac_guest_alloc(0x20u);
    if (!fp) return 0;
    memset(isaac_g(fp), 0, 0x20u);
    isaac_w32(fp + 0x10u, of_idx(o) + OF_TOKEN);
    return o->fp = fp;
}

void imp_api_ms_win_crt_stdio__fopen(CpuState *restrict cpu) {
    char text[1024], mode[32];
    place p;
    cpu->EAX = 0;
    int have = locate_arg(isaac_arg(cpu, 0), "fopen", text, sizeof text, &p);
    if (!isaac_guest_cstr(isaac_arg(cpu, 1), mode, sizeof mode, "fopen mode")) { crt_fail(W_BADPARAM); return; }
    uint32_t e = have ? 0 : p.err;
    ofile *o = e ? NULL : of_new();
    if (!e && !o) e = W_TOOMANY;
    if (!e && (e = fopen_place(&p, mode, o))) o->used = 0;
    if (!e && !iobuf_new(o)) { of_close(o); e = W_NOMEM; }
    if (fs_trace()) isaac_log("[isaac][fs] fopen('%s', \"%s\") -> %s (%u)", text, mode, e ? "FAIL" : "ok", e);
    if (e) crt_fail(e); else cpu->EAX = o->fp;
}

void imp_api_ms_win_crt_stdio__freopen(CpuState *restrict cpu) {
    char text[1024], mode[32];
    place p;
    uint32_t fp = isaac_arg(cpu, 2);
    ofile *o = of_fp(fp);
    cpu->EAX = 0;
    if (!o) {
        isaac_log("[isaac][fs] freopen of a standard stream (0x%08x): not supported", fp);
        crt_fail(W_BADPARAM);
        return;
    }
    int have = locate_arg(isaac_arg(cpu, 0), "freopen", text, sizeof text, &p);
    uint32_t e = have ? 0 : p.err;
    if (!isaac_guest_cstr(isaac_arg(cpu, 1), mode, sizeof mode, "freopen mode")) e = W_BADPARAM;
    of_close(o);
    *o = (ofile){ .used = 1, .push = -1, .fd = -1, .fp = fp };
    if (!e) e = fopen_place(&p, mode, o);
    if (e) {                                                     /* the stream is closed either way */
        o->used = 0;
        isaac_guest_free(fp);
        crt_fail(e);
        return;
    }
    cpu->EAX = fp;
}

void imp_api_ms_win_crt_stdio__fclose(CpuState *restrict cpu) {
    uint32_t fp = isaac_arg(cpu, 0);
    ofile *o = of_fp(fp);
    cpu->EAX = o || std_index(fp) >= 0 ? 0 : UINT32_MAX;
    if (!o) return;
    if (!of_close(o)) cpu->EAX = UINT32_MAX;
    isaac_guest_free(fp);
}

void imp_api_ms_win_crt_stdio__fflush(CpuState *restrict cpu) {
    uint32_t fp = isaac_arg(cpu, 0);
    ofile *o = of_fp(fp);
    cpu->EAX = 0;
    if (!fp) isaac_fs_flush_all();
    else if (o && !of_flush(o)) cpu->EAX = UINT32_MAX;
}

void imp_api_ms_win_crt_stdio__fread(CpuState *restrict cpu) {
    uint32_t dst = isaac_arg(cpu, 0), size = isaac_arg(cpu, 1), count = isaac_arg(cpu, 2);
    ofile *o = of_fp(isaac_arg(cpu, 3));
    uint64_t want = (uint64_t)size * count;
    cpu->EAX = 0;
    if (!want || !o) return;
    if (want > UINT32_MAX || !dst || !isaac_is_guest_range(dst, (uint32_t)want)) {
        isaac_log("[isaac][fs] fread of %llu bytes to 0x%08x: outside guest memory", (unsigned long long)want, dst);
        set_errno(22u);
        return;
    }
    if (of_begin_read(o)) cpu->EAX = of_read(o, isaac_g(dst), (uint32_t)want) / size;
}

uint32_t isaac_fs_put(uint32_t fp, const void *bytes, uint32_t n) {
    ofile *o = of_fp(fp);
    if (o) return of_write(o, bytes, n) ? n : 0;
    if (std_index(fp) < 1) return 0;
    return (uint32_t)fwrite(bytes, 1, n, stderr);
}
void imp_api_ms_win_crt_stdio__fwrite(CpuState *restrict cpu) {
    uint32_t src = isaac_arg(cpu, 0), size = isaac_arg(cpu, 1), count = isaac_arg(cpu, 2);
    uint64_t want = (uint64_t)size * count;
    cpu->EAX = 0;
    if (!want) return;
    if (want > UINT32_MAX || !src || !isaac_is_guest_range(src, (uint32_t)want)) {
        isaac_log("[isaac][fs] fwrite of %llu bytes from 0x%08x: outside guest memory", (unsigned long long)want, src);
        set_errno(22u);
        return;
    }
    cpu->EAX = isaac_fs_put(isaac_arg(cpu, 3), isaac_g(src), (uint32_t)want) / size;
}

int isaac_fs_write_text(uint32_t stream, const char *text, uint32_t n) {
    ofile *o = of_fp(stream);
    if (!o) return -2;
    return !n || of_write(o, (const uint8_t *)text, n) ? (int)n : -1;
}

void imp_api_ms_win_crt_stdio__fgetc(CpuState *restrict cpu) {
    ofile *o = of_fp(isaac_arg(cpu, 0));
    cpu->EAX = o && of_begin_read(o) ? (uint32_t)of_getc(o) : UINT32_MAX;
}
void imp_api_ms_win_crt_stdio__getc(CpuState *restrict cpu) { imp_api_ms_win_crt_stdio__fgetc(cpu); }

void imp_api_ms_win_crt_stdio__fgets(CpuState *restrict cpu) {
    uint32_t buf = isaac_arg(cpu, 0), n = isaac_arg(cpu, 1), k = 0;
    ofile *o = of_fp(isaac_arg(cpu, 2));
    cpu->EAX = 0;
    if (!o || !buf || (int32_t)n <= 0 || !isaac_is_guest_range(buf, n) || !of_begin_read(o)) return;
    uint8_t *d = isaac_g(buf);
    while (k + 1 < n) {
        int c = of_getc(o);
        if (c < 0) break;
        d[k++] = (uint8_t)c;
        if (c == '\n') break;
    }
    if (!k && n > 1) return;
    d[k] = 0;
    cpu->EAX = buf;
}

void imp_api_ms_win_crt_stdio__fputc(CpuState *restrict cpu) {
    uint8_t c = (uint8_t)isaac_arg(cpu, 0);
    cpu->EAX = isaac_fs_put(isaac_arg(cpu, 1), &c, 1u) ? c : UINT32_MAX;
}

void imp_api_ms_win_crt_stdio__ungetc(CpuState *restrict cpu) {
    uint32_t c = isaac_arg(cpu, 0);
    ofile *o = of_fp(isaac_arg(cpu, 1));
    cpu->EAX = UINT32_MAX;
    if (c == UINT32_MAX || !o || !(o->access & A_READ) || o->push >= 0 || !of_begin_read(o)) return;
    uint8_t back = o->last_len ? o->last_len : 1;
    o->push_len = o->pos >= back ? back : (uint8_t)o->pos;
    o->pos -= o->push_len;
    o->push = (uint8_t)c;
    o->eof = 0;
    cpu->EAX = (uint8_t)c;
}

static uint32_t of_seek(ofile *o, int64_t off, uint32_t whence) {
    struct stat st;
    if (!o || whence > 2u || (o->wlen && !of_flush(o))) { set_errno(22u); return UINT32_MAX; }
    int64_t base = whence == 1u ? o->pos : 0, to;
    if (whence == 2u) {
        if (fstat(o->fd, &st) != 0) return UINT32_MAX;
        base = st.st_size;
    }
    if (__builtin_add_overflow(base, off, &to) || to < 0) { set_errno(22u); return UINT32_MAX; }
    o->pos = to;
    o->push = -1; o->eof = 0; o->last_len = 1;
    return 0;
}
void imp_api_ms_win_crt_stdio__fseek(CpuState *restrict cpu) {
    cpu->EAX = of_seek(of_fp(isaac_arg(cpu, 0)), (int32_t)isaac_arg(cpu, 1), isaac_arg(cpu, 2));
}
void imp_api_ms_win_crt_stdio___fseeki64(CpuState *restrict cpu) {
    int64_t off = (int64_t)(isaac_arg(cpu, 1) | (uint64_t)isaac_arg(cpu, 2) << 32);
    cpu->EAX = of_seek(of_fp(isaac_arg(cpu, 0)), off, isaac_arg(cpu, 3));
}
void imp_api_ms_win_crt_stdio__rewind(CpuState *restrict cpu) {
    ofile *o = of_fp(isaac_arg(cpu, 0));
    if (o) { of_seek(o, 0, 0); o->err = 0; }
}
void imp_api_ms_win_crt_stdio__ftell(CpuState *restrict cpu) {
    ofile *o = of_fp(isaac_arg(cpu, 0));
    cpu->EAX = o && o->pos <= INT32_MAX ? (uint32_t)o->pos : UINT32_MAX;
    if (cpu->EAX == UINT32_MAX) set_errno(22u);
}
void imp_api_ms_win_crt_stdio___ftelli64(CpuState *restrict cpu) {
    ofile *o = of_fp(isaac_arg(cpu, 0));
    isaac_ret64(cpu, o ? (uint64_t)o->pos : UINT64_MAX);
}
void imp_api_ms_win_crt_stdio__fgetpos(CpuState *restrict cpu) {
    ofile *o = of_fp(isaac_arg(cpu, 0));
    uint32_t at = isaac_arg(cpu, 1);
    cpu->EAX = UINT32_MAX;
    if (!o || !isaac_is_guest_range(at, 8u)) { set_errno(22u); return; }
    isaac_w32(at, (uint32_t)o->pos);
    isaac_w32(at + 4u, (uint32_t)((uint64_t)o->pos >> 32));
    cpu->EAX = 0;
}
void imp_api_ms_win_crt_stdio__fsetpos(CpuState *restrict cpu) {
    uint32_t at = isaac_arg(cpu, 1);
    cpu->EAX = UINT32_MAX;
    if (!isaac_is_guest_range(at, 8u)) { set_errno(22u); return; }
    cpu->EAX = of_seek(of_fp(isaac_arg(cpu, 0)), (int64_t)(isaac_r32(at) | (uint64_t)isaac_r32(at + 4u) << 32), 0);
}
void imp_api_ms_win_crt_stdio__feof(CpuState *restrict cpu) {
    ofile *o = of_fp(isaac_arg(cpu, 0));
    cpu->EAX = o && o->eof;
}
void imp_api_ms_win_crt_stdio__ferror(CpuState *restrict cpu) {
    ofile *o = of_fp(isaac_arg(cpu, 0));
    cpu->EAX = o && o->err;
}
void imp_api_ms_win_crt_stdio__clearerr(CpuState *restrict cpu) {
    ofile *o = of_fp(isaac_arg(cpu, 0));
    if (o) o->eof = o->err = 0;
}
void imp_api_ms_win_crt_stdio__setvbuf(CpuState *restrict cpu) {
    cpu->EAX = 0;                    /* this layer's buffers are its own; a guest buffer is never used */
}
void imp_api_ms_win_crt_stdio___fileno(CpuState *restrict cpu) {
    uint32_t fp = isaac_arg(cpu, 0);
    ofile *o = of_fp(fp);
    cpu->EAX = o ? of_idx(o) + OF_TOKEN : (uint32_t)std_index(fp);
}
void imp_api_ms_win_crt_stdio___get_osfhandle(CpuState *restrict cpu) {
    uint32_t i = isaac_arg(cpu, 0) - OF_TOKEN;
    cpu->EAX = i < OF_MAX && g_of[i].used ? HFILE_VA + i * 16u : UINT32_MAX;
    if (cpu->EAX == UINT32_MAX) set_errno(9u);
}
void imp_api_ms_win_crt_filesystem___lock_file(CpuState *restrict cpu) { (void)cpu; }
void imp_api_ms_win_crt_filesystem___unlock_file(CpuState *restrict cpu) { (void)cpu; }

static void temp_name(char *out, size_t cap, const char *dir, char sep) {
    static unsigned n;
    snprintf(out, cap, "%s%cisaac-%d-%u.tmp", dir, sep, (int)getpid(), ++n);
}
void imp_api_ms_win_crt_stdio__tmpnam(CpuState *restrict cpu) {
    static uint32_t own;
    uint32_t buf = isaac_arg(cpu, 0);
    char name[64];
    if (!buf) { if (!own) own = isaac_guest_alloc(260u); buf = own; }
    cpu->EAX = 0;
    if (!buf || !isaac_is_guest_range(buf, 260u)) return;
    temp_name(name, sizeof name, "C:\\temp", '\\');
    memcpy(isaac_g(buf), name, strlen(name) + 1);
    cpu->EAX = buf;
}
void imp_api_ms_win_crt_stdio__tmpfile(CpuState *restrict cpu) {
    char name[64], path[PATH_MAX];
    place p;
    temp_name(name, sizeof name, "C:/temp", '/');
    locate(name, &p);
    cpu->EAX = 0;
    ofile *o = of_new();
    if (!o) { crt_fail(W_TOOMANY); return; }
    uint32_t e = upper_path(&p, path);
    if (!e) e = fopen_place(&p, "w+b", o);
    if (e) { o->used = 0; crt_fail(e); return; }
    unlink(path);                                                /* gone when it is closed */
    if (iobuf_new(o)) cpu->EAX = o->fp;
    else { of_close(o); crt_fail(W_NOMEM); }
}
void imp_api_ms_win_crt_stdio___popen(CpuState *restrict cpu) {
    isaac_log("[isaac][fs] _popen: the guest cannot start programs");
    set_errno(2u);
    cpu->EAX = 0;
}
void imp_api_ms_win_crt_stdio___pclose(CpuState *restrict cpu) { set_errno(10u); cpu->EAX = UINT32_MAX; }

/* --------------------------------------------------- delete and move ---- */

/* one file */
static uint32_t delete_file(const place *p) {
    found f;
    uint32_t e = find_place(p, &f);
    if (e) return e;
    if (found_dir(p, &f) || p->at == AT_SHOP) return W_DENIED;
    if (sharing_conflict(found_stat(&f), A_DELETE, A_READ | A_WRITE | A_DELETE)) return W_SHARING;
    /* the game's copy first: if that cannot be recorded, nothing has changed */
    struct stat st;
    char lo[PATH_MAX];
    if (p->at == AT_GAME && !gone(p->rel) && !disk_find(&g_game, p->rel, lo, &st)) {
        if (!g_user.ok) return W_DENIED;
        if ((e = gone_record(p->rel))) return e;
    }
    if (!f.up) return 0;
    if (!inside(&g_user, f.upath)) return W_DENIED;
    return unlink(f.upath) == 0 ? 0 : win_from_errno(errno);
}
/* a file, or a directory and all in it */
static uint32_t delete_tree(const place *p) {
    found f;
    uint32_t e = find_place(p, &f);
    if (e) return e;
    if (!found_dir(p, &f)) return delete_file(p);
    if (p->at == AT_ABOVE || p->at == AT_SHOP || !*p->rel) return W_DENIED;
    if (f.up && !inside(&g_user, f.upath)) return W_DENIED;
    if (f.lo && (e = g_user.ok ? gone_record(p->rel) : W_DENIED)) return e;
    if (f.up && removefile(f.upath, NULL, REMOVEFILE_RECURSIVE) != 0) return win_from_errno(errno);
    return 0;
}

typedef struct { char *name; uint8_t dir; int64_t size; uint64_t born, used, wrote; } entry;
typedef struct { uint8_t used; entry *e; uint32_t n, cap, cur; } listing;
static uint32_t list_place(const place *p, const char *pattern, listing *l);
static void list_free(listing *l);

static int child_of(const place *p, const char *name, place *o) {
    o->at = p->at; o->err = 0;
    return snprintf(o->rel, sizeof o->rel, "%s%s%s", p->rel, *p->rel ? "/" : "", name) < (int)sizeof o->rel;
}
/* a file, or a directory merged into whatever `to` already holds */
static uint32_t copy_tree(const place *from, const place *to) {
    found f, t;
    char path[PATH_MAX];
    uint32_t e = find_place(from, &f);
    if (e) return e;
    if (!found_dir(from, &f)) {
        if (!find_place(to, &t) && found_dir(to, &t)) return W_DENIED;
        if ((e = upper_path(to, path))) return e;
        return copy_file(f.up ? f.upath : f.lpath, path);
    }
    size_t n = strlen(from->rel);
    if (from->at == to->at && !strncasecmp(from->rel, to->rel, n) && (!to->rel[n] || to->rel[n] == '/'))
        return W_DENIED;                                         /* into itself */
    if (find_place(to, &t)) {
        if ((e = upper_path(to, path))) return e;
        if (mkdir(path, 0755) != 0) return win_from_errno(errno);
    } else if (!found_dir(to, &t)) return W_DENIED;
    listing l = { 0 };
    if ((e = list_place(from, "*", &l))) return e;
    place *a = malloc(2 * sizeof *a);
    if (!a) e = W_NOMEM;
    for (uint32_t i = 0; !e && i < l.n; ++i) {
        if (!strcmp(l.e[i].name, ".") || !strcmp(l.e[i].name, "..")) continue;
        e = child_of(from, l.e[i].name, &a[0]) && child_of(to, l.e[i].name, &a[1]) ? copy_tree(&a[0], &a[1]) : W_NAMELONG;
    }
    free(a);
    list_free(&l);
    return e;
}

static uint32_t move_place(const place *from, const place *to, int replace, int sync) {
    found f, t;
    char dst[PATH_MAX];
    uint32_t e = find_place(from, &f);
    if (e) return e;
    if (from->at == AT_ABOVE || from->at == AT_SHOP || !*from->rel) return W_DENIED;
    const int dir = found_dir(from, &f);
    if (!dir && sharing_conflict(found_stat(&f), A_DELETE, A_READ | A_WRITE | A_DELETE)) return W_SHARING;
    e = find_place(to, &t);
    if (e && e != W_NOFILE && e != W_NOPATH) return e;
    const struct stat *a = found_stat(&f), *b = e ? NULL : found_stat(&t);
    if (!e && !b) return W_DENIED;
    const int same = b && a->st_ino == b->st_ino && a->st_dev == b->st_dev;      /* a change of case */
    if (b && !same) {
        if (!replace) return W_ALREADY;
        if (dir || S_ISDIR(b->st_mode)) return W_DENIED;
        if (sharing_conflict(b, A_DELETE, A_READ | A_WRITE | A_DELETE)) return W_DENIED;
    }
    if ((e = upper_path(to, dst))) return e;
    if (f.lo) {                                                  /* any part of it is the game's */
        if (same) return 0;
        return (e = copy_tree(from, to)) ? e : delete_tree(from);
    }
    if (!inside(&g_user, f.upath)) return W_DENIED;
    if (same) {
        char *s = strrchr(dst, '/');
        const char *leaf = strrchr(to->rel, '/');
        leaf = leaf ? leaf + 1 : to->rel;
        memcpy(s + 1, leaf, strlen(leaf) + 1);
    }
    if (sync && !dir) {
        int fd = open(f.upath, O_RDONLY | O_CLOEXEC | O_NOFOLLOW_ANY);
        if (fd >= 0) { fsync(fd); close(fd); }
    }
    /* an upper file may still hide a game file of that name */
    struct stat st;
    char lo[PATH_MAX];
    if (from->at == AT_GAME && !gone(from->rel) && !disk_find(&g_game, from->rel, lo, &st) &&
        (e = gone_record(from->rel))) return e;
    return rename(f.upath, dst) == 0 ? 0 : win_from_errno(errno);
}

void imp_api_ms_win_crt_filesystem__remove(CpuState *restrict cpu) {
    char text[1024];
    place p;
    locate_arg(isaac_arg(cpu, 0), "remove", text, sizeof text, &p);
    uint32_t e = delete_file(&p);
    if (fs_trace()) isaac_log("[isaac][fs] remove('%s') -> %u", text, e);
    if (e) crt_fail(e);
    cpu->EAX = e ? UINT32_MAX : 0;
}
void imp_kernel32__DeleteFileA(CpuState *restrict cpu) {
    char text[1024];
    place p;
    locate_arg(isaac_arg(cpu, 0), "DeleteFileA", text, sizeof text, &p);
    uint32_t e = delete_file(&p);
    if (fs_trace()) isaac_log("[isaac][fs] DeleteFileA('%s') -> %u", text, e);
    if (e) set_err(e);
    cpu->EAX = !e;
}
void imp_api_ms_win_crt_filesystem__rename(CpuState *restrict cpu) {
    char a[1024], b[1024];
    place from, to;
    locate_arg(isaac_arg(cpu, 0), "rename", a, sizeof a, &from);
    locate_arg(isaac_arg(cpu, 1), "rename", b, sizeof b, &to);
    uint32_t e = move_place(&from, &to, 0, 0);
    if (fs_trace()) isaac_log("[isaac][fs] rename('%s', '%s') -> %u", a, b, e);
    if (e) crt_fail(e);
    cpu->EAX = e ? UINT32_MAX : 0;
}
void imp_kernel32__MoveFileExA(CpuState *restrict cpu) {
    char a[1024], b[1024];
    place from, to;
    uint32_t flags = isaac_arg(cpu, 2);
    locate_arg(isaac_arg(cpu, 0), "MoveFileExA", a, sizeof a, &from);
    locate_arg(isaac_arg(cpu, 1), "MoveFileExA", b, sizeof b, &to);
    uint32_t e = move_place(&from, &to, flags & 1u, flags & 8u);
    if (fs_trace()) isaac_log("[isaac][fs] MoveFileExA('%s', '%s', %u) -> %u", a, b, flags, e);
    if (e) set_err(e);
    cpu->EAX = !e;
}

/* --------------------------------------------- attributes, directories ---- */

static uint32_t attributes(const place *p, uint32_t *err) {
    found f;
    *err = find_place(p, &f);
    if (*err) return UINT32_MAX;
    return found_dir(p, &f) ? 0x10u : 0x20u;
}
void imp_kernel32__GetFileAttributesA(CpuState *restrict cpu) {
    char text[1024];
    place p;
    uint32_t e;
    locate_arg(isaac_arg(cpu, 0), "GetFileAttributesA", text, sizeof text, &p);
    cpu->EAX = attributes(&p, &e);
    if (e) set_err(e);
    if (fs_trace()) isaac_log("[isaac][fs] GetFileAttributesA('%s') -> 0x%x (%u)", text, cpu->EAX, e);
}
/* _access (host_shims_gaps.c) */
int isaac_fs_exists_guest_path(uint32_t va) {
    char text[1024];
    place p;
    uint32_t e;
    locate_arg(va, "_access", text, sizeof text, &p);
    attributes(&p, &e);
    if (e) crt_fail(e);
    if (fs_trace()) isaac_log("[isaac][fs] _access('%s') -> %s", text, e ? "MISS" : "hit");
    return !e;
}
void imp_kernel32__CreateDirectoryA(CpuState *restrict cpu) {
    char text[1024], path[PATH_MAX];
    place p;
    found f;
    locate_arg(isaac_arg(cpu, 0), "CreateDirectoryA", text, sizeof text, &p);
    uint32_t e = find_place(&p, &f);
    if (!e) e = W_ALREADY;
    else if (p.at != AT_NOWHERE && !(e = upper_path(&p, path)) && mkdir(path, 0755) != 0) e = win_from_errno(errno);
    if (fs_trace()) isaac_log("[isaac][fs] CreateDirectoryA('%s') -> %u", text, e);
    if (e) set_err(e);
    cpu->EAX = !e;
}
void imp_kernel32__RemoveDirectoryA(CpuState *restrict cpu) {
    char text[1024];
    place p;
    found f;
    locate_arg(isaac_arg(cpu, 0), "RemoveDirectoryA", text, sizeof text, &p);
    uint32_t e = find_place(&p, &f);
    if (!e && (!found_dir(&p, &f) || p.at == AT_ABOVE)) e = W_DENIED;
    if (!e) {
        listing l = { 0 };
        e = list_place(&p, "*", &l);
        if (!e && l.n > 2u) e = W_NOTEMPTY;                      /* more than "." and ".." */
        list_free(&l);
        if (!e) e = delete_tree(&p);                             /* takes a stray .DS_Store along */
    }
    if (fs_trace()) isaac_log("[isaac][fs] RemoveDirectoryA('%s') -> %u", text, e);
    if (e) set_err(e);
    cpu->EAX = !e;
}

/* ------------------------------------------------------------ listing ---- */

/* NTFS keeps a directory in the order of its uppercased names, and the game
 * takes its mods in the order it is given them. */
static int name_cmp(const char *a, const char *b) {
    for (;; ++a, ++b) {
        int x = toupper((unsigned char)*a), y = toupper((unsigned char)*b);
        if (x != y || !x) return x - y;
    }
}
static int entry_cmp(const void *a, const void *b) { return name_cmp(((const entry *)a)->name, ((const entry *)b)->name); }

/* '*' and '?', ignoring case; "*.*" is everything */
static int wild(const char *p, const char *s) {
    const char *star = NULL, *back = NULL;
    while (*s) {
        if (*p == '*') { star = ++p; back = s; continue; }
        if (*p && (*p == '?' || toupper((unsigned char)*p) == toupper((unsigned char)*s))) { ++p; ++s; continue; }
        if (!star) return 0;
        p = star; s = ++back;
    }
    while (*p == '*') ++p;
    return !*p;
}
static uint64_t filetime(struct timespec t) {
    return ((uint64_t)t.tv_sec + 11644473600ull) * 10000000ull + (uint64_t)t.tv_nsec / 100u;
}
static int list_add(listing *l, const char *name, const struct stat *st) {
    if (l->n == l->cap) {
        uint32_t c = l->cap ? l->cap * 2u : 64u;
        entry *e = realloc(l->e, c * sizeof *e);
        if (!e) return 0;
        l->e = e; l->cap = c;
    }
    entry *e = &l->e[l->n];
    if (!(e->name = strdup(name))) return 0;
    e->dir = S_ISDIR(st->st_mode);
    e->size = e->dir ? 0 : st->st_size;
    e->born = filetime(st->st_birthtimespec);
    e->used = filetime(st->st_atimespec);
    e->wrote = filetime(st->st_mtimespec);
    ++l->n;
    return 1;
}
static void list_free(listing *l) {
    for (uint32_t i = 0; i < l->n; ++i) free(l->e[i].name);
    free(l->e);
    *l = (listing){ 0 };
}
/* the Finder's droppings, this layer's own, and names Windows cannot hold */
static int hidden(const char *n) {
    return !strcmp(n, ".DS_Store") || !strncmp(n, "._", 2) || !strncmp(n, GONE_FILE, sizeof GONE_FILE - 1) ||
           strpbrk(n, "\\:<>\"|?*") != NULL || strlen(n) >= 260;
}
static uint32_t list_layer(const root_t *r, const char *host, const place *p, const char *pattern, listing *l, int lower_layer) {
    DIR *d = opendir(host);
    if (!d) return win_from_errno(errno);
    const uint32_t upper_n = l->n;
    struct dirent *de;
    uint32_t e = 0;
    while (!e && (de = readdir(d))) {
        const char *n = de->d_name;
        struct stat st;
        if (!strcmp(n, ".") || !strcmp(n, "..") || hidden(n) || !wild(pattern, n)) continue;
        if (p->at == AT_SAVE && !*p->rel && !strcasecmp(n, "mods")) continue;
        if (lower_layer) {
            const entry key = { .name = (char *)n };
            if (upper_n && bsearch(&key, l->e, upper_n, sizeof key, entry_cmp)) continue;
            if (g_gone_n) {
                char rel[PATH_MAX];
                snprintf(rel, sizeof rel, "%s%s%s", p->rel, *p->rel ? "/" : "", n);
                if (gone(rel)) continue;
            }
        }
        if (fstatat(dirfd(d), n, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        if (S_ISLNK(st.st_mode)) {
            char rel[PATH_MAX], real[PATH_MAX];
            snprintf(rel, sizeof rel, "%s%s%s", p->rel, *p->rel ? "/" : "", n);
            if (disk_find(r, rel, real, &st)) continue;
        }
        if (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode)) continue;
        if (!list_add(l, n, &st)) e = W_NOMEM;
    }
    closedir(d);
    return e;
}
/* The union of the layers in Windows' order, "." and ".." first. */
static uint32_t list_place(const place *p, const char *pattern, listing *l) {
    found f;
    uint32_t e = find_place(p, &f);
    if (e) return e == W_NOFILE ? W_NOPATH : e;
    if (p->at == AT_ABOVE) return W_NOFILE;
    if (!found_dir(p, &f)) return W_NOPATH;
    if (!strcmp(pattern, "*.*")) pattern = "*";
    if (f.up && (e = list_layer(&g_user, f.upath, p, pattern, l, 0))) return e;
    if (f.up && l->n) qsort(l->e, l->n, sizeof *l->e, entry_cmp);
    if (f.lo && (e = list_layer(p->at == AT_SHOP ? &g_shop : &g_game, f.lpath, p, pattern, l, 1))) return e;
    if (f.lo && l->n) qsort(l->e, l->n, sizeof *l->e, entry_cmp);
    if (wild(pattern, ".")) {
        if (!list_add(l, ".", found_stat(&f)) || !list_add(l, "..", found_stat(&f))) return W_NOMEM;
        entry dots[2] = { l->e[l->n - 2], l->e[l->n - 1] };
        memmove(l->e + 2, l->e, (l->n - 2) * sizeof *l->e);
        memcpy(l->e, dots, sizeof dots);
    }
    return l->n ? 0 : W_NOFILE;
}

#define FIND_MAX 64u
static listing g_find[FIND_MAX];

static uint32_t utf8_to_utf16(const char *s, uint32_t va, uint32_t cap) {
    uint32_t n = 0;
    while (*s) {
        const uint8_t c = (uint8_t)*s++;
        const int more = c < 0xC0 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
        uint32_t u = c < 0x80 ? c : c < 0xC0 ? 0xFFFDu : c & (0x3Fu >> more);
        for (int i = 0; i < more && ((uint8_t)*s & 0xC0) == 0x80; ++i) u = u << 6 | ((uint8_t)*s++ & 0x3Fu);
        if (n + (u >= 0x10000u ? 2u : 1u) >= cap) break;
        if (u >= 0x10000u) {
            u -= 0x10000u;
            isaac_w16(va + 2u * n++, (uint16_t)(0xD800u | u >> 10));
            u = 0xDC00u | (u & 0x3FFu);
        }
        isaac_w16(va + 2u * n++, (uint16_t)u);
    }
    isaac_w16(va + 2u * n, 0);
    return n;
}
static int utf16_arg(uint32_t va, char *out, size_t cap) {
    size_t n = 0;
    for (;; va += 2u) {
        if (!va || !isaac_is_guest_range(va, 2u) || n + 5 >= cap) return 0;
        uint32_t u = isaac_r16(va);
        if (!u) break;
        if (u >= 0xD800u && u < 0xDC00u && isaac_is_guest_range(va + 2u, 2u)) {
            uint32_t v = isaac_r16(va + 2u);
            if (v >= 0xDC00u && v < 0xE000u) { u = 0x10000u + ((u - 0xD800u) << 10) + (v - 0xDC00u); va += 2u; }
        }
        if (u < 0x80u) out[n++] = (char)u;
        else if (u < 0x800u) { out[n++] = (char)(0xC0u | u >> 6); out[n++] = (char)(0x80u | (u & 0x3Fu)); }
        else if (u < 0x10000u) {
            out[n++] = (char)(0xE0u | u >> 12); out[n++] = (char)(0x80u | (u >> 6 & 0x3Fu)); out[n++] = (char)(0x80u | (u & 0x3Fu));
        } else {
            out[n++] = (char)(0xF0u | u >> 18); out[n++] = (char)(0x80u | (u >> 12 & 0x3Fu));
            out[n++] = (char)(0x80u | (u >> 6 & 0x3Fu)); out[n++] = (char)(0x80u | (u & 0x3Fu));
        }
    }
    out[n] = 0;
    return 1;
}
static void put_time(uint32_t va, uint64_t t) { isaac_w32(va, (uint32_t)t); isaac_w32(va + 4u, (uint32_t)(t >> 32)); }

/* WIN32_FIND_DATA A (0x140 bytes) and W (0x250): the same up to the name */
static void find_fill(uint32_t out, const entry *e, int wide) {
    memset(isaac_g(out), 0, wide ? 0x250u : 0x140u);
    isaac_w32(out, e->dir ? 0x10u : 0x20u);
    put_time(out + 0x04u, e->born);
    put_time(out + 0x0cu, e->used);
    put_time(out + 0x14u, e->wrote);
    isaac_w32(out + 0x1cu, (uint32_t)((uint64_t)e->size >> 32));
    isaac_w32(out + 0x20u, (uint32_t)e->size);
    if (wide) utf8_to_utf16(e->name, out + 0x2cu, 260u);
    else memcpy(isaac_g(out + 0x2cu), e->name, strlen(e->name) + 1);
}
static uint32_t find_first(char *text, uint32_t out, int wide) {
    place p;
    uint32_t i = 0;
    while (i < FIND_MAX && g_find[i].used) ++i;
    if (i == FIND_MAX || !isaac_is_guest_range(out, wide ? 0x250u : 0x140u)) {
        isaac_log("[isaac][fs] FindFirstFile: %s", i == FIND_MAX ? "all 64 searches are open" : "bad result buffer");
        set_err(i == FIND_MAX ? W_TOOMANY : W_BADPARAM);
        return UINT32_MAX;
    }
    char *leaf = text;
    for (char *s = text; *s; ++s) if (*s == '/' || *s == '\\') leaf = s + 1;
    char pattern[1024], dir[1024];
    snprintf(pattern, sizeof pattern, "%s", leaf);
    snprintf(dir, sizeof dir, "%.*s%s", (int)(leaf - text), text, leaf == text ? "." : "");
    locate(dir, &p);
    listing l = { 0 };
    uint32_t e = p.at == AT_NOWHERE ? p.err : !*pattern ? W_NOFILE : list_place(&p, pattern, &l);
    if (fs_trace()) isaac_log("[isaac][fs] FindFirstFile%c('%s') -> %u entries (%u)", wide ? 'W' : 'A', text, l.n, e);
    if (e) { list_free(&l); set_err(e); return UINT32_MAX; }
    l.used = 1;
    g_find[i] = l;
    find_fill(out, &l.e[0], wide);
    return HFIND_VA + i * 16u;
}
static uint32_t find_next(uint32_t h, uint32_t out, int wide) {
    uint32_t i = (h - HFIND_VA) / 16u;
    if (h < HFIND_VA || i >= FIND_MAX || !g_find[i].used) { set_err(W_BADHANDLE); return 0; }
    if (g_find[i].cur + 1u >= g_find[i].n) { set_err(W_NOMOREFILES); return 0; }
    find_fill(out, &g_find[i].e[++g_find[i].cur], wide);
    return 1;
}
void imp_kernel32__FindFirstFileA(CpuState *restrict cpu) {
    char text[1024];
    cpu->EAX = UINT32_MAX;
    if (!isaac_guest_cstr(isaac_arg(cpu, 0), text, sizeof text, "FindFirstFileA")) set_err(W_BADPARAM);
    else cpu->EAX = find_first(text, isaac_arg(cpu, 1), 0);
}
void imp_kernel32__FindFirstFileW(CpuState *restrict cpu) {
    char text[1024];
    cpu->EAX = UINT32_MAX;
    if (!utf16_arg(isaac_arg(cpu, 0), text, sizeof text)) set_err(W_BADPARAM);
    else cpu->EAX = find_first(text, isaac_arg(cpu, 1), 1);
}
void imp_kernel32__FindNextFileA(CpuState *restrict cpu) { cpu->EAX = find_next(isaac_arg(cpu, 0), isaac_arg(cpu, 1), 0); }
void imp_kernel32__FindNextFileW(CpuState *restrict cpu) { cpu->EAX = find_next(isaac_arg(cpu, 0), isaac_arg(cpu, 1), 1); }
void imp_kernel32__FindClose(CpuState *restrict cpu) {
    uint32_t h = isaac_arg(cpu, 0), i = (h - HFIND_VA) / 16u;
    cpu->EAX = h >= HFIND_VA && i < FIND_MAX && g_find[i].used;
    if (cpu->EAX) list_free(&g_find[i]); else set_err(W_BADHANDLE);
}

/* ----------------------------------------------------- Win32 handles ---- */

void imp_kernel32__CreateFileA(CpuState *restrict cpu) {
    char text[1024];
    place p;
    const uint32_t want = isaac_arg(cpu, 1), disposition = isaac_arg(cpu, 4);
    how_t h = { .share = (uint8_t)(isaac_arg(cpu, 2) & 7u) };
    if (want & 0x90000001u) h.access |= A_READ;                  /* GENERIC_READ, GENERIC_ALL, FILE_READ_DATA */
    if (want & 0x50000006u) h.access |= A_WRITE;                 /* GENERIC_WRITE, GENERIC_ALL, FILE_WRITE/APPEND_DATA */
    h.create = disposition == 1u || disposition == 2u || disposition == 4u;
    h.excl = disposition == 1u;
    h.trunc = disposition == 2u || disposition == 5u;
    int existed = 0;
    uint32_t e = 0;
    ofile *o = NULL;
    cpu->EAX = UINT32_MAX;
    if (!locate_arg(isaac_arg(cpu, 0), "CreateFileA", text, sizeof text, &p)) e = p.err;
    else if (disposition < 1u || disposition > 5u || (disposition == 5u && !(h.access & A_WRITE))) e = W_BADPARAM;
    else if (h.create && !(h.access & A_WRITE)) {
        /* creating through a read-only handle: make it, then open it */
        found f;
        char path[PATH_MAX];
        e = find_place(&p, &f);
        existed = !e;
        if (e == W_NOFILE && !(e = upper_path(&p, path))) {
            int fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW_ANY, 0644);
            if (fd < 0) e = win_from_errno(errno); else close(fd);
        } else if (!e && h.excl) e = W_EXISTS;
        else if (!e && h.trunc) e = W_DENIED;
        h.create = h.excl = 0;
    }
    if (!e && !(o = of_new())) e = W_TOOMANY;
    if (!e) {
        int was;
        if ((e = open_place(&p, h, o, &was))) o->used = 0;
        existed |= was && h.create;
    }
    if (fs_trace()) isaac_log("[isaac][fs] CreateFileA('%s', 0x%x, how %u) -> %u", text, want, disposition, e);
    if (e) { set_err(e); return; }
    o->handle = 1;
    set_err(existed && (disposition == 2u || disposition == 4u) ? W_ALREADY : 0);
    cpu->EAX = HFILE_VA + of_idx(o) * 16u;
}
int isaac_fs_close_handle(uint32_t h) {
    ofile *o = of_handle(h);
    if (!o || !o->handle) return 0;
    of_close(o);
    return 1;
}
void imp_kernel32__GetFileTime(CpuState *restrict cpu) {
    ofile *o = of_handle(isaac_arg(cpu, 0));
    struct stat st;
    cpu->EAX = 0;
    if (!o || fstat(o->fd, &st) != 0) { set_err(W_BADHANDLE); return; }
    const struct timespec t[3] = { st.st_birthtimespec, st.st_atimespec, st.st_mtimespec };
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t at = isaac_arg(cpu, 1u + i);
        if (at && isaac_is_guest_range(at, 8u)) put_time(at, filetime(t[i]));
    }
    cpu->EAX = 1;
}

/* Whole-file locks, which is what the game asks for (one byte at 0). Between
 * processes they hold; a wait on a lock this process holds would never end, on
 * Windows either, so that one fails and says so. */
void imp_kernel32__LockFileEx(CpuState *restrict cpu) {
    ofile *o = of_handle(isaac_arg(cpu, 0));
    const uint32_t flags = isaac_arg(cpu, 1);
    const int op = flags & 2u ? LOCK_EX : LOCK_SH;
    cpu->EAX = 0;
    if (!o) { set_err(W_BADHANDLE); return; }
    int r = flock(o->fd, op | LOCK_NB);
    if (r != 0 && errno == EWOULDBLOCK && !(flags & 1u)) {
        for (unsigned i = 0; i < OF_MAX; ++i)
            if (&g_of[i] != o && g_of[i].used && g_of[i].locked && g_of[i].ino == o->ino && g_of[i].dev == o->dev) {
                isaac_log("[isaac][fs] LockFileEx: the game waits for a lock it holds itself; refused");
                set_err(W_LOCKED);
                return;
            }
        while ((r = flock(o->fd, op)) != 0 && errno == EINTR) {}
    }
    if (r != 0) { set_err(errno == EWOULDBLOCK ? W_LOCKED : win_from_errno(errno)); return; }
    o->locked = 1;
    cpu->EAX = 1;
}
void imp_kernel32__UnlockFileEx(CpuState *restrict cpu) {
    ofile *o = of_handle(isaac_arg(cpu, 0));
    cpu->EAX = 0;
    if (!o || !o->locked) { set_err(o ? W_NOTLOCKED : W_BADHANDLE); return; }
    if (!of_flush(o)) return;                                    /* the next holder reads what this one wrote */
    flock(o->fd, LOCK_UN);
    o->locked = 0;
    cpu->EAX = 1;
}

/* ------------------------------------------------------ SHFileOperation ---- */

/* int SHFileOperationA(SHFILEOPSTRUCTA *): packed on x86 -- hwnd +0, wFunc +4,
 * pFrom +8, pTo +0xc, fFlags +0x10 (WORD), fAnyOperationsAborted +0x12.
 * The game deletes a mod's folder, and copies a Workshop download over it. */
void imp_shell32__SHFileOperationA(CpuState *restrict cpu) {
    enum { FO_MOVE = 1, FO_COPY, FO_DELETE, FO_RENAME };
    uint32_t s = isaac_arg(cpu, 0), e = 0;
    cpu->EAX = W_BADPARAM;
    if (!s || !isaac_is_guest_range(s, 30u)) return;
    const uint32_t func = isaac_r32(s + 4u), to_va = isaac_r32(s + 12u);
    uint32_t from_va = isaac_r32(s + 8u);
    char text[1024], to_text[1024];
    place *p = malloc(4 * sizeof *p);                            /* dir, source, target, target's child */
    if (!p) { cpu->EAX = W_NOMEM; return; }
    isaac_w16(s + 0x12u, 0); isaac_w16(s + 0x14u, 0);
    if (func < FO_MOVE || func > FO_RENAME) e = W_BADPARAM;
    if (!e && func != FO_DELETE && !locate_arg(to_va, "SHFileOperationA", to_text, sizeof to_text, &p[2])) e = p[2].err;
    /* pFrom is a list of names ended by an empty one */
    while (!e && isaac_guest_cstr(from_va, text, sizeof text, "SHFileOperationA") && *text) {
        from_va += (uint32_t)strlen(text) + 1u;
        char *leaf = text;
        for (char *c = text; *c; ++c) if ((*c == '/' || *c == '\\') && c[1]) leaf = c + 1;
        listing l = { 0 };
        const int many = strpbrk(leaf, "*?") != NULL;
        if (many) {
            char pattern[1024];
            snprintf(pattern, sizeof pattern, "%s", leaf);
            *leaf = 0;
            locate(*text ? text : ".", &p[0]);
            e = list_place(&p[0], pattern, &l);
        } else {
            struct stat none = { 0 };
            locate(text, &p[1]);
            if (p[1].at == AT_NOWHERE) e = p[1].err;
            else if (!list_add(&l, "", &none)) e = W_NOMEM;
        }
        for (uint32_t i = 0; !e && i < l.n; ++i) {
            if (many) {
                if (!strcmp(l.e[i].name, ".") || !strcmp(l.e[i].name, "..")) continue;
                if (!child_of(&p[0], l.e[i].name, &p[1])) { e = W_NAMELONG; break; }
            }
            if (func == FO_DELETE) { e = delete_tree(&p[1]); continue; }
            if (func == FO_RENAME) { e = move_place(&p[1], &p[2], 0, 0); continue; }
            /* into the target if it is a directory, else as the target */
            uint32_t te;
            const place *dst = &p[2];
            if (attributes(&p[2], &te) == 0x10u || many) {
                const char *n = strrchr(p[1].rel, '/');
                if (te) {                                        /* several files into a folder yet to be made */
                    char path[PATH_MAX];
                    if ((e = upper_path(&p[2], path))) break;
                    if (mkdir(path, 0755) != 0) { e = win_from_errno(errno); break; }
                }
                if (!child_of(&p[2], n ? n + 1 : p[1].rel, &p[3])) { e = W_NAMELONG; break; }
                dst = &p[3];
            }
            e = copy_tree(&p[1], dst);
            if (!e && func == FO_MOVE) e = delete_tree(&p[1]);
        }
        list_free(&l);
        if (fs_trace() || (e && !(func == FO_DELETE && (e == W_NOFILE || e == W_NOPATH))))
            isaac_log("[isaac][fs] SHFileOperationA(%u, '%s', '%s') -> %u", func, text, func == FO_DELETE ? "" : to_text, e);
    }
    free(p);
    if (e) { isaac_w16(s + 0x12u, 1); set_err(e); }
    cpu->EAX = e;
}

/* ------------------------------------------------------ for host code ---- */

int isaac_fs_host_path(const char *guest, int for_write, char *out, size_t cap) {
    place p;
    found f;
    char path[PATH_MAX];
    locate(guest, &p);
    uint32_t e = find_place(&p, &f);
    if (p.at == AT_NOWHERE || p.at == AT_ABOVE || (e && !for_write)) return 0;
    if (for_write) {
        if (upper_path(&p, path)) return 0;
        if (!f.up && f.lo && !S_ISDIR(f.ls.st_mode) && copy_file(f.lpath, path)) return 0;
    } else {
        isaac_fs_flush_all();                                    /* its reader sees what the guest wrote */
        snprintf(path, sizeof path, "%s", f.up ? f.upath : f.lpath);
    }
    return snprintf(out, cap, "%s", path) < (int)cap;
}
int isaac_fs_guest_path(const char *host, char *out, size_t cap) {
    char real[PATH_MAX];
    fs_init();
    if (!realpath(host, real)) return 0;
    const root_t *r[3] = { &g_user, &g_game, shop_root() };
    for (unsigned i = 0; i < 3; ++i) {
        if (!inside(r[i], real)) continue;
        int n = snprintf(out, cap, "%s%s", i == 2 ? ISAAC_GUEST_WORKSHOP : ISAAC_GUEST_CWD, real + r[i]->len);
        for (char *s = out; n < (int)cap && *s; ++s) if (*s == '/') *s = '\\';
        return n < (int)cap;
    }
    return 0;
}

/* host_rgon.c reads its script whole. The bytes stay valid until the same file
 * is asked for again. */
const uint8_t *isaac_fs_peek(const char *path, uint32_t *len) {
    static struct { char *path; uint8_t *data; } held[16];
    static unsigned next;
    char host[PATH_MAX];
    struct stat st;
    if (!path || !isaac_fs_host_path(path, 0, host, sizeof host)) return NULL;
    int fd = open(host, O_RDONLY | O_CLOEXEC | O_NOFOLLOW_ANY);
    if (fd < 0) return NULL;
    uint8_t *data = NULL;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size < (64 << 20) &&
        (data = malloc((size_t)st.st_size + 1u)) && pread(fd, data, (size_t)st.st_size, 0) != st.st_size) {
        free(data);
        data = NULL;
    }
    close(fd);
    if (!data) return NULL;
    data[st.st_size] = 0;
    unsigned i = 0;
    while (i < 16u && !(held[i].path && !strcmp(held[i].path, host))) ++i;
    if (i == 16u) i = next++ % 16u;
    free(held[i].path); free(held[i].data);
    held[i].path = strdup(host); held[i].data = data;
    if (len) *len = (uint32_t)st.st_size;
    return data;
}

/* host_preload.c warms the web build's download windows; there are none here. */
int isaac_fs_archive_lookup(const char *rel, const char **src, uint32_t *off, uint32_t *size) {
    (void)rel; (void)src; (void)off; (void)size;
    return 0;
}
uint32_t isaac_fs_archive_file_size(const char *src) { (void)src; return 0; }
int isaac_fs_window_resident(const char *src, uint32_t off) { (void)src; (void)off; return 1; }
