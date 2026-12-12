/*
 * dew-ts: Lightweight, zero-external-header Tree-sitter sidecar for dew.
 *
 * Build:
 *   Linux: cc -O2 -Wall -Wextra sidecar/dew-ts.c -ldl -o dew-ts
 *   macOS: cc -O2 -Wall -Wextra sidecar/dew-ts.c -o dew-ts
 *
 * Protocol: newline-delimited JSON (NDJSON) over stdin/stdout.
 *   {"id":1,"op":"status"}
 *   {"id":2,"op":"parse","path":"...","lang":"c","text":"...","want_ast":true,"want_highlights":true}
 *   {"id":3,"op":"node_at","path":"...","lang":"c","line":1,"col":0,"text":"..."}
 *   {"id":4,"op":"shutdown"}
 *
 * Security & portability:
 *   - Read-only sidecar: never writes to the filesystem or opens network sockets.
 *   - Discovers libtree-sitter and Neovim / dew grammar .so/.dylib parsers at runtime.
 */

#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* =========================================================================
 * Stable Tree-sitter C ABI declarations (0.20 .. 0.25 compatible)
 * ========================================================================= */

typedef uint16_t TSSymbol;
typedef uint16_t TSFieldId;
typedef struct TSLanguage TSLanguage;
typedef struct TSParser TSParser;
typedef struct TSTree TSTree;
typedef struct TSQuery TSQuery;
typedef struct TSQueryCursor TSQueryCursor;

typedef struct {
    uint32_t row;
    uint32_t column;
} TSPoint;

typedef struct {
    uint32_t context[4];
    const void *id;
    const TSTree *tree;
} TSNode;

typedef struct {
    TSNode node;
    uint32_t index;
} TSQueryCapture;

typedef struct {
    uint32_t id;
    uint16_t pattern_index;
    uint16_t capture_count;
    const TSQueryCapture *captures;
} TSQueryMatch;

typedef enum {
    TSQueryPredicateStepTypeDone = 0,
    TSQueryPredicateStepTypeCapture = 1,
    TSQueryPredicateStepTypeString = 2,
} TSQueryPredicateStepType;

typedef struct {
    TSQueryPredicateStepType type;
    uint32_t value_id;
} TSQueryPredicateStep;

typedef const TSLanguage *(*TSLanguageFn)(void);

typedef struct {
    void *handle;
    char lib_path[512];
    bool loaded;

    TSParser *(*parser_new)(void);
    void (*parser_delete)(TSParser *);
    bool (*parser_set_language)(TSParser *, const TSLanguage *);
    TSTree *(*parser_parse_string)(TSParser *, const TSTree *, const char *, uint32_t);
    void (*tree_delete)(TSTree *);
    TSNode (*tree_root_node)(const TSTree *);
    const char *(*node_type)(TSNode);
    bool (*node_is_named)(TSNode);
    bool (*node_is_null)(TSNode);
    bool (*node_has_error)(TSNode);
    bool (*node_is_error)(TSNode);
    bool (*node_is_missing)(TSNode);
    uint32_t (*node_start_byte)(TSNode);
    uint32_t (*node_end_byte)(TSNode);
    TSPoint (*node_start_point)(TSNode);
    TSPoint (*node_end_point)(TSNode);
    uint32_t (*node_child_count)(TSNode);
    TSNode (*node_child)(TSNode, uint32_t);
    uint32_t (*node_named_child_count)(TSNode);
    TSNode (*node_named_child)(TSNode, uint32_t);
    TSNode (*node_child_by_field_name)(TSNode, const char *, uint32_t);
    TSNode (*node_parent)(TSNode);
    TSNode (*node_prev_sibling)(TSNode);
    TSNode (*node_named_descendant_for_point_range)(TSNode, TSPoint, TSPoint);
    TSQuery *(*query_new)(const TSLanguage *, const char *, uint32_t, uint32_t *, uint32_t *);
    void (*query_delete)(TSQuery *);
    const char *(*query_capture_name_for_id)(const TSQuery *, uint32_t, uint32_t *);
    TSQueryCursor *(*query_cursor_new)(void);
    void (*query_cursor_delete)(TSQueryCursor *);
    void (*query_cursor_exec)(TSQueryCursor *, const TSQuery *, TSNode);
    bool (*query_cursor_next_capture)(TSQueryCursor *, TSQueryMatch *, uint32_t *);
    const TSQueryPredicateStep *(*query_predicates_for_pattern)(const TSQuery *, uint32_t, uint32_t *);
    const char *(*query_string_value_for_id)(const TSQuery *, uint32_t, uint32_t *);
} TSApi;

static TSApi g_ts;

#define LOAD_SYM(field, sym)                                     \
    do {                                                         \
        *(void **)(&g_ts.field) = dlsym(h, sym);                 \
        if (!g_ts.field) {                                       \
            dlclose(h);                                          \
            return false;                                        \
        }                                                        \
    } while (0)

static bool try_load_ts_lib(const char *path) {
    if (!path || !path[0]) return false;
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) return false;

    LOAD_SYM(parser_new, "ts_parser_new");
    LOAD_SYM(parser_delete, "ts_parser_delete");
    LOAD_SYM(parser_set_language, "ts_parser_set_language");
    LOAD_SYM(parser_parse_string, "ts_parser_parse_string");
    LOAD_SYM(tree_delete, "ts_tree_delete");
    LOAD_SYM(tree_root_node, "ts_tree_root_node");
    LOAD_SYM(node_type, "ts_node_type");
    LOAD_SYM(node_is_named, "ts_node_is_named");
    LOAD_SYM(node_is_null, "ts_node_is_null");
    LOAD_SYM(node_has_error, "ts_node_has_error");
    *(void **)(&g_ts.node_is_error) = dlsym(h, "ts_node_is_error"); /* optional in TS 0.20 */
    LOAD_SYM(node_is_missing, "ts_node_is_missing");
    LOAD_SYM(node_start_byte, "ts_node_start_byte");
    LOAD_SYM(node_end_byte, "ts_node_end_byte");
    LOAD_SYM(node_start_point, "ts_node_start_point");
    LOAD_SYM(node_end_point, "ts_node_end_point");
    LOAD_SYM(node_child_count, "ts_node_child_count");
    LOAD_SYM(node_child, "ts_node_child");
    LOAD_SYM(node_named_child_count, "ts_node_named_child_count");
    LOAD_SYM(node_named_child, "ts_node_named_child");
    LOAD_SYM(node_child_by_field_name, "ts_node_child_by_field_name");
    LOAD_SYM(node_parent, "ts_node_parent");
    LOAD_SYM(node_prev_sibling, "ts_node_prev_sibling");
    LOAD_SYM(node_named_descendant_for_point_range, "ts_node_named_descendant_for_point_range");
    LOAD_SYM(query_new, "ts_query_new");
    LOAD_SYM(query_delete, "ts_query_delete");
    LOAD_SYM(query_capture_name_for_id, "ts_query_capture_name_for_id");
    LOAD_SYM(query_cursor_new, "ts_query_cursor_new");
    LOAD_SYM(query_cursor_delete, "ts_query_cursor_delete");
    LOAD_SYM(query_cursor_exec, "ts_query_cursor_exec");
    LOAD_SYM(query_cursor_next_capture, "ts_query_cursor_next_capture");
    LOAD_SYM(query_predicates_for_pattern, "ts_query_predicates_for_pattern");
    LOAD_SYM(query_string_value_for_id, "ts_query_string_value_for_id");

    g_ts.handle = h;
    snprintf(g_ts.lib_path, sizeof(g_ts.lib_path), "%s", path);
    g_ts.loaded = true;
    return true;
}

static bool ts_api_init(void) {
    memset(&g_ts, 0, sizeof(g_ts));
    const char *env_lib = getenv("DEW_TS_LIB");
    if (env_lib && env_lib[0] && try_load_ts_lib(env_lib)) return true;

#ifdef __APPLE__
    const char *candidates[] = {
        "libtree-sitter.dylib",
        "/opt/homebrew/lib/libtree-sitter.dylib",
        "/usr/local/lib/libtree-sitter.dylib",
        "/opt/homebrew/opt/tree-sitter/lib/libtree-sitter.dylib",
        "/usr/local/opt/tree-sitter/lib/libtree-sitter.dylib",
        NULL
    };
#else
    const char *candidates[] = {
        "libtree-sitter.so.0",
        "libtree-sitter.so.0.25",
        "libtree-sitter.so.0.24",
        "libtree-sitter.so",
        "/usr/lib/x86_64-linux-gnu/libtree-sitter.so.0",
        "/usr/lib/aarch64-linux-gnu/libtree-sitter.so.0",
        "/usr/lib/libtree-sitter.so.0",
        "/usr/local/lib/libtree-sitter.so.0",
        "/usr/local/lib/libtree-sitter.so",
        NULL
    };
#endif
    for (int i = 0; candidates[i]; i++) {
        if (try_load_ts_lib(candidates[i])) return true;
    }
    return false;
}

/* =========================================================================
 * Dynamic string buffer for JSON responses
 * ========================================================================= */

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} StrBuf;

static void sb_init(StrBuf *sb) {
    sb->cap = 4096;
    sb->len = 0;
    sb->data = (char *)malloc(sb->cap);
    if (!sb->data) abort();
    sb->data[0] = '\0';
}

static void sb_free(StrBuf *sb) {
    free(sb->data);
    sb->data = NULL;
    sb->len = sb->cap = 0;
}

static void sb_reserve(StrBuf *sb, size_t extra) {
    if (sb->len + extra + 1 <= sb->cap) return;
    while (sb->len + extra + 1 > sb->cap) sb->cap *= 2;
    sb->data = (char *)realloc(sb->data, sb->cap);
    if (!sb->data) abort();
}

static void sb_append_mem(StrBuf *sb, const char *s, size_t n) {
    sb_reserve(sb, n);
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

static void sb_append(StrBuf *sb, const char *s) {
    sb_append_mem(sb, s, strlen(s));
}

static void sb_append_char(StrBuf *sb, char c) {
    sb_reserve(sb, 1);
    sb->data[sb->len++] = c;
    sb->data[sb->len] = '\0';
}

static void sb_append_i64(StrBuf *sb, int64_t v) {
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "%lld", (long long)v);
    if (n > 0) sb_append_mem(sb, buf, (size_t)n);
}

static void sb_append_json_str(StrBuf *sb, const char *s, size_t len) {
    sb_append_char(sb, '"');
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"':  sb_append(sb, "\\\""); break;
            case '\\': sb_append(sb, "\\\\"); break;
            case '\b': sb_append(sb, "\\b"); break;
            case '\f': sb_append(sb, "\\f"); break;
            case '\n': sb_append(sb, "\\n"); break;
            case '\r': sb_append(sb, "\\r"); break;
            case '\t': sb_append(sb, "\\t"); break;
            default:
                if (c < 0x20) {
                    char esc[8];
                    snprintf(esc, sizeof(esc), "\\u%04x", (unsigned)c);
                    sb_append(sb, esc);
                } else {
                    sb_append_char(sb, (char)c);
                }
        }
    }
    sb_append_char(sb, '"');
}

