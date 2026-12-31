#ifndef _WIN32
#define _XOPEN_SOURCE 700 /* realpath */
#endif
#include "config.h"
#include "log.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

void
config_defaults(Config *cfg)
{
    memset(cfg, 0, sizeof *cfg);
    memcpy(cfg->kb_open, "alt+;", sizeof "alt+;");
    cfg->scroll_step = 3;
    cfg->tray = true;
    cfg->notify = true;
}

static char *
ltrim(char *s)
{
    while (*s && isspace((unsigned char)*s))
        s++;
    return s;
}

static void
rtrim(char *s)
{
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1]))
        *--e = '\0';
}

static const char *
parse_string(const char *src, char *dst, size_t dstsz)
{
    if (*src != '"' || dstsz == 0)
        return NULL;
    src++;
    size_t i = 0;
    while (*src && *src != '"') {
        if (*src == '\\') {
            src++;
            char esc;
            switch (*src) {
            case '"': case '\\': case '/': esc = *src; break;
            case 'n': esc = '\n'; break;
            case 't': esc = '\t'; break;
            default: return NULL;
            }
            if (i + 1 >= dstsz)
                return NULL;
            dst[i++] = esc;
            src++;
            continue;
        }
        if (i + 1 >= dstsz)
            return NULL;
        dst[i++] = *src++;
    }
    if (*src != '"')
        return NULL;
    dst[i] = '\0';
    return src + 1;
}

static bool
parse_int_strict(const char *s, int *out)
{
    if (!s || !*s || !out)
        return false;
    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < INT_MIN || v > INT_MAX)
        return false;
    *out = (int)v;
    return true;
}

static bool
parse_bool_strict(const char *s, bool *out)
{
    if (strcmp(s, "true") == 0)
        *out = true;
    else if (strcmp(s, "false") == 0)
        *out = false;
    else
        return false;
    return true;
}

/* False only when there is no file: one that cannot be read must not pass for
   missing, or its excluded_apps would silently stop applying. */
bool
config_exists(const char *path)
{
    return access(path, F_OK) == 0 || errno != ENOENT;
}

/* fgets(), but a NUL is reported: it would hide the rest of its line, and all of
   a UTF-16 file. */
static bool
read_line(char *line, size_t size, FILE *f, bool *nul)
{
    size_t n = 0;
    int c;
    while (n < size - 1 && (c = getc(f)) != EOF) {
        *nul = *nul || c == 0;
        line[n++] = (char)c;
        if (c == '\n') break;
    }
    line[n] = '\0';
    return n > 0;
}

