/* SharedPreferences store (see prefs.h).
 *
 * File format, one entry per line:  <type> TAB <key> TAB <value>
 * type: i (int), l (long), f (float), b (boolean), s (string). Keys and
 * string values escape backslash, tab, CR and LF as \\ \t \r \n.
 * The file is written to <name>.tmp and renamed over the old one, so a
 * crash mid-save keeps the previous version.
 *
 * The game commits every 2 s while driving (one encrypted counter
 * changes), and a save to the memory card takes 30-45 ms, which dropped
 * two or three frames each time (measured on the Vita 2026-12-21). So
 * commit only copies the file's text into memory, and a writer thread
 * does the I/O; a newer copy replaces one not yet written. */
#include "jni/prefs.h"
#include "platform/log.h"
#include "platform/platform.h"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PREFS_DIR DATA_PATH "files/prefs"

typedef struct {
    char type;
    char *key;
    char *val;      /* textual value for every type */
} entry;

struct ecd_prefs {
    char name[96];
    entry *e;
    int n, cap;
    int dirty;
    char *pending;          /* text waiting for the writer, or NULL */
    size_t pending_len;
    struct ecd_prefs *next;
};

static ecd_prefs *s_all;
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;

static char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

static void unescape(char *s)
{
    char *d = s;
    for (; *s; s++) {
        if (*s == '\\' && s[1]) {
            s++;
            *d++ = *s == 't' ? '\t' : *s == 'n' ? '\n' : *s == 'r' ? '\r' : *s;
        } else {
            *d++ = *s;
        }
    }
    *d = 0;
}

typedef struct { char *p; size_t n, cap; } sbuf;

static void sb_putc(sbuf *b, char c)
{
    if (b->n == b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 1024;
        char *np = realloc(b->p, cap);
        if (!np) return;
        b->p = np;
        b->cap = cap;
    }
    b->p[b->n++] = c;
}

static void put_escaped(sbuf *b, const char *s)
{
    for (; *s; s++) {
        switch (*s) {
        case '\\': sb_putc(b, '\\'); sb_putc(b, '\\'); break;
        case '\t': sb_putc(b, '\\'); sb_putc(b, 't'); break;
        case '\n': sb_putc(b, '\\'); sb_putc(b, 'n'); break;
        case '\r': sb_putc(b, '\\'); sb_putc(b, 'r'); break;
        default: sb_putc(b, *s);
        }
    }
}

static void file_path(const ecd_prefs *p, char *out, size_t n, const char *suffix)
{
    char safe[96];
    size_t i;
    for (i = 0; p->name[i] && i < sizeof(safe) - 1; i++) {
        char c = p->name[i];
        safe[i] = (c == '/' || c == '\\' || c == ':') ? '_' : c;
    }
    safe[i] = 0;
    snprintf(out, n, PREFS_DIR "/%s.txt%s", safe, suffix);
}

static entry *find(ecd_prefs *p, const char *key)
{
    for (int i = 0; i < p->n; i++)
        if (strcmp(p->e[i].key, key) == 0) return &p->e[i];
    return NULL;
}

static void set(ecd_prefs *p, char type, const char *key, const char *val)
{
    entry *e = find(p, key);
    if (!e) {
        if (p->n == p->cap) {
            int cap = p->cap ? p->cap * 2 : 64;
            entry *ne = realloc(p->e, cap * sizeof(*ne));
            if (!ne) return;
            p->e = ne;
            p->cap = cap;
        }
        e = &p->e[p->n++];
        e->key = xstrdup(key);
        e->val = NULL;
    } else if (e->type == type && strcmp(e->val, val) == 0) {
        return;
    }
    free(e->val);
    e->type = type;
    e->val = xstrdup(val);
    p->dirty = 1;
}