static void sb_append_json_cstr(StrBuf *sb, const char *s) {
    if (!s) s = "";
    sb_append_json_str(sb, s, strlen(s));
}

/* =========================================================================
 * Parser & Query Directory Discovery (dew + Neovim default locations)
 * ========================================================================= */

#define MAX_SEARCH_DIRS 64
#define MAX_PATH_LEN 1024

typedef struct {
    char dirs[MAX_SEARCH_DIRS][MAX_PATH_LEN];
    int count;
} DirList;

static bool dir_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static void dirlist_add(DirList *dl, const char *path) {
    if (!path || !path[0] || dl->count >= MAX_SEARCH_DIRS) return;
    char norm[MAX_PATH_LEN];
    snprintf(norm, sizeof(norm), "%s", path);
    size_t n = strlen(norm);
    while (n > 1 && norm[n - 1] == '/') norm[--n] = '\0';
    for (int i = 0; i < dl->count; i++) {
        if (strcmp(dl->dirs[i], norm) == 0) return;
    }
    snprintf(dl->dirs[dl->count++], MAX_PATH_LEN, "%s", norm);
}

static void dirlist_add_colon_env(DirList *dl, const char *env_val) {
    if (!env_val || !env_val[0]) return;
    const char *p = env_val;
    while (*p) {
        const char *colon = strchr(p, ':');
        size_t len = colon ? (size_t)(colon - p) : strlen(p);
        if (len > 0 && len < MAX_PATH_LEN) {
            char buf[MAX_PATH_LEN];
            memcpy(buf, p, len);
            buf[len] = '\0';
            dirlist_add(dl, buf);
        }
        if (!colon) break;
        p = colon + 1;
    }
}

static void dirlist_add_join(DirList *dl, const char *base, const char *suffix) {
    if (!base || !base[0] || !suffix) return;
    size_t blen = strlen(base);
    size_t slen = strlen(suffix);
    if (blen + slen + 2 >= MAX_PATH_LEN) return;
    char buf[MAX_PATH_LEN];
    memcpy(buf, base, blen);
    buf[blen] = '/';
    memcpy(buf + blen + 1, suffix, slen);
    buf[blen + 1 + slen] = '\0';
    dirlist_add(dl, buf);
}

static void dirlist_scan_nvim_packs(DirList *dl, const char *nvim_data, const char *subdir) {
    char pack_root[MAX_PATH_LEN];
    if (strlen(nvim_data) + 12 >= sizeof(pack_root)) return;
    snprintf(pack_root, sizeof(pack_root), "%s/site/pack", nvim_data);
    DIR *d = opendir(pack_root);
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        const char *kinds[2] = { "opt", "start" };
        for (int k = 0; k < 2; k++) {
            char cand[MAX_PATH_LEN * 2];
            int n = snprintf(cand, sizeof(cand), "%s/%s/%s/nvim-treesitter/%s",
                             pack_root, ent->d_name, kinds[k], subdir);
            if (n > 0 && (size_t)n < MAX_PATH_LEN && dir_exists(cand)) {
                dirlist_add(dl, cand);
            }
        }
    }
    closedir(d);
}

static DirList g_parser_dirs;
static DirList g_query_dirs;

static void init_search_dirs(void) {
    memset(&g_parser_dirs, 0, sizeof(g_parser_dirs));
    memset(&g_query_dirs, 0, sizeof(g_query_dirs));

    const char *home = getenv("HOME");
    const char *xdg = getenv("XDG_DATA_HOME");

    /* 1. User overrides */
    dirlist_add_colon_env(&g_parser_dirs, getenv("DEW_TS_PARSERS"));
    dirlist_add_colon_env(&g_query_dirs, getenv("DEW_TS_QUERIES"));

    /* 2. dew's own parser/query dirs */
    if (xdg && xdg[0]) {
        dirlist_add_join(&g_parser_dirs, xdg, "dew/parsers");
        dirlist_add_join(&g_query_dirs, xdg, "dew/queries");
    }
    if (home && home[0]) {
        dirlist_add_join(&g_parser_dirs, home, ".local/share/dew/parsers");
        dirlist_add_join(&g_query_dirs, home, ".local/share/dew/queries");
    }

    /* 3. Neovim user parser & query dirs (default) */
    char nvim_roots[2][MAX_PATH_LEN];
    int nroots = 0;
    if (xdg && xdg[0] && strlen(xdg) + 8 < MAX_PATH_LEN) {
        snprintf(nvim_roots[nroots++], MAX_PATH_LEN, "%s/nvim", xdg);
    }
    if (home && home[0] && strlen(home) + 20 < MAX_PATH_LEN) {
        snprintf(nvim_roots[nroots++], MAX_PATH_LEN, "%s/.local/share/nvim", home);
    }
    for (int i = 0; i < nroots; i++) {
        dirlist_add_join(&g_parser_dirs, nvim_roots[i], "site/parser");
        dirlist_add_join(&g_parser_dirs, nvim_roots[i], "lazy/nvim-treesitter/parser");
        dirlist_scan_nvim_packs(&g_parser_dirs, nvim_roots[i], "parser");

        dirlist_add_join(&g_query_dirs, nvim_roots[i], "site/queries");
        dirlist_add_join(&g_query_dirs, nvim_roots[i], "lazy/nvim-treesitter/queries");
        dirlist_add_join(&g_query_dirs, nvim_roots[i], "lazy/nvim-treesitter/runtime/queries");
        dirlist_scan_nvim_packs(&g_query_dirs, nvim_roots[i], "queries");
        dirlist_scan_nvim_packs(&g_query_dirs, nvim_roots[i], "runtime/queries");
    }

    /* 4. System Neovim bundled parsers & queries */
    dirlist_add(&g_parser_dirs, "/usr/lib/nvim/parser");
    dirlist_add(&g_parser_dirs, "/usr/local/lib/nvim/parser");
    dirlist_add(&g_parser_dirs, "/opt/homebrew/lib/nvim/parser");
    dirlist_add(&g_parser_dirs, "/usr/share/nvim/runtime/parser");

    dirlist_add(&g_query_dirs, "/usr/share/nvim/runtime/queries");
    dirlist_add(&g_query_dirs, "/usr/local/share/nvim/runtime/queries");
    dirlist_add(&g_query_dirs, "/opt/homebrew/share/nvim/runtime/queries");
}

/* =========================================================================
 * Cached Language Grammars & Highlight Queries
 * ========================================================================= */

#define MAX_LANGS 64

typedef struct {
    char name[64];
    char so_path[MAX_PATH_LEN];
    void *dl;
    const TSLanguage *lang;
    TSQuery *hl_query;
    bool tried_load;
} LoadedLang;

static LoadedLang g_langs[MAX_LANGS];
static int g_lang_count = 0;

static char *read_entire_file(const char *path, size_t *out_len, int64_t *out_mtime) {
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return NULL;
    if (st.st_size > 8 * 1024 * 1024) return NULL; /* cap at 8MB */
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t sz = (size_t)st.st_size;
    char *buf = (char *)malloc(sz + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t nread = fread(buf, 1, sz, f);
    fclose(f);
    buf[nread] = '\0';
    if (out_len) *out_len = nread;
    if (out_mtime) *out_mtime = (int64_t)st.st_mtime;
    return buf;
}

static bool is_safe_lang_name(const char *lang) {
    if (!lang || !lang[0] || strlen(lang) >= 48) return false;
    for (const char *p = lang; *p; p++) {
        if (!(isalnum((unsigned char)*p) || *p == '_' || *p == '-')) return false;
    }
    return true;
}

static char *find_and_read_query(const char *lang_name, size_t *out_len) {
    if (!is_safe_lang_name(lang_name)) return NULL;
    for (int i = 0; i < g_query_dirs.count; i++) {
        char qpath[MAX_PATH_LEN * 2];
        int n = snprintf(qpath, sizeof(qpath), "%s/%s/highlights.scm", g_query_dirs.dirs[i], lang_name);
        if (n <= 0 || (size_t)n >= sizeof(qpath)) continue;
        if (!file_exists(qpath)) continue;
        char *qsrc = read_entire_file(qpath, out_len, NULL);
        if (qsrc) return qsrc;
    }
    return NULL;
}

/* Recursively assemble highlights.scm resolving Neovim's "; inherits: parent1,parent2" headers. */
static void load_query_src_rec(const char *lang_name, StrBuf *dst,
                               char visited[16][64], int *visited_count, int depth) {
    if (depth > 6 || !is_safe_lang_name(lang_name)) return;
    for (int i = 0; i < *visited_count; i++) {
        if (strcmp(visited[i], lang_name) == 0) return;
    }
    if (*visited_count >= 16) return;
    snprintf(visited[(*visited_count)++], 64, "%s", lang_name);

    size_t qlen = 0;
    char *qsrc = find_and_read_query(lang_name, &qlen);
    if (!qsrc) return;

    /* Check first line for "; inherits: foo,bar" (or optional "(baz)") */
    const char *p = qsrc;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == ';') {
        p++;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "inherits:", 9) == 0) {
            p += 9;
            const char *eol = strchr(p, '\n');
            size_t line_len = eol ? (size_t)(eol - p) : strlen(p);
            size_t pos = 0;
            while (pos < line_len) {
                while (pos < line_len && (p[pos] == ' ' || p[pos] == '\t' || p[pos] == ',' || p[pos] == '(' || p[pos] == ')')) pos++;
                size_t start = pos;
                while (pos < line_len && p[pos] != ',' && p[pos] != ' ' && p[pos] != '\t' && p[pos] != '(' && p[pos] != ')' && p[pos] != '\r') pos++;
                size_t tok_len = pos - start;
                if (tok_len > 0 && tok_len < 48) {
                    char parent[64];
                    memcpy(parent, p + start, tok_len);
                    parent[tok_len] = '\0';
                    load_query_src_rec(parent, dst, visited, visited_count, depth + 1);
                }
            }
        }
    }

    sb_append_mem(dst, qsrc, qlen);
    sb_append_char(dst, '\n');
    free(qsrc);
}

static TSQuery *load_highlights_query(const char *lang_name, const TSLanguage *lang) {
    StrBuf combined;
    sb_init(&combined);
    char visited[16][64];
    int visited_count = 0;
    load_query_src_rec(lang_name, &combined, visited, &visited_count, 0);
    if (combined.len == 0) {
        sb_free(&combined);
        return NULL;
    }
    uint32_t err_off = 0, err_type = 0;
    TSQuery *q = g_ts.query_new(lang, combined.data, (uint32_t)combined.len, &err_off, &err_type);
    sb_free(&combined);
    if (q) return q;

    /* Fallback: if an inherited parent used a node not in this grammar, try just this language's own query. */
    size_t own_len = 0;
    char *own_src = find_and_read_query(lang_name, &own_len);
    if (!own_src) return NULL;
    q = g_ts.query_new(lang, own_src, (uint32_t)own_len, &err_off, &err_type);
    free(own_src);
    return q;
}