bool
config_load(Config *cfg, const char *path)
{
    cfg->broken = true;
    FILE *f = fopen(path, "r");
    if (!f) {
        LOG_ERR("cannot open config %s: %s", path, strerror(errno));
        return false;
    }
    char line[512];
    char section[64] = "";
    int lineno = 0;
    bool ok = true, nul = false;
    char kb_open[KEY_MAX];
    memcpy(kb_open, cfg->kb_open, sizeof kb_open);

    while (read_line(line, sizeof line, f, &nul)) {
        lineno++;
        size_t len = strlen(line);
        if (len == sizeof(line) - 1 && line[len - 1] != '\n') {
            LOG_ERR("%s:%d line too long (max %zu)", path, lineno, sizeof(line) - 2);
            ok = false;
            break;
        }
        char *p = line;
        /* Notepad before Windows 10 1903 and PowerShell 5.1 save UTF-8 with a BOM. */
        if (lineno == 1 && strncmp(p, "\xEF\xBB\xBF", 3) == 0)
            p += 3;
        p = ltrim(p);
        rtrim(p);
        if (*p == '\0' || *p == '#')
            continue;
        if (*p == '[') {
            char *end = strchr(p + 1, ']');
            if (!end) {
                LOG_ERR("%s:%d malformed section header", path, lineno);
                ok = false;
                continue;
            }
            size_t slen = (size_t)(end - (p + 1));
            if (slen >= sizeof section)
                slen = sizeof(section) - 1;
            memcpy(section, p + 1, slen);
            section[slen] = '\0';
            continue;
        }
        char *eq = strchr(p, '=');
        if (!eq) {
            LOG_WARN("%s:%d no '=' found, skipping", path, lineno);
            continue;
        }
        *eq = '\0';
        char *key = p;
        char *val = ltrim(eq + 1);
        rtrim(key);
        if (*val != '"' && *val != '[') {
            char *hash = strchr(val, '#');
            if (hash) {
                *hash = '\0';
                rtrim(val);
            }
        }
        if (strcmp(section, "keybindings") == 0 && strcmp(key, "open") == 0) {
            char tmp[KEY_MAX];
            if (parse_string(val, tmp, sizeof tmp))
                memcpy(kb_open, tmp, sizeof kb_open);
            else
                LOG_WARN("%s:%d invalid keybindings.open ignored", path, lineno);
        } else if (strcmp(section, "general") == 0 && strcmp(key, "scroll_step") == 0) {
            int v;
            if (parse_int_strict(val, &v) && v >= 1 && v <= 64)
                cfg->scroll_step = v;
            else
                LOG_WARN("%s:%d invalid general.scroll_step ignored", path, lineno);
        } else if (strcmp(section, "general") == 0 &&
                   (strcmp(key, "tray") == 0 || strcmp(key, "notify") == 0)) {
            bool v;
            if (parse_bool_strict(val, &v))
                *(key[0] == 't' ? &cfg->tray : &cfg->notify) = v;
            else
                LOG_WARN("%s:%d invalid general.%s ignored (use true or false)", path, lineno, key);
        } else if (strcmp(section, "general") == 0 && strcmp(key, "excluded_apps") == 0) {
            /* Elements are TOML basic strings, so names written by config_quote
               (escaped quotes, backslashes) read back unchanged. The array may
               span lines. A broken one fails the load: a dropped name would let
               the grid open over an app the user excluded. */
            const char *q = val;
            int count = 0;
            bool array = *q == '[', good = array || *q == '"';
            if (array) q++;
            while (good) {
                while (*q == ',' || isspace((unsigned char)*q)) q++;
                if (*q == ']') break;
                if (!*q || *q == '#') {
                    good = read_line(line, sizeof line, f, &nul);
                    lineno++;
                    q = line;
                    continue;
                }
                char *slot = cfg->excluded_apps[count];
                good = count < CURUK_EXCLUDED_MAX && (q = parse_string(q, slot, CURUK_APP_MAX));
                if (good && slot[0]) count++;
                if (!array) break; /* one bare name */
            }
            cfg->excluded_count = count;
            if (!good) {
                LOG_ERR("%s:%d invalid general.excluded_apps (a list of up to %d quoted names)",
                        path, lineno, CURUK_EXCLUDED_MAX);
                ok = false;
                break;
            }
        } else if (strcmp(section, "keybindings") == 0 &&
                   (strcmp(key, "activate") == 0 || strcmp(key, "grid") == 0 ||
                    strcmp(key, "grid_recursive") == 0 || strcmp(key, "hints") == 0 ||
                    strcmp(key, "marks") == 0 || strcmp(key, "scroll") == 0 ||
                    strcmp(key, "quit") == 0)) {
            LOG_WARN("%s:%d retired keybindings.%s ignored; use keybindings.open",
                     path, lineno, key);
        }
    }
    if (nul || ferror(f)) {
        LOG_ERR("config %s is not a readable text file (UTF-8)", path);
        ok = false;
    }
    fclose(f);
    memcpy(cfg->kb_open, kb_open, sizeof cfg->kb_open);
    cfg->broken = !ok;
    return ok;
}

const char *
config_default_path(void)
{
    static char buf[512];
    int n;
#if defined(_WIN32)
    const char *appdata = getenv("APPDATA");
    if (!appdata || !appdata[0]) return NULL;
    n = snprintf(buf, sizeof buf, "%s\\Curuk\\curuk.toml", appdata);
#elif defined(__APPLE__)
    const char *home = getenv("HOME");
    if (!home) return NULL;
    n = snprintf(buf, sizeof buf, "%s/Library/Application Support/curuk/curuk.toml", home);
#else
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0]) {
        n = snprintf(buf, sizeof buf, "%s/curuk/curuk.toml", xdg);
    } else {
        const char *home = getenv("HOME");
        if (!home) return NULL;
        n = snprintf(buf, sizeof buf, "%s/.config/curuk/curuk.toml", home);
    }
#endif
    return n >= 0 && (size_t)n < sizeof buf ? buf : NULL;
}

bool
config_is_excluded_app(const Config *cfg, const char *app_name)
{
    if (!cfg || !app_name || !app_name[0])
        return false;
    /* A full path (Windows reports one) also matches its file name, so
       "notepad.exe" works as well as "c:\\windows\\notepad.exe". */
    const char *base = app_name;
    for (const char *p = app_name; *p; p++)
        if (*p == '/' || *p == '\\')
            base = p + 1;
    for (int i = 0; i < cfg->excluded_count; i++)
        if (strcasecmp(cfg->excluded_apps[i], app_name) == 0 ||
            (base != app_name && *base && strcasecmp(cfg->excluded_apps[i], base) == 0))
            return true;
    return false;
}