static void load(ecd_prefs *p)
{
    char path[160], line[8192];
    FILE *f;
    int count = 0;

    file_path(p, path, sizeof(path), "");
    f = fopen(path, "rb");
    if (!f) {                 /* stopped between removing the old file and renaming the new one */
        file_path(p, path, sizeof(path), ".tmp");
        f = fopen(path, "rb");
        if (f) LOGW("prefs: %s recovered", path);
    }
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        char *k, *v;
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
        if (len < 3 || line[1] != '\t') continue;
        k = line + 2;
        v = strchr(k, '\t');
        if (!v) continue;
        *v++ = 0;
        unescape(k);
        unescape(v);
        set(p, line[0], k, v);
        count++;
    }
    fclose(f);
    p->dirty = 0;
    LOGI("prefs: loaded %d entries from %s", count, path);
}

ecd_prefs *ecd_prefs_open(const char *name)
{
    ecd_prefs *p;
    pthread_mutex_lock(&s_lock);
    for (p = s_all; p; p = p->next)
        if (strcmp(p->name, name) == 0) break;
    if (!p) {
        p = calloc(1, sizeof(*p));
        snprintf(p->name, sizeof(p->name), "%s", name);
        load(p);
        p->next = s_all;
        s_all = p;
    }
    pthread_mutex_unlock(&s_lock);
    return p;
}

int ecd_prefs_contains(ecd_prefs *p, const char *key)
{
    pthread_mutex_lock(&s_lock);
    int r = find(p, key) != NULL;
    pthread_mutex_unlock(&s_lock);
    return r;
}

#define GETTER(fn, ctype, conv)                                     \
    ctype fn(ecd_prefs *p, const char *key, ctype def)              \
    {                                                               \
        ctype r = def;                                              \
        pthread_mutex_lock(&s_lock);                                \
        entry *e = find(p, key);                                    \
        if (e) r = (ctype)conv(e->val);                             \
        pthread_mutex_unlock(&s_lock);                              \
        return r;                                                   \
    }
static long long to_ll(const char *s) { return strtoll(s, NULL, 10); }
static double to_d(const char *s) { return strtod(s, NULL); }
GETTER(ecd_prefs_get_int, int32_t, to_ll)
GETTER(ecd_prefs_get_long, int64_t, to_ll)
GETTER(ecd_prefs_get_float, float, to_d)
GETTER(ecd_prefs_get_bool, int, to_ll)

const char *ecd_prefs_get_string(ecd_prefs *p, const char *key, const char *def)
{
    const char *r = def;
    pthread_mutex_lock(&s_lock);
    entry *e = find(p, key);
    if (e) r = e->val;
    pthread_mutex_unlock(&s_lock);
    return r;
}

void ecd_prefs_put_int(ecd_prefs *p, const char *key, int32_t v)
{
    char b[24];
    snprintf(b, sizeof(b), "%ld", (long)v);
    pthread_mutex_lock(&s_lock); set(p, 'i', key, b); pthread_mutex_unlock(&s_lock);
}
void ecd_prefs_put_long(ecd_prefs *p, const char *key, int64_t v)
{
    char b[32];
    snprintf(b, sizeof(b), "%lld", (long long)v);
    pthread_mutex_lock(&s_lock); set(p, 'l', key, b); pthread_mutex_unlock(&s_lock);
}
void ecd_prefs_put_float(ecd_prefs *p, const char *key, float v)
{
    char b[48];
    snprintf(b, sizeof(b), "%.9g", (double)v);
    pthread_mutex_lock(&s_lock); set(p, 'f', key, b); pthread_mutex_unlock(&s_lock);
}
void ecd_prefs_put_bool(ecd_prefs *p, const char *key, int v)
{
    pthread_mutex_lock(&s_lock); set(p, 'b', key, v ? "1" : "0"); pthread_mutex_unlock(&s_lock);
}
void ecd_prefs_put_string(ecd_prefs *p, const char *key, const char *v)
{
    pthread_mutex_lock(&s_lock); set(p, 's', key, v ? v : ""); pthread_mutex_unlock(&s_lock);
}

void ecd_prefs_remove(ecd_prefs *p, const char *key)
{
    pthread_mutex_lock(&s_lock);
    entry *e = find(p, key);
    if (e) {
        free(e->key);
        free(e->val);
        *e = p->e[--p->n];
        p->dirty = 1;
    }
    pthread_mutex_unlock(&s_lock);
}