static LoadedLang *get_language(const char *lang_name) {
    if (!g_ts.loaded || !is_safe_lang_name(lang_name)) return NULL;
    for (int i = 0; i < g_lang_count; i++) {
        if (strcmp(g_langs[i].name, lang_name) == 0) {
            return g_langs[i].lang ? &g_langs[i] : NULL;
        }
    }
    if (g_lang_count >= MAX_LANGS) return NULL;

    LoadedLang *slot = &g_langs[g_lang_count++];
    memset(slot, 0, sizeof(*slot));
    snprintf(slot->name, sizeof(slot->name), "%s", lang_name);
    slot->tried_load = true;

    /* Symbol name: tree_sitter_<lang> with '-' replaced by '_' */
    char sym[128];
    snprintf(sym, sizeof(sym), "tree_sitter_%s", lang_name);
    for (char *p = sym; *p; p++) {
        if (*p == '-') *p = '_';
    }

    const char *exts[2] = { ".so", ".dylib" };
    for (int i = 0; i < g_parser_dirs.count; i++) {
        for (int e = 0; e < 2; e++) {
            char cand[MAX_PATH_LEN];
            snprintf(cand, sizeof(cand), "%s/%s%s", g_parser_dirs.dirs[i], lang_name, exts[e]);
            if (!file_exists(cand)) continue;
            void *dl = dlopen(cand, RTLD_NOW | RTLD_LOCAL);
            if (!dl) continue;
            TSLanguageFn fn = NULL;
            *(void **)(&fn) = dlsym(dl, sym);
            if (!fn) {
                dlclose(dl);
                continue;
            }
            const TSLanguage *tsl = fn();
            if (!tsl) {
                dlclose(dl);
                continue;
            }
            slot->dl = dl;
            slot->lang = tsl;
            snprintf(slot->so_path, sizeof(slot->so_path), "%s", cand);
            slot->hl_query = load_highlights_query(lang_name, tsl);
            return slot;
        }
    }
    return NULL;
}

/* =========================================================================
 * Minimal JSON Request Parser
 * ========================================================================= */

typedef struct {
    const char *s;
    size_t len;
    size_t pos;
} JsonScan;