bool
config_quote(const char *src, char *dst, size_t dstsz)
{
    size_t i = 0;
    if (!src || dstsz < 3)
        return false;
    dst[i++] = '"';
    for (; *src; src++) {
        char esc = 0;
        unsigned char c = (unsigned char)*src;
        if (c == '"' || c == '\\') esc = (char)c;
        else if (c == '\n') esc = 'n';
        else if (c == '\t') esc = 't';
        else if (c < 0x20 || c == 0x7f) return false;
        if (i + (esc ? 2 : 1) + 2 > dstsz)
            return false;
        if (esc) {
            dst[i++] = '\\';
            dst[i++] = esc;
        } else {
            dst[i++] = (char)c;
        }
    }
    dst[i++] = '"';
    dst[i] = '\0';
    return true;
}

/* Grow-only text buffer for config_set. */
typedef struct { char *p; size_t n, cap; bool bad; } Buf;

static void
buf_put(Buf *b, const char *s, size_t n)
{
    if (b->bad)
        return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 1024;
        while (cap < b->n + n + 1) cap *= 2;
        char *p = realloc(b->p, cap);
        if (!p) { b->bad = true; return; }
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = '\0';
}

static void
buf_line(Buf *b, const char *key, const char *value, const char *note, size_t note_len,
         const char *nl)
{
    buf_put(b, key, strlen(key));
    buf_put(b, " = ", 3);
    buf_put(b, value, strlen(value));
    if (note_len) {
        buf_put(b, " ", 1);
        buf_put(b, note, note_len);
    }
    buf_put(b, nl, strlen(nl));
}

/* The comment between v and end, without its line ending; empty if none. */
static const char *
trailing_comment(const char *v, const char *end, size_t *len)
{
    bool quoted = false;
    while (end > v && (end[-1] == '\n' || end[-1] == '\r')) end--;
    for (; v < end; v++) {
        if (quoted && *v == '\\' && v + 1 < end) v++;
        else if (*v == '"') quoted = !quoted;
        else if (*v == '#' && !quoted) break;
    }
    *len = (size_t)(end - v);
    return v;
}

/* Create each missing directory above path (0700 on Unix). */
static bool
make_parent_dirs(const char *path)
{
    char dir[1024];
    size_t len = strlen(path);
    if (len >= sizeof dir)
        return false;
    memcpy(dir, path, len + 1);
    for (size_t i = 1; i < len; i++) {
        if (dir[i] != '/' && dir[i] != '\\')
            continue;
        char c = dir[i];
        dir[i] = '\0';
#ifdef _WIN32
        bool made = dir[i - 1] == ':' || _mkdir(dir) == 0 || errno == EEXIST;
#else
        bool made = mkdir(dir, 0700) == 0 || errno == EEXIST;
#endif
        dir[i] = c;
        if (!made)
            return false;
    }
    return true;
}

static bool
replace_file(const char *tmp, const char *path)
{
#ifdef _WIN32
    return MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    return rename(tmp, path) == 0;
#endif
}

/* Where the array starting at v ends, or NULL if it is no closed array. */
static const char *
array_end(const char *v)
{
    bool quoted = false;
    if (*v != '[')
        return NULL;
    for (v++; *v; v++) {
        if (quoted && *v == '\\' && v[1]) v++;
        else if (*v == '"') quoted = !quoted;
        else if (!quoted && *v == ']') return v;
        else if (!quoted && *v == '#') {
            v = strchr(v, '\n');
            if (!v) return NULL;
        }
    }
    return NULL;
}