void ecd_prefs_clear(ecd_prefs *p)
{
    pthread_mutex_lock(&s_lock);
    for (int i = 0; i < p->n; i++) {
        free(p->e[i].key);
        free(p->e[i].val);
    }
    if (p->n) p->dirty = 1;
    p->n = 0;
    pthread_mutex_unlock(&s_lock);
}

static pthread_cond_t s_wake = PTHREAD_COND_INITIALIZER;
static pthread_t s_writer;
static int s_writer_started, s_writing;

/* Writes one file's text: <name>.txt.tmp, then rename over <name>.txt. */
static void write_file(const ecd_prefs *p, const char *text, size_t len)
{
    char path[160], tmp[168];
    uint64_t t0 = sceKernelGetProcessTimeWide();
    sceIoMkdir(DATA_PATH "files", 0777);
    sceIoMkdir(PREFS_DIR, 0777);
    file_path(p, path, sizeof(path), "");
    file_path(p, tmp, sizeof(tmp), ".tmp");
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        LOGW("prefs: cannot write %s", tmp);
        return;
    }
    size_t w = fwrite(text, 1, len, f);
    if (fclose(f) == 0 && w == len) {
        sceIoRemove(path);
        sceIoRename(tmp, path);
    }
    LOGV("prefs: wrote %u bytes to %s in %.1f ms", (unsigned)len, path,
         (sceKernelGetProcessTimeWide() - t0) / 1000.0);
    (void)t0;   /* used only by LOGV (verbose builds) */
}

static void *writer_main(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&s_lock);
    for (;;) {
        ecd_prefs *p;
        for (p = s_all; p && !p->pending; p = p->next) {}
        if (!p) {
            pthread_cond_wait(&s_wake, &s_lock);
            continue;
        }
        char *text = p->pending;
        size_t len = p->pending_len;
        p->pending = NULL;
        s_writing = 1;
        pthread_mutex_unlock(&s_lock);
        write_file(p, text, len);   /* p's name never changes */
        free(text);
        pthread_mutex_lock(&s_lock);
        s_writing = 0;
    }
    return NULL;
}

void ecd_prefs_commit(ecd_prefs *p)
{
    sbuf b = { 0 };

    pthread_mutex_lock(&s_lock);
    if (!p->dirty) {
        pthread_mutex_unlock(&s_lock);
        return;
    }
    for (int i = 0; i < p->n; i++) {
        sb_putc(&b, p->e[i].type);
        sb_putc(&b, '\t');
        put_escaped(&b, p->e[i].key);
        sb_putc(&b, '\t');
        put_escaped(&b, p->e[i].val);
        sb_putc(&b, '\n');
    }
    if (!s_writer_started) {
        pthread_attr_t a;
        pthread_attr_init(&a);
        pthread_attr_setstacksize(&a, 64 * 1024);
        s_writer_started = pthread_create(&s_writer, &a, writer_main, NULL) == 0;
        pthread_attr_destroy(&a);
    }
    if (!s_writer_started) {        /* no thread: write here */
        pthread_mutex_unlock(&s_lock);
        write_file(p, b.p ? b.p : "", b.n);
        free(b.p);
        pthread_mutex_lock(&s_lock);
    } else {
        free(p->pending);           /* superseded, never written */
        p->pending = b.p ? b.p : calloc(1, 1);
        p->pending_len = b.n;
        pthread_cond_signal(&s_wake);
    }
    p->dirty = 0;
    pthread_mutex_unlock(&s_lock);
}

void ecd_prefs_flush(void)
{
    for (int i = 0; i < 200; i++) {
        pthread_mutex_lock(&s_lock);
        int busy = s_writing;
        for (ecd_prefs *p = s_all; p; p = p->next) busy |= p->pending != NULL;
        pthread_mutex_unlock(&s_lock);
        if (!busy) return;
        sceKernelDelayThread(10 * 1000);
    }
    LOGW("prefs: still writing after 2 s");
}