static void js_skip_ws(JsonScan *j) {
    while (j->pos < j->len) {
        char c = j->s[j->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') j->pos++;
        else break;
    }
}

static char *js_parse_string(JsonScan *j, size_t *out_len) {
    js_skip_ws(j);
    if (j->pos >= j->len || j->s[j->pos] != '"') return NULL;
    j->pos++;
    StrBuf sb;
    sb_init(&sb);
    while (j->pos < j->len) {
        char c = j->s[j->pos++];
        if (c == '"') {
            if (out_len) *out_len = sb.len;
            return sb.data;
        }
        if (c == '\\' && j->pos < j->len) {
            char e = j->s[j->pos++];
            switch (e) {
                case '"':  sb_append_char(&sb, '"'); break;
                case '\\': sb_append_char(&sb, '\\'); break;
                case '/':  sb_append_char(&sb, '/'); break;
                case 'b':  sb_append_char(&sb, '\b'); break;
                case 'f':  sb_append_char(&sb, '\f'); break;
                case 'n':  sb_append_char(&sb, '\n'); break;
                case 'r':  sb_append_char(&sb, '\r'); break;
                case 't':  sb_append_char(&sb, '\t'); break;
                case 'u': {
                    if (j->pos + 4 <= j->len) {
                        char hex[5];
                        memcpy(hex, j->s + j->pos, 4);
                        hex[4] = '\0';
                        j->pos += 4;
                        unsigned cp = (unsigned)strtoul(hex, NULL, 16);
                        if (cp < 0x80) {
                            sb_append_char(&sb, (char)cp);
                        } else if (cp < 0x800) {
                            sb_append_char(&sb, (char)(0xC0 | (cp >> 6)));
                            sb_append_char(&sb, (char)(0x80 | (cp & 0x3F)));
                        } else {
                            sb_append_char(&sb, (char)(0xE0 | (cp >> 12)));
                            sb_append_char(&sb, (char)(0x80 | ((cp >> 6) & 0x3F)));
                            sb_append_char(&sb, (char)(0x80 | (cp & 0x3F)));
                        }
                    }
                    break;
                }
                default: sb_append_char(&sb, e); break;
            }
        } else {
            sb_append_char(&sb, c);
        }
    }
    sb_free(&sb);
    return NULL;
}

static bool js_parse_i64(JsonScan *j, int64_t *out) {
    js_skip_ws(j);
    if (j->pos >= j->len) return false;
    char *end = NULL;
    long long v = strtoll(j->s + j->pos, &end, 10);
    if (!end || end == j->s + j->pos) return false;
    j->pos = (size_t)(end - j->s);
    *out = (int64_t)v;
    return true;
}

static bool js_parse_bool(JsonScan *j, bool *out) {
    js_skip_ws(j);
    if (j->pos + 4 <= j->len && memcmp(j->s + j->pos, "true", 4) == 0) {
        j->pos += 4;
        *out = true;
        return true;
    }
    if (j->pos + 5 <= j->len && memcmp(j->s + j->pos, "false", 5) == 0) {
        j->pos += 5;
        *out = false;
        return true;
    }
    return false;
}

static void js_skip_value(JsonScan *j) {
    js_skip_ws(j);
    if (j->pos >= j->len) return;
    char c = j->s[j->pos];
    if (c == '"') {
        char *tmp = js_parse_string(j, NULL);
        free(tmp);
    } else if (c == '{' || c == '[') {
        char open = c, close = (c == '{') ? '}' : ']';
        int depth = 1;
        j->pos++;
        while (j->pos < j->len && depth > 0) {
            char ch = j->s[j->pos++];
            if (ch == '"') {
                while (j->pos < j->len) {
                    char sc = j->s[j->pos++];
                    if (sc == '\\' && j->pos < j->len) j->pos++;
                    else if (sc == '"') break;
                }
            } else if (ch == open) depth++;
            else if (ch == close) depth--;
        }
    } else {
        while (j->pos < j->len) {
            char ch = j->s[j->pos];
            if (ch == ',' || ch == '}' || ch == ']' || ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') break;
            j->pos++;
        }
    }
}

typedef struct {
    int64_t id;
    char *op;
    char *path;
    char *lang;
    char *text;
    size_t text_len;
    bool has_text;
    bool want_ast;
    bool want_highlights;
    int64_t line;
    int64_t col;
} Request;

static void req_free(Request *r) {
    free(r->op);
    free(r->path);
    free(r->lang);
    free(r->text);
    memset(r, 0, sizeof(*r));
}

static bool parse_request(const char *line, size_t len, Request *r) {
    memset(r, 0, sizeof(*r));
    r->want_ast = true;
    r->want_highlights = false;
    JsonScan j = { line, len, 0 };
    js_skip_ws(&j);
    if (j.pos >= j.len || j.s[j.pos] != '{') return false;
    j.pos++;
    while (j.pos < j.len) {
        js_skip_ws(&j);
        if (j.pos < j.len && j.s[j.pos] == '}') {
            j.pos++;
            return true;
        }
        char *key = js_parse_string(&j, NULL);
        if (!key) return false;
        js_skip_ws(&j);
        if (j.pos >= j.len || j.s[j.pos] != ':') {
            free(key);
            return false;
        }
        j.pos++;
        if (strcmp(key, "id") == 0) {
            js_parse_i64(&j, &r->id);
        } else if (strcmp(key, "op") == 0) {
            free(r->op);
            r->op = js_parse_string(&j, NULL);
        } else if (strcmp(key, "path") == 0) {
            free(r->path);
            r->path = js_parse_string(&j, NULL);
        } else if (strcmp(key, "lang") == 0) {
            free(r->lang);
            r->lang = js_parse_string(&j, NULL);
        } else if (strcmp(key, "text") == 0) {
            free(r->text);
            r->text = js_parse_string(&j, &r->text_len);
            if (r->text) r->has_text = true;
        } else if (strcmp(key, "want_ast") == 0) {
            js_parse_bool(&j, &r->want_ast);
        } else if (strcmp(key, "want_highlights") == 0) {
            js_parse_bool(&j, &r->want_highlights);
        } else if (strcmp(key, "line") == 0) {
            js_parse_i64(&j, &r->line);
        } else if (strcmp(key, "col") == 0) {
            js_parse_i64(&j, &r->col);
        } else {
            js_skip_value(&j);
        }
        free(key);
        js_skip_ws(&j);
        if (j.pos < j.len && j.s[j.pos] == ',') j.pos++;
    }
    return false;
}

/* =========================================================================
 * AST Extraction Helpers
 * ========================================================================= */

static bool str_contains(const char *hay, const char *needle) {
    return hay && needle && strstr(hay, needle) != NULL;
}

static bool is_ident_kind(const char *kind) {
    return strcmp(kind, "identifier") == 0 ||
           strcmp(kind, "type_identifier") == 0 ||
           strcmp(kind, "field_identifier") == 0 ||
           strcmp(kind, "property_identifier") == 0 ||
           strcmp(kind, "shorthand_property_identifier") == 0 ||
           strcmp(kind, "shorthand_property_identifier_pattern") == 0 ||
           strcmp(kind, "primitive_type") == 0 ||
           strcmp(kind, "namespace_identifier") == 0 ||
           strcmp(kind, "package_identifier") == 0 ||
           strcmp(kind, "sym_lit") == 0 ||
           strcmp(kind, "word") == 0;
}

static void slice_node_text(TSNode node, const char *src, size_t src_len, char *out, size_t out_cap);

static bool is_clojure_def_head(const char *head) {
    return strcmp(head, "defn") == 0 || strcmp(head, "defn-") == 0 ||
           strcmp(head, "def") == 0 || strcmp(head, "defmacro") == 0 ||
           strcmp(head, "defonce") == 0 || strcmp(head, "defprotocol") == 0 ||
           strcmp(head, "defrecord") == 0 || strcmp(head, "deftype") == 0 ||
           strcmp(head, "defmulti") == 0 || strcmp(head, "ns") == 0;
}

static bool extract_clojure_decl_name(TSNode node, const char *src, size_t src_len,
                                      char *out, size_t out_cap) {
    uint32_t nc = g_ts.node_named_child_count(node);
    if (nc < 2) return false;
    TSNode first = g_ts.node_named_child(node, 0);
    if (strcmp(g_ts.node_type(first), "sym_lit") != 0) return false;
    char head[64];
    slice_node_text(first, src, src_len, head, sizeof(head));
    if (!is_clojure_def_head(head)) return false;
    TSNode second = g_ts.node_named_child(node, 1);
    if (strcmp(g_ts.node_type(second), "sym_lit") != 0) return false;
    slice_node_text(second, src, src_len, out, out_cap);
    return out[0] != '\0';
}

static bool is_decl_kind(const char *kind) {
    return str_contains(kind, "definition") ||
           str_contains(kind, "declaration") ||
           strcmp(kind, "struct_specifier") == 0 ||
           strcmp(kind, "enum_specifier") == 0 ||
           strcmp(kind, "union_specifier") == 0 ||
           strcmp(kind, "struct_item") == 0 ||
           strcmp(kind, "enum_item") == 0 ||
           strcmp(kind, "trait_item") == 0 ||
           strcmp(kind, "impl_item") == 0 ||
           strcmp(kind, "function_item") == 0 ||
           strcmp(kind, "const_item") == 0 ||
           strcmp(kind, "static_item") == 0 ||
           strcmp(kind, "type_item") == 0 ||
           strcmp(kind, "mod_item") == 0 ||
           strcmp(kind, "type_spec") == 0 ||
           strcmp(kind, "method_declaration") == 0 ||
           strcmp(kind, "class_declaration") == 0 ||
           strcmp(kind, "interface_declaration") == 0 ||
           strcmp(kind, "type_alias_declaration") == 0 ||
           strcmp(kind, "function_statement") == 0 ||
           strcmp(kind, "local_function") == 0;
}

static bool is_ref_kind(const char *kind) {
    return is_ident_kind(kind) ||
           strcmp(kind, "call_expression") == 0 ||
           strcmp(kind, "function_call") == 0 ||
           strcmp(kind, "call") == 0;
}

static void slice_node_text(TSNode node, const char *src, size_t src_len, char *out, size_t out_cap) {
    out[0] = '\0';
    if (g_ts.node_is_null(node)) return;
    uint32_t s = g_ts.node_start_byte(node);
    uint32_t e = g_ts.node_end_byte(node);
    if (s >= src_len || e <= s) return;
    if (e > src_len) e = (uint32_t)src_len;
    size_t n = (size_t)(e - s);
    if (n >= out_cap) n = out_cap - 1;
    size_t j = 0;
    for (size_t i = 0; i < n; i++) {
        char c = src[s + i];
        if (c == '\n' || c == '\r') break;
        out[j++] = c;
    }
    out[j] = '\0';
}

/* Drill down through declarator wrappers (e.g. C pointer_declarator -> function_declarator -> identifier). */
static TSNode unwrap_name_node(TSNode n, int depth) {
    if (g_ts.node_is_null(n) || depth > 6) return n;
    const char *k = g_ts.node_type(n);
    if (is_ident_kind(k)) return n;

    TSNode sub = g_ts.node_child_by_field_name(n, "name", 4);
    if (!g_ts.node_is_null(sub)) return unwrap_name_node(sub, depth + 1);

    sub = g_ts.node_child_by_field_name(n, "declarator", 10);
    if (!g_ts.node_is_null(sub)) return unwrap_name_node(sub, depth + 1);

    sub = g_ts.node_child_by_field_name(n, "function", 8);
    if (!g_ts.node_is_null(sub)) return unwrap_name_node(sub, depth + 1);

    sub = g_ts.node_child_by_field_name(n, "field", 5);
    if (!g_ts.node_is_null(sub)) return unwrap_name_node(sub, depth + 1);

    uint32_t nc = g_ts.node_named_child_count(n);
    for (uint32_t i = 0; i < nc && i < 6; i++) {
        TSNode ch = g_ts.node_named_child(n, i);
        const char *ck = g_ts.node_type(ch);
        if (is_ident_kind(ck)) return ch;
    }
    return n;
}

static void strip_delims_inplace(char *s) {
    size_t n = strlen(s);
    if (n >= 2 && ((s[0] == '"' && s[n - 1] == '"') ||
                   (s[0] == '\'' && s[n - 1] == '\'') ||
                   (s[0] == '`' && s[n - 1] == '`') ||
                   (s[0] == '<' && s[n - 1] == '>'))) {
        memmove(s, s + 1, n - 2);
        s[n - 2] = '\0';
    }
}

static bool is_import_kind(const char *kind) {
    return str_contains(kind, "import") ||
           str_contains(kind, "include") ||
           strcmp(kind, "use_declaration") == 0;
}

static bool is_call_kind(const char *kind) {
    return strcmp(kind, "call_expression") == 0 ||
           strcmp(kind, "function_call") == 0 ||
           strcmp(kind, "method_invocation") == 0 ||
           strcmp(kind, "call") == 0;
}

static void extract_node_name(TSNode node, const char *kind, const char *src, size_t src_len,
                              char *out, size_t out_cap) {
    out[0] = '\0';
    if (is_ident_kind(kind)) {
        slice_node_text(node, src, src_len, out, out_cap);
        return;
    }
    if (is_import_kind(kind)) {
        const char *imp_fields[] = { "source", "module_name", "path", "argument", "name", NULL };
        for (int i = 0; imp_fields[i]; i++) {
            TSNode ch = g_ts.node_child_by_field_name(node, imp_fields[i], (uint32_t)strlen(imp_fields[i]));
            if (!g_ts.node_is_null(ch)) {
                slice_node_text(ch, src, src_len, out, out_cap);
                strip_delims_inplace(out);
                if (out[0]) return;
            }
        }
        uint32_t nc = g_ts.node_named_child_count(node);
        for (uint32_t i = 0; i < nc && i < 4; i++) {
            TSNode ch = g_ts.node_named_child(node, i);
            const char *ck = g_ts.node_type(ch);
            if (is_ident_kind(ck) || str_contains(ck, "string") ||
                strcmp(ck, "dotted_name") == 0 || strcmp(ck, "scoped_identifier") == 0 ||
                strcmp(ck, "aliased_import") == 0) {
                slice_node_text(ch, src, src_len, out, out_cap);
                strip_delims_inplace(out);
                if (out[0]) return;
            }
        }
        return;
    }
    if (is_call_kind(kind)) {
        TSNode fn = g_ts.node_child_by_field_name(node, "function", 8);
        if (g_ts.node_is_null(fn)) {
            fn = g_ts.node_child_by_field_name(node, "name", 4);
        }
        if (!g_ts.node_is_null(fn)) {
            slice_node_text(fn, src, src_len, out, out_cap);
            if (out[0]) return;
        }
    }
    const char *fields[] = { "name", "declarator", "function", "type", "key", "field", NULL };
    for (int i = 0; fields[i]; i++) {
        TSNode ch = g_ts.node_child_by_field_name(node, fields[i], (uint32_t)strlen(fields[i]));
        if (!g_ts.node_is_null(ch)) {
            TSNode leaf = unwrap_name_node(ch, 0);
            slice_node_text(leaf, src, src_len, out, out_cap);
            if (out[0]) return;
        }
    }
    if (is_decl_kind(kind)) {
        uint32_t nc = g_ts.node_named_child_count(node);
        for (uint32_t i = 0; i < nc && i < 4; i++) {
            TSNode ch = g_ts.node_named_child(node, i);
            if (is_ident_kind(g_ts.node_type(ch))) {
                slice_node_text(ch, src, src_len, out, out_cap);
                return;
            }
        }
    }
}

/* =========================================================================
 * Semantic Hashing (sig_hash / body_hash) & Leading Doc Comment Extraction
 * ========================================================================= */

static uint64_t fnv1a_byte(uint64_t h, unsigned char c) {
    h ^= (uint64_t)c;
    h *= 1099511628211ULL;
    return h;
}

static void fnv1a_norm_slice(const char *src, size_t start, size_t end,
                             uint64_t *h, bool *prev_ws, bool *has_tok) {
    for (size_t i = start; i < end; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (*has_tok) *prev_ws = true;
            continue;
        }
        if (*prev_ws) {
            *h = fnv1a_byte(*h, ' ');
            *prev_ws = false;
        }
        *h = fnv1a_byte(*h, c);
        *has_tok = true;
    }
}

/* Recursively hash leaf tokens in [range_s, range_e), skipping comments and normalizing whitespace. */
static void hash_node_rec(TSNode node, const char *src, size_t src_len,
                          uint32_t range_s, uint32_t range_e,
                          uint64_t *h, bool *prev_ws, bool *has_tok, int depth) {
    if (g_ts.node_is_null(node) || depth > 96) return;
    uint32_t ns = g_ts.node_start_byte(node);
    uint32_t ne = g_ts.node_end_byte(node);
    if (ne <= range_s || ns >= range_e) return;

    const char *k = g_ts.node_type(node);
    if (str_contains(k, "comment")) return;

    uint32_t cc = g_ts.node_child_count(node);
    if (cc == 0) {
        size_t s = ns < range_s ? range_s : ns;
        size_t e = ne > range_e ? range_e : ne;
        if (e > src_len) e = src_len;
        if (e > s) fnv1a_norm_slice(src, s, e, h, prev_ws, has_tok);
        return;
    }
    for (uint32_t i = 0; i < cc; i++) {
        hash_node_rec(g_ts.node_child(node, i), src, src_len, range_s, range_e, h, prev_ws, has_tok, depth + 1);
    }
}

static void format_hash_hex(uint64_t h, bool has_tok, char out[20]) {
    if (!has_tok) {
        out[0] = '\0';
        return;
    }
    snprintf(out, 20, "%016llx", (unsigned long long)h);
}

static bool is_body_kind(const char *kind) {
    return strcmp(kind, "compound_statement") == 0 ||
           strcmp(kind, "block") == 0 ||
           strcmp(kind, "statement_block") == 0 ||
           strcmp(kind, "field_declaration_list") == 0 ||
           strcmp(kind, "declaration_list") == 0 ||
           strcmp(kind, "enum_variant_list") == 0 ||
           strcmp(kind, "enumerator_list") == 0 ||
           strcmp(kind, "class_body") == 0 ||
           strcmp(kind, "interface_body") == 0 ||
           strcmp(kind, "object_type") == 0;
}

static TSNode find_decl_body_node(TSNode node) {
    TSNode body = g_ts.node_child_by_field_name(node, "body", 4);
    if (!g_ts.node_is_null(body)) return body;
    uint32_t nc = g_ts.node_named_child_count(node);
    for (uint32_t i = nc; i > 0; i--) {
        TSNode ch = g_ts.node_named_child(node, i - 1);
        if (is_body_kind(g_ts.node_type(ch))) return ch;
    }
    TSNode null_node;
    memset(&null_node, 0, sizeof(null_node));
    return null_node;
}

static void compute_decl_hashes(TSNode node, const char *src, size_t src_len,
                                char sig_out[20], char body_out[20]) {
    sig_out[0] = '\0';
    body_out[0] = '\0';
    uint32_t ns = g_ts.node_start_byte(node);
    uint32_t ne = g_ts.node_end_byte(node);
    if (ne > src_len) ne = (uint32_t)src_len;
    if (ne <= ns) return;

    TSNode body = find_decl_body_node(node);
    if (!g_ts.node_is_null(body)) {
        uint32_t bs = g_ts.node_start_byte(body);
        uint32_t be = g_ts.node_end_byte(body);
        if (bs > ns && bs < ne) {
            uint64_t sh = 14695981039346656037ULL;
            bool sws = false, stok = false;
            hash_node_rec(node, src, src_len, ns, bs, &sh, &sws, &stok, 0);
            format_hash_hex(sh, stok, sig_out);
        }
        if (be > bs && be <= ne) {
            uint64_t bh = 14695981039346656037ULL;
            bool bws = false, btok = false;
            hash_node_rec(body, src, src_len, bs, be, &bh, &bws, &btok, 0);
            format_hash_hex(bh, btok, body_out);
        }
        return;
    }
    uint64_t sh = 14695981039346656037ULL;
    bool sws = false, stok = false;
    hash_node_rec(node, src, src_len, ns, ne, &sh, &sws, &stok, 0);
    format_hash_hex(sh, stok, sig_out);
}

static void clean_comment_append(const char *raw, size_t len, char *out, size_t *out_len, size_t out_cap) {
    size_t i = 0;
    while (i < len) {
        size_t line_start = i;
        while (i < len && raw[i] != '\n') i++;
        size_t line_end = i;
        if (i < len && raw[i] == '\n') i++;
        while (line_start < line_end && (raw[line_start] == ' ' || raw[line_start] == '\t' || raw[line_start] == '\r')) line_start++;
        while (line_end > line_start && (raw[line_end - 1] == ' ' || raw[line_end - 1] == '\t' || raw[line_end - 1] == '\r')) line_end--;
        if (line_start + 2 <= line_end && raw[line_start] == '/' && raw[line_start + 1] == '/') {
            line_start += 2;
            while (line_start < line_end && raw[line_start] == '/') line_start++;
        } else if (line_start + 2 <= line_end && raw[line_start] == '/' && raw[line_start + 1] == '*') {
            line_start += 2;
            while (line_start < line_end && raw[line_start] == '*') line_start++;
        } else if (line_start < line_end && (raw[line_start] == '#' || raw[line_start] == '*')) {
            line_start += 1;
        } else if (line_start + 2 <= line_end && raw[line_start] == '-' && raw[line_start + 1] == '-') {
            line_start += 2;
        }
        if (line_end >= line_start + 2 && raw[line_end - 2] == '*' && raw[line_end - 1] == '/') {
            line_end -= 2;
        }
        while (line_start < line_end && (raw[line_start] == ' ' || raw[line_start] == '\t')) line_start++;
        while (line_end > line_start && (raw[line_end - 1] == ' ' || raw[line_end - 1] == '\t')) line_end--;
        if (line_end <= line_start) continue;
        if (*out_len > 0 && *out_len + 1 < out_cap) out[(*out_len)++] = ' ';
        size_t copy_n = line_end - line_start;
        if (*out_len + copy_n >= out_cap) copy_n = out_cap - 1 - *out_len;
        if (copy_n > 0) {
            memcpy(out + *out_len, raw + line_start, copy_n);
            *out_len += copy_n;
            out[*out_len] = '\0';
        }
        if (*out_len + 1 >= out_cap) break;
    }
}

static void extract_leading_doc(TSNode node, const char *src, size_t src_len,
                                char *doc_out, size_t doc_cap, int64_t *doc_sl_out) {
    doc_out[0] = '\0';
    *doc_sl_out = 0;
    TSNode comments[16];
    int ccount = 0;
    uint32_t expected_row = g_ts.node_start_point(node).row;
    TSNode prev = g_ts.node_prev_sibling(node);
    while (!g_ts.node_is_null(prev) && ccount < 16) {
        const char *pk = g_ts.node_type(prev);
        if (!str_contains(pk, "comment")) break;
        TSPoint ep = g_ts.node_end_point(prev);
        if (ep.row + 1 < expected_row) break;
        comments[ccount++] = prev;
        expected_row = g_ts.node_start_point(prev).row;
        prev = g_ts.node_prev_sibling(prev);
    }
    if (ccount == 0) return;
    *doc_sl_out = (int64_t)g_ts.node_start_point(comments[ccount - 1]).row + 1;
    size_t out_len = 0;
    for (int i = ccount - 1; i >= 0; i--) {
        uint32_t s = g_ts.node_start_byte(comments[i]);
        uint32_t e = g_ts.node_end_byte(comments[i]);
        if (e > src_len) e = (uint32_t)src_len;
        if (e > s) clean_comment_append(src + s, (size_t)(e - s), doc_out, &out_len, doc_cap);
    }
}

typedef struct {
    StrBuf *sb;
    const char *src;
    size_t src_len;
    int next_id;
    int emitted;
    int max_nodes;
} AstEmitCtx;

static void emit_ast_rec(AstEmitCtx *ctx, TSNode node, int parent_id, int depth) {
    if (g_ts.node_is_null(node) || ctx->emitted >= ctx->max_nodes || depth > 96) return;

    int my_id = parent_id;
    if (g_ts.node_is_named(node)) {
        my_id = ++ctx->next_id;
        const char *kind = g_ts.node_type(node);
        TSPoint sp = g_ts.node_start_point(node);
        TSPoint ep = g_ts.node_end_point(node);

        char name[128];
        int is_decl = 0;
        if (strcmp(kind, "list_lit") == 0 &&
            extract_clojure_decl_name(node, ctx->src, ctx->src_len, name, sizeof(name))) {
            is_decl = 1;
        } else {
            extract_node_name(node, kind, ctx->src, ctx->src_len, name, sizeof(name));
            is_decl = (is_decl_kind(kind) && name[0] != '\0') ? 1 : 0;
        }
        int is_ref = (!is_decl && is_ref_kind(kind) && name[0] != '\0') ? 1 : 0;

        char sig_hash[20];
        char body_hash[20];
        char doc_buf[400];
        int64_t doc_sl = 0;
        sig_hash[0] = '\0';
        body_hash[0] = '\0';
        doc_buf[0] = '\0';
        if (is_decl) {
            compute_decl_hashes(node, ctx->src, ctx->src_len, sig_hash, body_hash);
            extract_leading_doc(node, ctx->src, ctx->src_len, doc_buf, sizeof(doc_buf), &doc_sl);
        }

        if (ctx->emitted > 0) sb_append_char(ctx->sb, ',');
        sb_append(ctx->sb, "{\"id\":");
        sb_append_i64(ctx->sb, my_id);
        sb_append(ctx->sb, ",\"parent\":");
        sb_append_i64(ctx->sb, parent_id);
        sb_append(ctx->sb, ",\"kind\":");
        sb_append_json_cstr(ctx->sb, kind);
        sb_append(ctx->sb, ",\"name\":");
        sb_append_json_cstr(ctx->sb, name);
        sb_append(ctx->sb, ",\"sl\":");
        sb_append_i64(ctx->sb, (int64_t)sp.row + 1);
        sb_append(ctx->sb, ",\"sc\":");
        sb_append_i64(ctx->sb, (int64_t)sp.column);
        sb_append(ctx->sb, ",\"el\":");
        sb_append_i64(ctx->sb, (int64_t)ep.row + 1);
        sb_append(ctx->sb, ",\"ec\":");
        sb_append_i64(ctx->sb, (int64_t)ep.column);
        sb_append(ctx->sb, ",\"decl\":");
        sb_append_i64(ctx->sb, is_decl);
        sb_append(ctx->sb, ",\"ref\":");
        sb_append_i64(ctx->sb, is_ref);
        if (sig_hash[0]) {
            sb_append(ctx->sb, ",\"sh\":");
            sb_append_json_cstr(ctx->sb, sig_hash);
        }
        if (body_hash[0]) {
            sb_append(ctx->sb, ",\"bh\":");
            sb_append_json_cstr(ctx->sb, body_hash);
        }
        if (doc_buf[0]) {
            sb_append(ctx->sb, ",\"doc\":");
            sb_append_json_cstr(ctx->sb, doc_buf);
        }
        if (doc_sl > 0) {
            sb_append(ctx->sb, ",\"doc_sl\":");
            sb_append_i64(ctx->sb, doc_sl);
        }
        sb_append_char(ctx->sb, '}');
        ctx->emitted++;
    }

    uint32_t nc = g_ts.node_named_child_count(node);
    for (uint32_t i = 0; i < nc && ctx->emitted < ctx->max_nodes; i++) {
        emit_ast_rec(ctx, g_ts.node_named_child(node, i), my_id, depth + 1);
    }
}

/* =========================================================================
 * Polyglot Variable Lifecycle Extraction (init / assign / field_assign)
 * ========================================================================= */

static bool is_scope_boundary_kind(const char *kind) {
    return strcmp(kind, "function_definition") == 0 ||
           strcmp(kind, "function_item") == 0 ||
           strcmp(kind, "function_declaration") == 0 ||
           strcmp(kind, "method_declaration") == 0 ||
           strcmp(kind, "method_definition") == 0 ||
           strcmp(kind, "arrow_function") == 0 ||
           strcmp(kind, "function_expression") == 0 ||
           strcmp(kind, "closure_expression") == 0 ||
           strcmp(kind, "lambda") == 0 ||
           strcmp(kind, "func_literal") == 0;
}

static bool is_member_lhs_kind(const char *kind) {
    return strcmp(kind, "field_expression") == 0 ||
           strcmp(kind, "member_expression") == 0 ||
           strcmp(kind, "attribute") == 0 ||
           strcmp(kind, "subscript_expression") == 0 ||
           strcmp(kind, "index_expression") == 0 ||
           strcmp(kind, "selector_expression") == 0 ||
           strcmp(kind, "dot_index_expression") == 0 ||
           strcmp(kind, "bracket_index_expression") == 0 ||
           strcmp(kind, "field_access") == 0 ||
           strcmp(kind, "array_access") == 0;
}

static bool is_assign_node_kind(const char *kind) {
    return strcmp(kind, "assignment_expression") == 0 ||
           strcmp(kind, "augmented_assignment") == 0 ||
           strcmp(kind, "augmented_assignment_expression") == 0 ||
           strcmp(kind, "compound_assignment_expr") == 0 ||
           strcmp(kind, "assignment") == 0 ||
           strcmp(kind, "assignment_statement") == 0 ||
           strcmp(kind, "update_expression") == 0 ||
           strcmp(kind, "inc_statement") == 0 ||
           strcmp(kind, "dec_statement") == 0;
}

static bool is_init_node_kind(const char *kind) {
    return strcmp(kind, "init_declarator") == 0 ||
           strcmp(kind, "let_declaration") == 0 ||
           strcmp(kind, "variable_declarator") == 0 ||
           strcmp(kind, "short_var_declaration") == 0 ||
           strcmp(kind, "var_spec") == 0 ||
           strcmp(kind, "parameter_declaration") == 0 ||
           strcmp(kind, "formal_parameter") == 0 ||
           strcmp(kind, "typed_parameter") == 0 ||
           strcmp(kind, "default_parameter") == 0 ||
           strcmp(kind, "parameter") == 0;
}

static bool contains_function_declarator(TSNode node, int depth) {
    if (g_ts.node_is_null(node) || depth > 5) return false;
    if (strcmp(g_ts.node_type(node), "function_declarator") == 0) return true;
    uint32_t nc = g_ts.node_named_child_count(node);
    for (uint32_t i = 0; i < nc && i < 4; i++) {
        if (contains_function_declarator(g_ts.node_named_child(node, i), depth + 1)) return true;
    }
    return false;
}

/* Extract the root variable identifier from an assignment LHS, flagging whether it is a field/index mutation. */
static bool extract_lhs_target(TSNode lhs, const char *src, size_t src_len,
                               char *out, size_t out_cap, bool *is_field_out, int depth) {
    out[0] = '\0';
    if (g_ts.node_is_null(lhs) || depth > 8) return false;
    const char *k = g_ts.node_type(lhs);
    if (strcmp(k, "identifier") == 0 || strcmp(k, "variable_name") == 0) {
        slice_node_text(lhs, src, src_len, out, out_cap);
        return out[0] != '\0';
    }
    if (is_member_lhs_kind(k)) {
        *is_field_out = true;
        const char *base_fields[] = { "argument", "object", "operand", "value", "table", "array", NULL };
        for (int i = 0; base_fields[i]; i++) {
            TSNode b = g_ts.node_child_by_field_name(lhs, base_fields[i], (uint32_t)strlen(base_fields[i]));
            if (!g_ts.node_is_null(b)) {
                return extract_lhs_target(b, src, src_len, out, out_cap, is_field_out, depth + 1);
            }
        }
        if (g_ts.node_named_child_count(lhs) > 0) {
            return extract_lhs_target(g_ts.node_named_child(lhs, 0), src, src_len, out, out_cap, is_field_out, depth + 1);
        }
        return false;
    }
    /* Pointer dereference (*p = 1) or parenthesized expr ((x) = 1) or expression_list (a, b = ...) */
    if (strcmp(k, "pointer_expression") == 0 || strcmp(k, "unary_expression") == 0 ||
        strcmp(k, "parenthesized_expression") == 0 || strcmp(k, "dereference_expression") == 0) {
        TSNode arg = g_ts.node_child_by_field_name(lhs, "argument", 8);
        if (!g_ts.node_is_null(arg)) {
            return extract_lhs_target(arg, src, src_len, out, out_cap, is_field_out, depth + 1);
        }
        if (g_ts.node_named_child_count(lhs) > 0) {
            return extract_lhs_target(g_ts.node_named_child(lhs, 0), src, src_len, out, out_cap, is_field_out, depth + 1);
        }
    }
    if (strcmp(k, "expression_list") == 0 || strcmp(k, "variable_list") == 0) {
        if (g_ts.node_named_child_count(lhs) > 0) {
            return extract_lhs_target(g_ts.node_named_child(lhs, 0), src, src_len, out, out_cap, is_field_out, depth + 1);
        }
    }
    return false;
}

static bool extract_init_var_name(TSNode node, const char *kind, const char *src, size_t src_len,
                                  char *out, size_t out_cap) {
    out[0] = '\0';
    const char *fields[] = { "declarator", "pattern", "name", "left", NULL };
    for (int i = 0; fields[i]; i++) {
        TSNode ch = g_ts.node_child_by_field_name(node, fields[i], (uint32_t)strlen(fields[i]));
        if (!g_ts.node_is_null(ch)) {
            if (contains_function_declarator(ch, 0)) return false;
            TSNode leaf = unwrap_name_node(ch, 0);
            if (!g_ts.node_is_null(leaf) && strcmp(g_ts.node_type(leaf), "identifier") == 0) {
                slice_node_text(leaf, src, src_len, out, out_cap);
                return out[0] != '\0';
            }
        }
    }
    if (strcmp(kind, "parameter") == 0 || strcmp(kind, "typed_parameter") == 0) {
        uint32_t nc = g_ts.node_named_child_count(node);
        for (uint32_t i = 0; i < nc && i < 3; i++) {
            TSNode ch = g_ts.node_named_child(node, i);
            if (strcmp(g_ts.node_type(ch), "identifier") == 0) {
                slice_node_text(ch, src, src_len, out, out_cap);
                return out[0] != '\0';
            }
        }
    }
    return false;
}

typedef struct {
    StrBuf *sb;
    const char *src;
    size_t src_len;
    int next_scope;
    int emitted;
    int max_events;
} VarEmitCtx;

static void emit_var_event_json(VarEmitCtx *ctx, int scope_id, const char *name,
                                const char *ev_kind, TSPoint sp) {
    if (!name || !name[0] || ctx->emitted >= ctx->max_events) return;
    if (ctx->emitted > 0) sb_append_char(ctx->sb, ',');
    sb_append(ctx->sb, "{\"scope\":");
    sb_append_i64(ctx->sb, scope_id);
    sb_append(ctx->sb, ",\"name\":");
    sb_append_json_cstr(ctx->sb, name);
    sb_append(ctx->sb, ",\"kind\":");
    sb_append_json_cstr(ctx->sb, ev_kind);
    sb_append(ctx->sb, ",\"sl\":");
    sb_append_i64(ctx->sb, (int64_t)sp.row + 1);
    sb_append(ctx->sb, ",\"sc\":");
    sb_append_i64(ctx->sb, (int64_t)sp.column);
    sb_append_char(ctx->sb, '}');
    ctx->emitted++;
}

static void emit_var_events_rec(VarEmitCtx *ctx, TSNode node, int scope_id, int depth) {
    if (g_ts.node_is_null(node) || ctx->emitted >= ctx->max_events || depth > 96) return;

    int cur_scope = scope_id;
    if (g_ts.node_is_named(node)) {
        const char *kind = g_ts.node_type(node);
        if (is_scope_boundary_kind(kind)) {
            cur_scope = ++ctx->next_scope;
        }

        if (is_init_node_kind(kind)) {
            char vname[128];
            if (extract_init_var_name(node, kind, ctx->src, ctx->src_len, vname, sizeof(vname))) {
                emit_var_event_json(ctx, cur_scope, vname, "init", g_ts.node_start_point(node));
            }
        } else if (strcmp(kind, "declaration") == 0) {
            /* C/C++ uninitialized local declaration (e.g. `int x;`): only emit if declarator is NOT init_declarator or function_declarator */
            TSNode decl = g_ts.node_child_by_field_name(node, "declarator", 10);
            if (!g_ts.node_is_null(decl) &&
                strcmp(g_ts.node_type(decl), "init_declarator") != 0 &&
                !contains_function_declarator(decl, 0)) {
                TSNode leaf = unwrap_name_node(decl, 0);
                if (!g_ts.node_is_null(leaf) && strcmp(g_ts.node_type(leaf), "identifier") == 0) {
                    char vname[128];
                    slice_node_text(leaf, ctx->src, ctx->src_len, vname, sizeof(vname));
                    emit_var_event_json(ctx, cur_scope, vname, "init", g_ts.node_start_point(node));
                }
            }
        } else if (is_assign_node_kind(kind)) {
            TSNode lhs = g_ts.node_child_by_field_name(node, "left", 4);
            if (g_ts.node_is_null(lhs)) {
                lhs = g_ts.node_child_by_field_name(node, "argument", 8);
            }
            if (g_ts.node_is_null(lhs) && g_ts.node_named_child_count(node) > 0) {
                lhs = g_ts.node_named_child(node, 0);
            }
            if (!g_ts.node_is_null(lhs)) {
                char vname[128];
                bool is_field = false;
                if (extract_lhs_target(lhs, ctx->src, ctx->src_len, vname, sizeof(vname), &is_field, 0)) {
                    emit_var_event_json(ctx, cur_scope, vname,
                                        is_field ? "field_assign" : "assign",
                                        g_ts.node_start_point(node));
                }
            }
        }
    }

    uint32_t nc = g_ts.node_named_child_count(node);
    for (uint32_t i = 0; i < nc && ctx->emitted < ctx->max_events; i++) {
        emit_var_events_rec(ctx, g_ts.node_named_child(node, i), cur_scope, depth + 1);
    }
}

/* =========================================================================
 * Syntax Highlighting (highlights.scm query + generic AST leaf fallback)
 * ========================================================================= */

static const char *map_capture_to_cat(const char *cap, uint32_t len) {
    if (len == 0) return NULL;
    if (strncmp(cap, "comment", 7) == 0) return "comment";
    if (strncmp(cap, "string", 6) == 0 || strncmp(cap, "character", 9) == 0) return "string";
    if (strncmp(cap, "number", 6) == 0 || strncmp(cap, "float", 5) == 0 ||
        strncmp(cap, "boolean", 7) == 0) return "number";
    if (strncmp(cap, "keyword", 7) == 0 || strncmp(cap, "conditional", 11) == 0 ||
        strncmp(cap, "repeat", 6) == 0 || strncmp(cap, "include", 7) == 0 ||
        strncmp(cap, "exception", 9) == 0 || strncmp(cap, "storageclass", 12) == 0 ||
        strncmp(cap, "preproc", 7) == 0) return "keyword";
    if (strncmp(cap, "type", 4) == 0 || strncmp(cap, "constructor", 11) == 0 ||
        strncmp(cap, "namespace", 9) == 0 || strncmp(cap, "module", 6) == 0) return "type";
    if (strncmp(cap, "function", 8) == 0 || strncmp(cap, "method", 6) == 0) return "func";
    if (strncmp(cap, "constant", 8) == 0 || strncmp(cap, "attribute", 9) == 0 ||
        strncmp(cap, "macro", 5) == 0) return "effect";
    return NULL;
}

typedef struct {
    size_t *line_starts;
    size_t *line_lens;
    size_t line_count;
} LineIndex;

static void build_line_index(const char *src, size_t len, LineIndex *idx) {
    size_t cap = 64;
    idx->line_starts = (size_t *)malloc(cap * sizeof(size_t));
    idx->line_lens = (size_t *)malloc(cap * sizeof(size_t));
    idx->line_count = 0;

    size_t start = 0;
    for (size_t i = 0; i <= len; i++) {
        if (i == len || src[i] == '\n') {
            if (idx->line_count >= cap) {
                cap *= 2;
                idx->line_starts = (size_t *)realloc(idx->line_starts, cap * sizeof(size_t));
                idx->line_lens = (size_t *)realloc(idx->line_lens, cap * sizeof(size_t));
            }
            size_t llen = i - start;
            if (llen > 0 && src[start + llen - 1] == '\r') llen--;
            idx->line_starts[idx->line_count] = start;
            idx->line_lens[idx->line_count] = llen;
            idx->line_count++;
            start = i + 1;
        }
    }
}

static void free_line_index(LineIndex *idx) {
    free(idx->line_starts);
    free(idx->line_lens);
    idx->line_starts = idx->line_lens = NULL;
    idx->line_count = 0;
}

static void emit_hl_span_multiline(StrBuf *sb, int *emitted, int max_spans,
                                   const LineIndex *lidx, TSPoint sp, TSPoint ep,
                                   const char *cat) {
    if (!cat || *emitted >= max_spans) return;
    uint32_t r0 = sp.row;
    uint32_t r1 = ep.row;
    if (r0 >= lidx->line_count) return;
    if (r1 >= lidx->line_count) r1 = (uint32_t)(lidx->line_count - 1);

    for (uint32_t r = r0; r <= r1 && *emitted < max_spans; r++) {
        uint32_t c0 = (r == r0) ? sp.column : 0;
        uint32_t c1 = (r == r1) ? ep.column : (uint32_t)lidx->line_lens[r];
        if (c1 <= c0) continue;
        if (*emitted > 0) sb_append_char(sb, ',');
        sb_append(sb, "{\"l\":");
        sb_append_i64(sb, (int64_t)r);
        sb_append(sb, ",\"s\":");
        sb_append_i64(sb, (int64_t)c0);
        sb_append(sb, ",\"e\":");
        sb_append_i64(sb, (int64_t)c1);
        sb_append(sb, ",\"k\":");
        sb_append_json_cstr(sb, cat);
        sb_append_char(sb, '}');
        (*emitted)++;
    }
}

static const char *classify_fallback_leaf(TSNode node) {
    const char *k = g_ts.node_type(node);
    if (!g_ts.node_is_named(node)) {
        /* Anonymous keyword token (starts with ASCII letter) */
        if (isalpha((unsigned char)k[0])) return "keyword";
        return NULL;
    }
    if (str_contains(k, "comment")) return "comment";
    if (str_contains(k, "string") || str_contains(k, "char_literal") || str_contains(k, "escape")) return "string";
    if (str_contains(k, "number") || str_contains(k, "integer") || str_contains(k, "float") ||
        strcmp(k, "true") == 0 || strcmp(k, "false") == 0 || strcmp(k, "nil") == 0 ||
        strcmp(k, "null") == 0 || strcmp(k, "none") == 0) return "number";
    if (str_contains(k, "type")) return "type";
    if (str_contains(k, "preproc") || str_contains(k, "attribute") || str_contains(k, "macro")) return "effect";
    return NULL;
}

static void emit_fallback_hl_rec(StrBuf *sb, int *emitted, int max_spans,
                                 const LineIndex *lidx, TSNode node, int depth) {
    if (g_ts.node_is_null(node) || *emitted >= max_spans || depth > 96) return;
    const char *cat = classify_fallback_leaf(node);
    if (cat && (strcmp(cat, "comment") == 0 || strcmp(cat, "string") == 0 ||
                g_ts.node_child_count(node) == 0)) {
        emit_hl_span_multiline(sb, emitted, max_spans, lidx,
                               g_ts.node_start_point(node),
                               g_ts.node_end_point(node), cat);
        return;
    }
    uint32_t cc = g_ts.node_child_count(node);
    if (cc == 0) {
        if (cat) {
            emit_hl_span_multiline(sb, emitted, max_spans, lidx,
                                   g_ts.node_start_point(node),
                                   g_ts.node_end_point(node), cat);
        }
        return;
    }
    for (uint32_t i = 0; i < cc && *emitted < max_spans; i++) {
        emit_fallback_hl_rec(sb, emitted, max_spans, lidx, g_ts.node_child(node, i), depth + 1);
    }
}

/* =========================================================================
 * Request Handlers
 * ========================================================================= */

static void handle_status(StrBuf *out, int64_t id) {
    sb_append(out, "{\"id\":");
    sb_append_i64(out, id);
    sb_append(out, ",\"ok\":");
    sb_append(out, g_ts.loaded ? "true" : "false");
    sb_append(out, ",\"lib\":");
    sb_append_json_cstr(out, g_ts.lib_path);

    sb_append(out, ",\"parser_dirs\":[");
    int d_out = 0;
    for (int i = 0; i < g_parser_dirs.count; i++) {
        if (!dir_exists(g_parser_dirs.dirs[i])) continue;
        if (d_out++ > 0) sb_append_char(out, ',');
        sb_append_json_cstr(out, g_parser_dirs.dirs[i]);
    }
    sb_append(out, "],\"parsers\":[");

    /* Collect unique available parser names across existing search dirs */
    char seen[256][64];
    int seen_count = 0;
    for (int i = 0; i < g_parser_dirs.count; i++) {
        DIR *d = opendir(g_parser_dirs.dirs[i]);
        if (!d) continue;
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            const char *name = ent->d_name;
            size_t nlen = strlen(name);
            size_t base_len = 0;
            if (nlen > 3 && strcmp(name + nlen - 3, ".so") == 0) base_len = nlen - 3;
            else if (nlen > 6 && strcmp(name + nlen - 6, ".dylib") == 0) base_len = nlen - 6;
            else continue;
            if (base_len == 0 || base_len >= 63) continue;
            char base[64];
            memcpy(base, name, base_len);
            base[base_len] = '\0';
            bool dup = false;
            for (int s = 0; s < seen_count; s++) {
                if (strcmp(seen[s], base) == 0) {
                    dup = true;
                    break;
                }
            }
            if (!dup && seen_count < 256) {
                snprintf(seen[seen_count++], 64, "%s", base);
            }
        }
        closedir(d);
    }
    for (int s = 0; s < seen_count; s++) {
        if (s > 0) sb_append_char(out, ',');
        sb_append_json_cstr(out, seen[s]);
    }
    sb_append(out, "]}");
}