bool
config_set(const char *path, const char *section, const char *key, const char *value)
{
    if (!path || !path[0] || !section || !key || !value || strchr(value, '\n'))
        return false;
#ifndef _WIN32
    char real[PATH_MAX];
    if (realpath(path, real)) /* a symlinked config (dotfiles) stays a symlink */
        path = real;
    struct stat old;
    bool had = stat(path, &old) == 0;
#endif
    Buf in = {0}, out = {0};
    FILE *f = fopen(path, "rb");
    if (f) {
        char chunk[4096];
        size_t n;
        do {
            n = fread(chunk, 1, sizeof chunk, f);
            buf_put(&in, chunk, n);
        } while (n == sizeof chunk);
        bool err = ferror(f) != 0;
        fclose(f);
        /* Text ends at a NUL below: a UTF-16 or damaged file would lose the rest. */
        if (err || in.bad || in.n > 256 * 1024 || (in.p && memchr(in.p, 0, in.n))) {
            LOG_ERR("cannot edit config %s: not a readable text file", path);
            free(in.p);
            return false;
        }
    } else if (errno != ENOENT) {
        return false;
    }

    /* Replace every key line in the section (the loader keeps the last one),
       else insert after the section's last non-blank line, else append. */
    bool in_section = false, seen_section = false, done = false;
    size_t insert_at = 0;
    const char *p = in.p ? in.p : "";
    if (strncmp(p, "\xEF\xBB\xBF", 3) == 0) {
        buf_put(&out, p, 3); /* keep the BOM the editor wrote */
        p += 3;
    }
    /* Follow the file's line endings: Notepad before Windows 10 1809 shows a
       bare LF as a box. New files get the platform's own. */
    const char *first_nl = strchr(p, '\n');
#ifdef _WIN32
    const char *nl = first_nl && (first_nl == p || first_nl[-1] != '\r') ? "\n" : "\r\n";
#else
    const char *nl = first_nl && first_nl > p && first_nl[-1] == '\r' ? "\r\n" : "\n";
#endif
    size_t nl_len = strlen(nl);
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) + 1 : strlen(p);
        const char *t = p;
        while (t < p + len && (*t == ' ' || *t == '\t')) t++;
        bool blank = t == p + len || *t == '\n' || *t == '\r' || *t == '#';
        if (*t == '[') {
            const char *end = memchr(t + 1, ']', (size_t)(p + len - t - 1));
            in_section = end && (size_t)(end - t - 1) == strlen(section) &&
                         memcmp(t + 1, section, strlen(section)) == 0;
            if (in_section && !seen_section) {
                seen_section = true;
                buf_put(&out, p, len);
                if (!eol) buf_put(&out, nl, nl_len);
                insert_at = out.n;
                p += len;
                continue;
            }
        } else if (in_section && !blank) {
            const char *eq = memchr(t, '=', (size_t)(p + len - t));
            const char *k = eq;
            while (k && k > t && (k[-1] == ' ' || k[-1] == '\t')) k--;
            if (eq && (size_t)(k - t) == strlen(key) && memcmp(t, key, strlen(key)) == 0) {
                const char *v = eq + 1;
                while (*v == ' ' || *v == '\t') v++;
                const char *end = array_end(v); /* may be lines below */
                if (end && end >= p + len) {
                    eol = strchr(end, '\n');
                    len = eol ? (size_t)(eol - p) + 1 : strlen(p);
                }
                size_t note_len;
                const char *note = trailing_comment(end ? end + 1 : v, p + len, &note_len);
                buf_line(&out, key, value, note, note_len, nl);
                done = true;
                insert_at = out.n;
                p += len;
                continue;
            }
            buf_put(&out, p, len);
            if (!eol) buf_put(&out, nl, nl_len);
            if (seen_section && !done) insert_at = out.n;
            p += len;
            continue;
        }
        buf_put(&out, p, len);
        if (!eol && len) buf_put(&out, nl, nl_len);
        p += len;
    }
    if (!done && seen_section) {
        Buf merged = {0};
        buf_put(&merged, out.p ? out.p : "", insert_at);
        buf_line(&merged, key, value, NULL, 0, nl);
        buf_put(&merged, out.p ? out.p + insert_at : "", out.n - insert_at);
        free(out.p);
        out = merged;
    } else if (!done) {
        if (out.n && out.p[out.n - 1] != '\n') buf_put(&out, nl, nl_len);
        if (out.n) buf_put(&out, nl, nl_len);
        buf_put(&out, "[", 1);
        buf_put(&out, section, strlen(section));
        buf_put(&out, "]", 1);
        buf_put(&out, nl, nl_len);
        buf_line(&out, key, value, NULL, 0, nl);
    }
    free(in.p);
    if (out.bad) {
        free(out.p);
        return false;
    }

    char tmp[1100];
    int tn = snprintf(tmp, sizeof tmp, "%s.tmp", path);
    bool ok = tn > 0 && (size_t)tn < sizeof tmp && make_parent_dirs(path);
    if (ok) {
#ifndef _WIN32
        mode_t mask = umask(077); /* nobody else may open it before fchmod */
#endif
        f = fopen(tmp, "wb");
        ok = f != NULL;
#ifndef _WIN32
        umask(mask);
        if (ok) /* may fail where modes do not exist (FAT); nothing to keep there */
            (void)fchmod(fileno(f), had ? old.st_mode & 0777 : 0666 & ~mask);
#endif
    }
    if (ok) {
        ok = fwrite(out.p ? out.p : "", 1, out.n, f) == out.n && fflush(f) == 0;
#ifdef _WIN32
        ok = ok && _commit(_fileno(f)) == 0;
#else
        ok = ok && fsync(fileno(f)) == 0;
#endif
        ok = fclose(f) == 0 && ok;
        /* Refuse to install a file the loader would reject. */
        Config check;
        config_defaults(&check);
        if (ok && !config_load(&check, tmp)) {
            ok = false;
            errno = EINVAL; /* no call failed; what is there is stale */
        }
        ok = ok && replace_file(tmp, path);
        if (!ok) {
            int err = errno;
            remove(tmp);
            errno = err;
        }
    }
    free(out.p);
    if (!ok)
        LOG_ERR("cannot write config %s: %s", path, strerror(errno));
    return ok;
}