static void handle_error(StrBuf *out, int64_t id, const char *msg) {
    sb_append(out, "{\"id\":");
    sb_append_i64(out, id);
    sb_append(out, ",\"ok\":false,\"error\":");
    sb_append_json_cstr(out, msg);
    sb_append_char(out, '}');
}

static bool find_capture_text(const TSQueryMatch *match, uint32_t cap_id,
                              const char *src, size_t src_len,
                              const char **out_ptr, size_t *out_len) {
    for (uint16_t i = 0; i < match->capture_count; i++) {
        if (match->captures[i].index == cap_id) {
            uint32_t s = g_ts.node_start_byte(match->captures[i].node);
            uint32_t e = g_ts.node_end_byte(match->captures[i].node);
            if (s <= e && e <= src_len) {
                *out_ptr = src + s;
                *out_len = (size_t)(e - s);
                return true;
            }
            return false;
        }
    }
    return false;
}

/*
 * Evaluate Tree-sitter query predicates for a match:
 *   - Directives ending in '!' (#set!, #offset!, etc.) always pass.
 *   - #eq?, #not-eq?, #any-of?, #not-any-of? are evaluated exactly against node text.
 *   - Unhandled regex predicates (#lua-match?, #match?, etc.) return false to avoid false positives.
 */
static bool eval_query_predicates(const TSQuery *query, const TSQueryMatch *match,
                                  const char *src, size_t src_len) {
    uint32_t nsteps = 0;
    const TSQueryPredicateStep *steps =
        g_ts.query_predicates_for_pattern(query, match->pattern_index, &nsteps);
    if (nsteps == 0 || !steps) return true;

    uint32_t i = 0;
    while (i < nsteps) {
        uint32_t start = i;
        while (i < nsteps && steps[i].type != TSQueryPredicateStepTypeDone) i++;
        uint32_t end = i;
        if (i < nsteps) i++; /* skip Done */
        if (end <= start) continue;

        if (steps[start].type != TSQueryPredicateStepTypeString) return false;
        uint32_t op_len = 0;
        const char *op = g_ts.query_string_value_for_id(query, steps[start].value_id, &op_len);
        if (!op || op_len == 0) return false;

        /* Directives (#set!, #offset!, #gsub!, etc.) are metadata, not filters. */
        if (op[op_len - 1] == '!') continue;

        uint32_t argc = end - start - 1;
        if ((op_len == 3 && memcmp(op, "eq?", 3) == 0) ||
            (op_len == 7 && memcmp(op, "not-eq?", 7) == 0)) {
            bool neg = (op_len == 7);
            if (argc != 2 || steps[start + 1].type != TSQueryPredicateStepTypeCapture) return false;
            const char *lhs = NULL;
            size_t lhs_len = 0;
            if (!find_capture_text(match, steps[start + 1].value_id, src, src_len, &lhs, &lhs_len)) {
                return false;
            }
            const char *rhs = NULL;
            size_t rhs_len = 0;
            if (steps[start + 2].type == TSQueryPredicateStepTypeString) {
                uint32_t rl = 0;
                rhs = g_ts.query_string_value_for_id(query, steps[start + 2].value_id, &rl);
                rhs_len = rl;
            } else if (steps[start + 2].type == TSQueryPredicateStepTypeCapture) {
                if (!find_capture_text(match, steps[start + 2].value_id, src, src_len, &rhs, &rhs_len)) {
                    return false;
                }
            } else {
                return false;
            }
            bool eq = (lhs_len == rhs_len && rhs != NULL && memcmp(lhs, rhs, lhs_len) == 0);
            if (neg ? eq : !eq) return false;
            continue;
        }

        if ((op_len == 7 && memcmp(op, "any-of?", 7) == 0) ||
            (op_len == 11 && memcmp(op, "not-any-of?", 11) == 0)) {
            bool neg = (op_len == 11);
            if (argc < 2 || steps[start + 1].type != TSQueryPredicateStepTypeCapture) return false;
            const char *lhs = NULL;
            size_t lhs_len = 0;
            if (!find_capture_text(match, steps[start + 1].value_id, src, src_len, &lhs, &lhs_len)) {
                return false;
            }
            bool found = false;
            for (uint32_t a = 2; a <= argc; a++) {
                if (steps[start + a].type != TSQueryPredicateStepTypeString) continue;
                uint32_t rl = 0;
                const char *rhs = g_ts.query_string_value_for_id(query, steps[start + a].value_id, &rl);
                if (rhs && lhs_len == (size_t)rl && memcmp(lhs, rhs, lhs_len) == 0) {
                    found = true;
                    break;
                }
            }
            if (neg ? found : !found) return false;
            continue;
        }

        /* Unknown/regex predicate (e.g. #lua-match?, #match?): reject conservatively. */
        return false;
    }
    return true;
}

static void handle_parse(StrBuf *out, TSParser *parser, const Request *req) {
    if (!g_ts.loaded) {
        handle_error(out, req->id, "libtree-sitter not found");
        return;
    }
    if (!req->lang || !req->lang[0]) {
        handle_error(out, req->id, "missing lang");
        return;
    }
    LoadedLang *ll = get_language(req->lang);
    if (!ll) {
        char msg[160];
        snprintf(msg, sizeof(msg), "no tree-sitter parser found for '%s'", req->lang);
        handle_error(out, req->id, msg);
        return;
    }

    const char *src = req->text;
    size_t src_len = req->text_len;
    char *disk_buf = NULL;
    int64_t mtime = 0;

    if (!req->has_text) {
        if (!req->path || !req->path[0]) {
            handle_error(out, req->id, "missing text and path");
            return;
        }
        disk_buf = read_entire_file(req->path, &src_len, &mtime);
        if (!disk_buf) {
            handle_error(out, req->id, "failed to read file");
            return;
        }
        src = disk_buf;
    }

    if (!g_ts.parser_set_language(parser, ll->lang)) {
        free(disk_buf);
        handle_error(out, req->id, "tree-sitter parser ABI mismatch");
        return;
    }

    TSTree *tree = g_ts.parser_parse_string(parser, NULL, src, (uint32_t)src_len);
    if (!tree) {
        free(disk_buf);
        handle_error(out, req->id, "parse failed");
        return;
    }

    TSNode root = g_ts.tree_root_node(tree);
    bool has_err = g_ts.node_has_error(root);

    sb_append(out, "{\"id\":");
    sb_append_i64(out, req->id);
    sb_append(out, ",\"ok\":true,\"path\":");
    sb_append_json_cstr(out, req->path ? req->path : "");
    sb_append(out, ",\"lang\":");
    sb_append_json_cstr(out, req->lang);
    sb_append(out, ",\"parser\":");
    sb_append_json_cstr(out, ll->so_path);
    sb_append(out, ",\"mtime\":");
    sb_append_i64(out, mtime);
    sb_append(out, ",\"size\":");
    sb_append_i64(out, (int64_t)src_len);
    sb_append(out, ",\"has_error\":");
    sb_append(out, has_err ? "true" : "false");

    if (req->want_ast) {
        sb_append(out, ",\"ast\":[");
        AstEmitCtx actx = { out, src, src_len, 0, 0, 32000 };
        emit_ast_rec(&actx, root, 0, 0);
        sb_append_char(out, ']');

        sb_append(out, ",\"var_events\":[");
        VarEmitCtx vctx = { out, src, src_len, 0, 0, 4000 };
        emit_var_events_rec(&vctx, root, 0, 0);
        sb_append_char(out, ']');
    }

    if (req->want_highlights) {
        LineIndex lidx;
        build_line_index(src, src_len, &lidx);
        sb_append(out, ",\"highlights\":[");
        int hl_emitted = 0;
        const int max_spans = 24000;
        if (ll->hl_query) {
            TSQueryCursor *cur = g_ts.query_cursor_new();
            g_ts.query_cursor_exec(cur, ll->hl_query, root);
            TSQueryMatch match;
            uint32_t cap_idx = 0;
            uint32_t last_sb = UINT32_MAX, last_eb = UINT32_MAX;
            while (hl_emitted < max_spans &&
                   g_ts.query_cursor_next_capture(cur, &match, &cap_idx)) {
                if (cap_idx >= match.capture_count) continue;
                if (!eval_query_predicates(ll->hl_query, &match, src, src_len)) continue;
                TSQueryCapture cap = match.captures[cap_idx];
                uint32_t sb_pos = g_ts.node_start_byte(cap.node);
                uint32_t eb_pos = g_ts.node_end_byte(cap.node);
                if (sb_pos == last_sb && eb_pos == last_eb) continue;
                uint32_t clen = 0;
                const char *cname = g_ts.query_capture_name_for_id(ll->hl_query, cap.index, &clen);
                const char *cat = map_capture_to_cat(cname, clen);
                if (!cat) continue;
                last_sb = sb_pos;
                last_eb = eb_pos;
                emit_hl_span_multiline(out, &hl_emitted, max_spans, &lidx,
                                       g_ts.node_start_point(cap.node),
                                       g_ts.node_end_point(cap.node), cat);
            }
            g_ts.query_cursor_delete(cur);
        } else {
            emit_fallback_hl_rec(out, &hl_emitted, max_spans, &lidx, root, 0);
        }
        sb_append_char(out, ']');
        free_line_index(&lidx);
    }

    sb_append_char(out, '}');
    g_ts.tree_delete(tree);
    free(disk_buf);
}

static void handle_node_at(StrBuf *out, TSParser *parser, const Request *req) {
    if (!g_ts.loaded) {
        handle_error(out, req->id, "libtree-sitter not found");
        return;
    }
    LoadedLang *ll = get_language(req->lang);
    if (!ll) {
        handle_error(out, req->id, "parser not found");
        return;
    }
    const char *src = req->text;
    size_t src_len = req->text_len;
    char *disk_buf = NULL;
    if (!req->has_text) {
        disk_buf = read_entire_file(req->path, &src_len, NULL);
        if (!disk_buf) {
            handle_error(out, req->id, "failed to read file");
            return;
        }
        src = disk_buf;
    }
    if (!g_ts.parser_set_language(parser, ll->lang)) {
        free(disk_buf);
        handle_error(out, req->id, "parser ABI mismatch");
        return;
    }
    TSTree *tree = g_ts.parser_parse_string(parser, NULL, src, (uint32_t)src_len);
    if (!tree) {
        free(disk_buf);
        handle_error(out, req->id, "parse failed");
        return;
    }

    TSNode root = g_ts.tree_root_node(tree);
    uint32_t row0 = req->line > 0 ? (uint32_t)(req->line - 1) : 0;
    uint32_t col0 = req->col >= 0 ? (uint32_t)req->col : 0;
    TSPoint pt = { row0, col0 };
    TSNode leaf = g_ts.node_named_descendant_for_point_range(root, pt, pt);

    /* Collect ancestor chain from leaf up to root */
    TSNode chain[64];
    int depth = 0;
    TSNode cur = leaf;
    while (!g_ts.node_is_null(cur) && depth < 64) {
        chain[depth++] = cur;
        cur = g_ts.node_parent(cur);
    }

    sb_append(out, "{\"id\":");
    sb_append_i64(out, req->id);
    sb_append(out, ",\"ok\":true,\"chain\":[");
    int emitted = 0;
    for (int i = depth - 1; i >= 0; i--) {
        TSNode n = chain[i];
        const char *kind = g_ts.node_type(n);
        TSPoint sp = g_ts.node_start_point(n);
        TSPoint ep = g_ts.node_end_point(n);
        char name[128];
        extract_node_name(n, kind, src, src_len, name, sizeof(name));
        if (emitted++ > 0) sb_append_char(out, ',');
        sb_append(out, "{\"kind\":");
        sb_append_json_cstr(out, kind);
        sb_append(out, ",\"name\":");
        sb_append_json_cstr(out, name);
        sb_append(out, ",\"sl\":");
        sb_append_i64(out, (int64_t)sp.row + 1);
        sb_append(out, ",\"sc\":");
        sb_append_i64(out, (int64_t)sp.column);
        sb_append(out, ",\"el\":");
        sb_append_i64(out, (int64_t)ep.row + 1);
        sb_append(out, ",\"ec\":");
        sb_append_i64(out, (int64_t)ep.column);
        sb_append_char(out, '}');
    }
    sb_append(out, "]}");

    g_ts.tree_delete(tree);
    free(disk_buf);
}

static void collect_syntax_errors_rec(StrBuf *out, TSNode node, int *emitted, int max_errors, int depth) {
    if (g_ts.node_is_null(node) || *emitted >= max_errors || depth > 96) return;
    if (!g_ts.node_has_error(node)) return;

    const char *kind = g_ts.node_type(node);
    bool is_err = g_ts.node_is_error ? g_ts.node_is_error(node) : (kind && strcmp(kind, "ERROR") == 0);
    bool is_miss = g_ts.node_is_missing(node);
    if (is_err || is_miss) {
        TSPoint sp = g_ts.node_start_point(node);
        TSPoint ep = g_ts.node_end_point(node);
        if (*emitted > 0) sb_append_char(out, ',');
        sb_append(out, "{\"sl\":");
        sb_append_i64(out, (int64_t)sp.row + 1);
        sb_append(out, ",\"sc\":");
        sb_append_i64(out, (int64_t)sp.column);
        sb_append(out, ",\"el\":");
        sb_append_i64(out, (int64_t)ep.row + 1);
        sb_append(out, ",\"ec\":");
        sb_append_i64(out, (int64_t)ep.column);
        sb_append(out, ",\"kind\":");
        sb_append_json_cstr(out, kind ? kind : "ERROR");
        sb_append(out, ",\"missing\":");
        sb_append(out, is_miss ? "true" : "false");
        sb_append_char(out, '}');
        (*emitted)++;
        return;
    }

    uint32_t cc = g_ts.node_child_count(node);
    for (uint32_t i = 0; i < cc && *emitted < max_errors; i++) {
        collect_syntax_errors_rec(out, g_ts.node_child(node, i), emitted, max_errors, depth + 1);
    }
}

static void handle_verify(StrBuf *out, TSParser *parser, const Request *req) {
    if (!g_ts.loaded) {
        handle_error(out, req->id, "libtree-sitter not found");
        return;
    }
    if (!req->lang || !req->lang[0]) {
        handle_error(out, req->id, "missing lang");
        return;
    }
    LoadedLang *ll = get_language(req->lang);
    if (!ll) {
        char msg[160];
        snprintf(msg, sizeof(msg), "no tree-sitter parser found for '%s'", req->lang);
        handle_error(out, req->id, msg);
        return;
    }
    const char *src = req->text;
    size_t src_len = req->text_len;
    char *disk_buf = NULL;
    if (!req->has_text) {
        if (!req->path || !req->path[0]) {
            handle_error(out, req->id, "missing text and path");
            return;
        }
        disk_buf = read_entire_file(req->path, &src_len, NULL);
        if (!disk_buf) {
            handle_error(out, req->id, "failed to read file");
            return;
        }
        src = disk_buf;
    }
    if (!g_ts.parser_set_language(parser, ll->lang)) {
        free(disk_buf);
        handle_error(out, req->id, "parser ABI mismatch");
        return;
    }
    TSTree *tree = g_ts.parser_parse_string(parser, NULL, src, (uint32_t)src_len);
    if (!tree) {
        free(disk_buf);
        handle_error(out, req->id, "parse failed");
        return;
    }
    TSNode root = g_ts.tree_root_node(tree);
    bool has_err = g_ts.node_has_error(root);

    sb_append(out, "{\"id\":");
    sb_append_i64(out, req->id);
    sb_append(out, ",\"ok\":true,\"has_error\":");
    sb_append(out, has_err ? "true" : "false");
    sb_append(out, ",\"errors\":[");
    if (has_err) {
        int emitted = 0;
        collect_syntax_errors_rec(out, root, &emitted, 16, 0);
    }
    sb_append(out, "]}");

    g_ts.tree_delete(tree);
    free(disk_buf);
}

/* =========================================================================
 * Main NDJSON Loop
 * ========================================================================= */

int main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-V") == 0)) {
        printf("dew-ts 0.2.0\n");
        return 0;
    }

    init_search_dirs();
    ts_api_init();

    TSParser *parser = g_ts.loaded ? g_ts.parser_new() : NULL;

    char *line = NULL;
    size_t line_cap = 0;
    ssize_t line_len;

    while ((line_len = getline(&line, &line_cap, stdin)) >= 0) {
        while (line_len > 0 && (line[line_len - 1] == '\n' || line[line_len - 1] == '\r')) {
            line[--line_len] = '\0';
        }
        if (line_len == 0) continue;

        Request req;
        StrBuf out;
        sb_init(&out);

        if (!parse_request(line, (size_t)line_len, &req) || !req.op) {
            handle_error(&out, 0, "invalid JSON request");
            fwrite(out.data, 1, out.len, stdout);
            fputc('\n', stdout);
            fflush(stdout);
            sb_free(&out);
            req_free(&req);
            continue;
        }

        if (strcmp(req.op, "shutdown") == 0) {
            sb_append(&out, "{\"id\":");
            sb_append_i64(&out, req.id);
            sb_append(&out, ",\"ok\":true}");
            fwrite(out.data, 1, out.len, stdout);
            fputc('\n', stdout);
            fflush(stdout);
            sb_free(&out);
            req_free(&req);
            break;
        } else if (strcmp(req.op, "status") == 0 || strcmp(req.op, "ping") == 0) {
            handle_status(&out, req.id);
        } else if (strcmp(req.op, "parse") == 0) {
            handle_parse(&out, parser, &req);
        } else if (strcmp(req.op, "node_at") == 0) {
            handle_node_at(&out, parser, &req);
        } else if (strcmp(req.op, "verify") == 0) {
            handle_verify(&out, parser, &req);
        } else {
            handle_error(&out, req.id, "unknown op");
        }

        fwrite(out.data, 1, out.len, stdout);
        fputc('\n', stdout);
        fflush(stdout);
        sb_free(&out);
        req_free(&req);
    }

    free(line);
    if (parser && g_ts.parser_delete) g_ts.parser_delete(parser);
    for (int i = 0; i < g_lang_count; i++) {
        if (g_langs[i].hl_query && g_ts.query_delete) g_ts.query_delete(g_langs[i].hl_query);
        if (g_langs[i].dl) dlclose(g_langs[i].dl);
    }
    return 0;
}
