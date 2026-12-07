#include "git/git_context.h"

#include "foundation/compat_fs.h"
#include "foundation/constants.h"
#include "foundation/log.h"
#include "foundation/mem_core.h"
#include "foundation/platform.h"
#include "foundation/str_util.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    GIT_CMD_MAX = 1024,
    GIT_OUTPUT_MAX = 4096,
};

/* Bounded worktree-status stream constants.
 * STATUS_FIELD_MAX is the largest single NUL-delimited record field we
 * buffer; a field at/over the bound is treated as a malformed stream and the
 * whole snapshot fails closed. PATH components of real repos are far below
 * this even with long paths. */
enum {
    STATUS_HEADER_LEN = 3, /* porcelain-v1 record prefix "XY " */
    STATUS_CHUNK_MAX = CBM_SZ_4K,
    STATUS_FIELD_MAX = CBM_SZ_16K,
};

static char *git_strdup(const char *s) {
    if (!s) {
        s = "";
    }
    size_t n = strlen(s) + 1;
    char *out = (char *)malloc(n);
    if (!out) {
        return NULL;
    }
    memcpy(out, s, n);
    return out;
}

static void trim_newlines(char *s) {
    if (!s) {
        return;
    }
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r')) {
        s[--n] = '\0';
    }
}

static bool git_validate_repo_path(const char *repo_path) {
    return cbm_validate_shell_path_arg(repo_path);
}

/* Run `git -C repo_path git_args` and copy the first output line (newlines
 * trimmed) into buf. Returns 0 only when git exited 0 with a non-empty line. */
static int git_capture_into(const char *repo_path, const char *git_args, char *buf,
                            size_t buf_size) {
    if (!buf || buf_size == 0) {
        return CBM_NOT_FOUND;
    }
    buf[0] = '\0';
    if (!repo_path || !git_args || !git_validate_repo_path(repo_path)) {
        return CBM_NOT_FOUND;
    }

    char cmd[GIT_CMD_MAX];
#ifdef _WIN32
    const char *null_dev = "NUL";
#else
    const char *null_dev = "/dev/null";
#endif
    /* Double quotes work for POSIX shells and cmd.exe. cbm_validate_shell_arg()
     * rejects quote/backslash/substitution metacharacters before interpolation. */
    int n = snprintf(cmd, sizeof(cmd), "git -C \"%s\" %s 2>%s", repo_path, git_args, null_dev);
    if (n < 0 || n >= (int)sizeof(cmd)) {
        return CBM_NOT_FOUND;
    }

    /* Debug-level stage markers: none of these waits has a deadline, so a
     * stuck git child is named by the last marker printed (spawn, read or
     * close). Silent at the default level. */
    cbm_log_debug("git.capture", "stage", "spawn", "args", git_args);
    /* A hook or editor may export GIT_DIR/GIT_WORK_TREE for another repo.
     * Isolate this child so git -C selects repo_path rather than that repo. */
    FILE *fp = cbm_popen_git(cmd);
    if (!fp) {
        return CBM_NOT_FOUND;
    }

    cbm_log_debug("git.capture", "stage", "read", "args", git_args);
    if (!fgets(buf, (int)buf_size, fp)) {
        buf[0] = '\0';
        cbm_log_debug("git.capture", "stage", "close", "args", git_args, "output", "none");
        cbm_pclose(fp);
        cbm_log_debug("git.capture", "stage", "done", "args", git_args);
        return CBM_NOT_FOUND;
    }
    trim_newlines(buf);

    cbm_log_debug("git.capture", "stage", "close", "args", git_args);
    int rc = cbm_pclose(fp);
    cbm_log_debug("git.capture", "stage", "done", "args", git_args);
    if (rc != 0 || buf[0] == '\0') {
        buf[0] = '\0';
        return CBM_NOT_FOUND;
    }
    return 0;
}

static int git_capture(const char *repo_path, const char *git_args, char **out) {
    if (!out) {
        return CBM_NOT_FOUND;
    }
    *out = NULL;
    char buf[GIT_OUTPUT_MAX];
    if (git_capture_into(repo_path, git_args, buf, sizeof(buf)) != 0) {
        return CBM_NOT_FOUND;
    }
    *out = git_strdup(buf);
    return *out ? 0 : CBM_NOT_FOUND;
}

/* Regular file, not a directory and not a symlink. Uses the Unicode-safe
 * path probe: stat() follows links and rejects non-ASCII paths on Windows,
 * which upstream removed from this file in the Unicode repository-path fix. */
static bool path_is_regular_file(const char *path) {
    cbm_path_info_t info;
    return cbm_path_info_utf8(path, &info) == CBM_PATH_INFO_OK && info.is_regular;
}

static bool path_is_absolute(const char *path) {
    if (!path || !path[0]) {
        return false;
    }
    if (path[0] == '/') {
        return true;
    }
#ifdef _WIN32
    return isalpha((unsigned char)path[0]) && path[1] == ':';
#else
    return false;
#endif
}

/* Read the "gitdir: <path>" pointer out of a gitlink FILE at <path>/.git.
 * Returns false when .git is missing, a directory (ordinary repo), or holds no
 * pointer. A relative pointer is resolved against path. */
static bool read_gitlink_target(const char *path, char *out, size_t out_size) {
    char dot_git[GIT_OUTPUT_MAX];
    int n = snprintf(dot_git, sizeof(dot_git), "%s/.git", path);
    if (n < 0 || n >= (int)sizeof(dot_git)) {
        return false;
    }
    if (!path_is_regular_file(dot_git)) {
        return false;
    }

    FILE *f = cbm_fopen(dot_git, "r");
    if (!f) {
        return false;
    }
    char line[GIT_OUTPUT_MAX];
    bool got = false;
    while (fgets(line, sizeof(line), f)) {
        trim_newlines(line);
        if (strncmp(line, "gitdir:", 7) != 0) {
            continue;
        }
        const char *value = line + 7;
        while (*value == ' ' || *value == '\t') {
            value++;
        }
        if (!value[0]) {
            break;
        }
        int written = path_is_absolute(value) ? snprintf(out, out_size, "%s", value)
                                              : snprintf(out, out_size, "%s/%s", path, value);
        got = written > 0 && written < (int)out_size;
        break;
    }
    fclose(f);
    return got;
}

/* 1 = linked-worktree gitlink, 0 = a different git anchor (stop walking),
 * -1 = no .git at this directory (keep walking). */
static int linked_worktree_anchor(const char *path) {
    char dot_git[GIT_OUTPUT_MAX];
    int n = snprintf(dot_git, sizeof(dot_git), "%s/.git", path);
    if (n < 0 || n >= (int)sizeof(dot_git)) {
        return 0;
    }
    cbm_path_info_t info;
    if (cbm_path_info_utf8(dot_git, &info) != CBM_PATH_INFO_OK) {
        return -1;
    }
    /* A directory .git is a main checkout. Anything else that is not a
     * regular gitlink file (a symlink, for example) is also an anchor:
     * do not follow it, and do not blame a parent worktree for this tree. */
    if (!info.is_regular) {
        return 0;
    }
    char git_dir[GIT_OUTPUT_MAX];
    if (!read_gitlink_target(path, git_dir, sizeof(git_dir))) {
        return 0;
    }
    /* Only linked worktrees carry <gitdir>/commondir; a submodule gitlink
     * points at <super>/.git/modules/<name>, which does not. */
    char commondir[GIT_OUTPUT_MAX];
    n = snprintf(commondir, sizeof(commondir), "%s/commondir", git_dir);
    if (n < 0 || n >= (int)sizeof(commondir)) {
        return 0;
    }
    return path_is_regular_file(commondir) ? 1 : 0;
}

static bool parent_directory(char *path) {
    size_t n = strlen(path);
    while (n > 1 && (path[n - 1] == '/' || path[n - 1] == '\\')) {
        path[--n] = '\0';
    }
#ifdef _WIN32
    if ((n == 2 && path[1] == ':') ||
        (n == 3 && path[1] == ':' && (path[2] == '/' || path[2] == '\\'))) {
        return false;
    }
#endif
    if (n <= 1) {
        return false;
    }
    char *slash = NULL;
    for (size_t i = 0; i < n; i++) {
        if (path[i] == '/' || path[i] == '\\') {
            slash = path + i;
        }
    }
    if (!slash) {
        return false;
    }
    if (slash == path) {
        path[1] = '\0';
        return true;
    }
    *slash = '\0';
    return true;
}

/* On a linked-worktree hit, optionally copy that anchor directory into root_out. */
static bool walk_linked_worktree_root(const char *path, char *root_out, size_t root_out_size) {
    if (!path || !path[0]) {
        return false;
    }
    char current[GIT_OUTPUT_MAX];
    int n = snprintf(current, sizeof(current), "%s", path);
    if (n < 0 || n >= (int)sizeof(current)) {
        return false;
    }
    size_t len = strlen(current);
    while (len > 1 && (current[len - 1] == '/' || current[len - 1] == '\\')) {
        current[--len] = '\0';
    }
    /* A session cwd or index_repository path is often a subdirectory. Walk
     * ancestors until a git anchor so ignore_worktrees applies to the whole
     * linked checkout, not only its root. */
    /* Bound is the path itself: each step drops one component and stops at
     * the filesystem root. A fixed depth would miss a deep session cwd. */
    for (;;) {
        int kind = linked_worktree_anchor(current);
        if (kind >= 0) {
            if (kind != 1) {
                return false;
            }
            if (root_out && root_out_size > 0U) {
                int written = snprintf(root_out, root_out_size, "%s", current);
                if (written < 0 || (size_t)written >= root_out_size) {
                    return false;
                }
            }
            return true;
        }
        char previous[GIT_OUTPUT_MAX];
        snprintf(previous, sizeof(previous), "%s", current);
        if (!parent_directory(current) || strcmp(previous, current) == 0) {
            return false;
        }
    }
}

bool cbm_git_is_linked_worktree(const char *path) {
    return walk_linked_worktree_root(path, NULL, 0U);
}

bool cbm_git_same_linked_worktree(const char *a, const char *b) {
    char root_a[GIT_OUTPUT_MAX];
    char root_b[GIT_OUTPUT_MAX];
    if (!walk_linked_worktree_root(a, root_a, sizeof(root_a)) ||
        !walk_linked_worktree_root(b, root_b, sizeof(root_b))) {
        return false;
    }
    /* The gitdir file is unique per linked worktree. Comparing those pointers
     * keeps a nested worktree from matching its parent even when both are
     * linked checkouts. */
    char git_a[GIT_OUTPUT_MAX];
    char git_b[GIT_OUTPUT_MAX];
    if (!read_gitlink_target(root_a, git_a, sizeof(git_a)) ||
        !read_gitlink_target(root_b, git_b, sizeof(git_b))) {
        return false;
    }
    /* A relative gitdir is joined onto the walked path. Canonicalize both so
     * a symlink spelling of the cwd still matches the real project root.
     * Fall back to the raw string when the gitdir does not exist. */
    char norm_a[GIT_OUTPUT_MAX];
    char norm_b[GIT_OUTPUT_MAX];
    const char *left = cbm_canonical_path(git_a, norm_a, sizeof(norm_a)) ? norm_a : git_a;
    const char *right = cbm_canonical_path(git_b, norm_b, sizeof(norm_b)) ? norm_b : git_b;
    return strcmp(left, right) == 0;
}

static char *join_root_relative(const char *root, const char *rel) {
    if (!root || !root[0]) {
        return git_strdup(rel);
    }
    int n = snprintf(NULL, 0, "%s/%s", root, rel);
    if (n < 0) {
        return NULL;
    }
    char *out = (char *)malloc((size_t)n + 1);
    if (!out) {
        return NULL;
    }
    snprintf(out, (size_t)n + 1, "%s/%s", root, rel);
    return out;
}

/* Derive the canonical repo root.
 *
 * Preferred (git 2.31+): abs_common_dir is `git rev-parse --path-format=absolute
 * --git-common-dir` — git's OWN absolute, canonical common-dir. Because a main
 * repo and its linked worktree both ask the same git binary, they resolve to the
 * IDENTICAL path, so canonical_root is consistent across worktrees AND platforms
 * with no manual join or realpath/_fullpath — which diverged under msys vs native
 * path representations (#659 root cause, and the worktree==main-root breakage in
 * test_pipeline.c git_context_linked_worktree). git also resolves the relative
 * ".." internally, so the subdirectory case (#659) is fixed here too.
 *
 * Fallback (git < 2.31, no --path-format → abs_common_dir empty): the relative
 * --git-common-dir is relative to input_path (the -C dir), so join against it and
 * realpath-normalize the "..". Unix only — on Windows git emits an absolute
 * common-dir so this branch isn't reached in practice, and _fullpath there
 * reintroduces the msys divergence. */
static char *derive_canonical_root(const char *input_path, const char *worktree_root,
                                   const char *git_common_dir, const char *abs_common_dir) {
    char *root = NULL;
    if (abs_common_dir && abs_common_dir[0] && path_is_absolute(abs_common_dir)) {
        root = git_strdup(abs_common_dir);
        if (!root) {
            return NULL;
        }
    } else {
        const char *src = git_common_dir && git_common_dir[0] ? git_common_dir : worktree_root;
        if (!src) {
            return git_strdup("");
        }
#ifndef _WIN32
        root = path_is_absolute(src) ? git_strdup(src) : join_root_relative(input_path, src);
        if (!root) {
            return NULL;
        }
        {
            char resolved[4096];
            if (realpath(root, resolved) != NULL) {
                free(root);
                root = git_strdup(resolved);
                if (!root) {
                    return NULL;
                }
            }
        }
#else
        (void)input_path;
        root = path_is_absolute(src) ? git_strdup(src) : join_root_relative(worktree_root, src);
        if (!root) {
            return NULL;
        }
#endif
    }

    size_t len = strlen(root);
    while (len > 1 && (root[len - 1] == '/' || root[len - 1] == '\\')) {
        root[--len] = '\0';
    }

    if (len >= 5 && strcmp(root + len - 5, "/.git") == 0) {
        root[len - 5] = '\0';
    }
#ifdef _WIN32
    else if (len >= 5 && strcmp(root + len - 5, "\\.git") == 0) {
        root[len - 5] = '\0';
    }
#endif

    return root;
}

static char *slug_from_branch(const char *branch, bool detached) {
    const char *fallback = detached ? "detached" : "working-tree";
    const char *src = detached ? fallback : (branch && branch[0] ? branch : fallback);
    size_t len = strlen(src);
    char *slug = (char *)malloc(len + 1);
    if (!slug) {
        return NULL;
    }

    size_t j = 0;
    bool in_dash = false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)src[i];
        if (isalnum(c) || c == '-' || c == '_' || c == '.') {
            if (j == 0 && c == '-') {
                in_dash = true;
                continue;
            }
            slug[j++] = (char)c;
            in_dash = false;
        } else if (j > 0 && !in_dash) {
            slug[j++] = '-';
            in_dash = true;
        }
    }
    while (j > 0 && slug[j - 1] == '-') {
        j--;
    }
    slug[j] = '\0';

    if (slug[0] == '\0') {
        free(slug);
        return git_strdup(fallback);
    }
    return slug;
}

void cbm_git_context_free(cbm_git_context_t *ctx) {
    if (!ctx) {
        return;
    }
    free(ctx->input_path);
    free(ctx->worktree_root);
    free(ctx->git_dir);
    free(ctx->git_common_dir);
    free(ctx->canonical_root);
    free(ctx->branch);
    free(ctx->branch_slug);
    free(ctx->head_sha);
    free(ctx->base_sha);
    memset(ctx, 0, sizeof(*ctx));
}

static bool git_is_sep(char c) {
    return c == '/' || c == '\\';
}

/* Probe one directory for a git anchor: a `.git` entry of any kind (repo dir
 * or gitlink file), or the directory itself looking like a git dir (HEAD file
 * next to objects/), as with a bare repository. Unavailable probes count as a
 * hit so the caller falls back to asking git. */
static bool git_dir_has_anchor(const char *dir, size_t len) {
    static const char *const names[] = {".git", "HEAD"};
    for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); k++) {
        char probe[GIT_OUTPUT_MAX];
        const char *sep = len > 0 && git_is_sep(dir[len - 1]) ? "" : "/";
        int m = snprintf(probe, sizeof(probe), "%s%s%s", dir, sep, names[k]);
        if (m <= 0 || m >= (int)sizeof(probe)) {
            return true;
        }
        cbm_path_info_t info;
        int r = cbm_path_info_utf8(probe, &info);
        if (r == CBM_PATH_INFO_ABSENT) {
            continue;
        }
        if (r != CBM_PATH_INFO_OK || k == 0) {
            return true;
        }
        /* HEAD exists: a git dir only if objects/ sits beside it. */
        m = snprintf(probe, sizeof(probe), "%s%sobjects", dir, sep);
        if (m <= 0 || m >= (int)sizeof(probe) ||
            cbm_path_info_utf8(probe, &info) != CBM_PATH_INFO_ABSENT) {
            return true;
        }
    }
    return false;
}

/* True when git could find a repository from `path`: some directory from
 * `path` up to the filesystem root holds a git anchor. Git discovers a
 * repository only by that walk (the child environment drops GIT_DIR and
 * GIT_WORK_TREE, and the ceiling/filesystem settings only stop it earlier),
 * so no anchor means every `git -C path` query fails. Each such query is a
 * process spawn (~100 ms on Windows), and an index run resolves the context
 * three times, so a non-git tree skips them all. Relative or oversized paths
 * answer true and keep asking git. */
static bool git_path_may_be_in_repo(const char *path) {
    if (!path_is_absolute(path)) {
        return true;
    }
    char dir[GIT_OUTPUT_MAX];
    int n = snprintf(dir, sizeof(dir), "%s", path);
    if (n <= 0 || n >= (int)sizeof(dir)) {
        return true;
    }
    size_t len = (size_t)n;
    while (len > 1 && git_is_sep(dir[len - 1])) {
        dir[--len] = '\0';
    }
    for (;;) {
        if (git_dir_has_anchor(dir, len)) {
            return true;
        }
        size_t i = len;
        while (i > 0 && !git_is_sep(dir[i - 1])) {
            i--;
        }
        if (i == 0) {
            return true; /* no separator left: cannot prove absence */
        }
        size_t parent = i - 1;
        /* Keep the root separator: "/x" -> "/", "C:/x" -> "C:/". */
        if (parent == 0 || (parent == 2 && dir[1] == ':')) {
            parent = i;
        }
        if (parent >= len) {
            return false; /* the root itself was probed */
        }
        dir[parent] = '\0';
        len = parent;
    }
}

/* One `git rev-parse` answering the six single-value queries the legacy path
 * spawns separately (show-toplevel, git-dir, git-common-dir, HEAD sha, short
 * branch, absolute common dir). Each spawn costs ~100 ms on Windows and a run
 * resolves the context more than once, so this collapses 6 spawns into 1.
 * `--abbrev-ref=loose` is the same non-strict shortening `symbolic-ref
 * --short` uses, and prints "HEAD" when detached. Any deviation -- a non-zero
 * exit (unborn branch, ambiguous HEAD path), a missing line, a git too old for
 * --path-format (it echoes the flag) -- returns false with `out` untouched so
 * the caller takes the legacy one-query-per-spawn path unchanged. */
enum { GIT_COMBINED_LINES = 6 };
static bool git_resolve_combined(const char *path, cbm_git_context_t *out) {
    if (!git_validate_repo_path(path)) {
        return false;
    }
    char cmd[GIT_CMD_MAX];
#ifdef _WIN32
    const char *null_dev = "NUL";
#else
    const char *null_dev = "/dev/null";
#endif
    int n = snprintf(cmd, sizeof(cmd),
                     "git -C \"%s\" rev-parse --show-toplevel --git-dir --git-common-dir HEAD"
                     " --abbrev-ref=loose HEAD --path-format=absolute --git-common-dir 2>%s",
                     path, null_dev);
    if (n < 0 || n >= (int)sizeof(cmd)) {
        return false;
    }
    cbm_log_debug("git.capture", "stage", "spawn", "args", "rev-parse combined");
    FILE *fp = cbm_popen_git(cmd);
    if (!fp) {
        return false;
    }
    /* Heap, not stack: seven 4 KB line buffers. */
    char(*lines)[GIT_OUTPUT_MAX] = malloc((size_t)(GIT_COMBINED_LINES + 1) * GIT_OUTPUT_MAX);
    if (!lines) {
        cbm_pclose(fp);
        return false;
    }
    char *extra = lines[GIT_COMBINED_LINES];
    int got = 0;
    while (got < GIT_COMBINED_LINES && fgets(lines[got], (int)sizeof(lines[got]), fp)) {
        trim_newlines(lines[got]);
        got++;
    }
    bool surplus = fgets(extra, GIT_OUTPUT_MAX, fp) != NULL;
    while (surplus && fgets(extra, GIT_OUTPUT_MAX, fp)) {
        /* drain so pclose does not block on a full pipe */
    }
    int rc = cbm_pclose(fp);
    cbm_log_debug("git.capture", "stage", "done", "args", "rev-parse combined");
    bool ok = rc == 0 && got == GIT_COMBINED_LINES && !surplus;
    for (int i = 0; ok && i < GIT_COMBINED_LINES; i++) {
        ok = lines[i][0] && lines[i][0] != '-'; /* empty answer or an echoed unknown flag */
    }
    if (!ok) {
        free(lines);
        return false;
    }
    bool detached = strcmp(lines[4], "HEAD") == 0;
    cbm_git_context_t tmp = {0};
    tmp.worktree_root = git_strdup(lines[0]);
    tmp.git_dir = git_strdup(lines[1]);
    tmp.git_common_dir = git_strdup(lines[2]);
    tmp.head_sha = git_strdup(lines[3]);
    tmp.branch = git_strdup(detached ? "DETACHED" : lines[4]);
    tmp.canonical_root = derive_canonical_root(path, lines[0], lines[2], lines[5]);
    tmp.branch_slug = slug_from_branch(tmp.branch, detached);
    free(lines);
    if (!tmp.worktree_root || !tmp.git_dir || !tmp.git_common_dir || !tmp.head_sha ||
        !tmp.branch || !tmp.canonical_root || !tmp.branch_slug) {
        cbm_git_context_free(&tmp);
        return false;
    }
    out->worktree_root = tmp.worktree_root;
    out->git_dir = tmp.git_dir;
    out->git_common_dir = tmp.git_common_dir;
    out->head_sha = tmp.head_sha;
    out->branch = tmp.branch;
    out->canonical_root = tmp.canonical_root;
    out->branch_slug = tmp.branch_slug;
    out->is_detached = detached;
    out->is_worktree = strcmp(out->git_dir, out->git_common_dir) != 0;
    return true;
}

int cbm_git_context_resolve(const char *path, cbm_git_context_t *out) {
    if (!out) {
        return CBM_NOT_FOUND;
    }

    memset(out, 0, sizeof(*out));
    if (!path || !path[0]) {
        return CBM_NOT_FOUND;
    }

    out->input_path = git_strdup(path);
    if (!out->input_path) {
        return CBM_NOT_FOUND;
    }

    out->root_exists = cbm_is_dir(path);
    if (!out->root_exists) {
        return 0;
    }

    if (!git_path_may_be_in_repo(path)) {
        out->is_git = false;
        return 0;
    }
    if (git_resolve_combined(path, out)) {
        out->is_git = true;
        goto merge_base;
    }
    if (git_capture(path, "rev-parse --show-toplevel", &out->worktree_root) != 0) {
        out->is_git = false;
        return 0;
    }
    out->is_git = true;

    if (git_capture(path, "rev-parse --git-dir", &out->git_dir) != 0) {
        out->git_dir = git_strdup("");
    }
    if (git_capture(path, "rev-parse --git-common-dir", &out->git_common_dir) != 0) {
        out->git_common_dir = git_strdup("");
    }
    if (git_capture(path, "rev-parse --verify HEAD", &out->head_sha) != 0) {
        out->head_sha = git_strdup("");
    }

    if (git_capture(path, "symbolic-ref --quiet --short HEAD", &out->branch) != 0) {
        out->branch = git_strdup("DETACHED");
        out->is_detached = true;
    }

    out->is_worktree =
        out->git_dir && out->git_common_dir && strcmp(out->git_dir, out->git_common_dir) != 0;
    /* git 2.31+ canonical absolute common-dir (best-effort; NULL on older git,
     * where derive_canonical_root falls back to the relative common-dir). */
    char *abs_common_dir = NULL;
    (void)git_capture(path, "rev-parse --path-format=absolute --git-common-dir", &abs_common_dir);
    out->canonical_root =
        derive_canonical_root(path, out->worktree_root, out->git_common_dir, abs_common_dir);
    free(abs_common_dir);
    out->branch_slug = slug_from_branch(out->branch, out->is_detached);
merge_base:
    if (git_capture(path, "merge-base HEAD @{upstream}", &out->base_sha) != 0) {
        out->base_sha = git_strdup("");
    }

    if (!out->git_dir || !out->git_common_dir || !out->head_sha || !out->branch ||
        !out->canonical_root || !out->branch_slug || !out->base_sha) {
        cbm_git_context_free(out);
        return CBM_NOT_FOUND;
    }

    return 0;
}

int cbm_git_branch_resolve(const char *path, bool *is_git, char *branch, size_t branch_size) {
    if (!is_git || !branch || branch_size == 0) {
        return CBM_NOT_FOUND;
    }
    *is_git = false;
    branch[0] = '\0';
    if (!path || !path[0]) {
        return CBM_NOT_FOUND;
    }
    if (!cbm_is_dir(path)) {
        return 0;
    }
    char worktree_root[GIT_OUTPUT_MAX];
    if (!git_path_may_be_in_repo(path) ||
        git_capture_into(path, "rev-parse --show-toplevel", worktree_root, sizeof(worktree_root)) !=
            0) {
        return 0;
    }
    *is_git = true;
    if (git_capture_into(path, "symbolic-ref --quiet --short HEAD", branch, branch_size) != 0) {
        snprintf(branch, branch_size, "%s", "DETACHED");
    }
    return 0;
}

char *cbm_git_context_branch_qn(const char *project_name, const cbm_git_context_t *ctx) {
    const char *project = project_name && project_name[0] ? project_name : "project";
    const char *slug = "working-tree";
    if (ctx) {
        if (ctx->is_detached) {
            slug = "detached";
        } else if (ctx->is_git && ctx->branch_slug && ctx->branch_slug[0]) {
            slug = ctx->branch_slug;
        }
    }

    int n = snprintf(NULL, 0, "%s.__branch__.%s", project, slug);
    if (n < 0) {
        return NULL;
    }
    char *out = (char *)malloc((size_t)n + 1);
    if (!out) {
        return NULL;
    }
    snprintf(out, (size_t)n + 1, "%s.__branch__.%s", project, slug);
    return out;
}

static bool append_fmt_checked(char *buf, int buf_size, int *off, const char *fmt, ...) {
    if (!buf || !off || buf_size <= 0 || *off < 0 || *off >= buf_size) {
        return false;
    }

    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *off, (size_t)(buf_size - *off), fmt, ap);
    va_end(ap);
    if (n < 0 || n >= buf_size - *off) {
        buf[buf_size - 1] = '\0';
        return false;
    }
    *off += n;
    return true;
}

static int json_escaped_len(const char *src) {
    if (!src) {
        return 0;
    }
    int len = 0;
    for (int i = 0; src[i]; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\' || c == '\n' || c == '\r' || c == '\t') {
            len += 2;
        } else if (c < 0x20) {
            len += 6; /* \u00XX */
        } else {
            len++;
        }
    }
    return len;
}

static bool json_append_bool(char *buf, int buf_size, int *off, const char *name, bool value,
                             bool comma) {
    return append_fmt_checked(buf, buf_size, off, "\"%s\":%s%s", name, value ? "true" : "false",
                              comma ? "," : "");
}

static bool json_append_string(char *buf, int buf_size, int *off, const char *name,
                               const char *value, bool comma) {
    int needed = json_escaped_len(value ? value : "");
    char *escaped = malloc((size_t)needed + 1);
    if (!escaped) {
        return false;
    }
    int actual = cbm_json_escape(escaped, needed + 1, value ? value : "");
    bool ok = actual == needed && append_fmt_checked(buf, buf_size, off, "\"%s\":\"%s\"%s", name,
                                                     escaped, comma ? "," : "");
    free(escaped);
    return ok;
}

int cbm_git_context_props_json(const cbm_git_context_t *ctx, char *buf, int buf_size) {
    if (!ctx || !buf || buf_size <= 0) {
        return 0;
    }

    int off = 0;
    bool ok =
        append_fmt_checked(buf, buf_size, &off, "{") &&
        json_append_bool(buf, buf_size, &off, "is_git", ctx->is_git, true) &&
        json_append_bool(buf, buf_size, &off, "is_worktree", ctx->is_worktree, true) &&
        json_append_bool(buf, buf_size, &off, "is_detached", ctx->is_detached, true) &&
        json_append_bool(buf, buf_size, &off, "root_exists", ctx->root_exists, true) &&
        json_append_string(buf, buf_size, &off, "canonical_root", ctx->canonical_root, true) &&
        json_append_string(buf, buf_size, &off, "worktree_root", ctx->worktree_root, true) &&
        json_append_string(buf, buf_size, &off, "git_common_dir", ctx->git_common_dir, true) &&
        json_append_string(buf, buf_size, &off, "branch", ctx->branch, true) &&
        json_append_string(buf, buf_size, &off, "head_sha", ctx->head_sha, true) &&
        json_append_string(buf, buf_size, &off, "base_sha", ctx->base_sha, false) &&
        append_fmt_checked(buf, buf_size, &off, "}");
    if (!ok) {
        if (buf_size > 0) {
            buf[0] = '\0';
        }
        return 0;
    }
    return off;
}

/* ── Bounded worktree status ──────────────────────────────────────────────
 * git status --porcelain=v1 -z --untracked-files=all is parsed record by
 * record, NUL-delimited, over a bounded chunk buffer. The full stream is
 * counted but only max_samples paths per class (tracked / untracked) are
 * ever retained, so a huge dirty tree cannot grow memory. Rename/copy
 * records carry a second NUL-terminated path (the source); it is consumed
 * without being counted so one rename counts once. */

typedef struct {
    cbm_worktree_status_t *out;
    int max_samples;
    bool expecting_source; /* next field is the source path of an R/C record */
    bool parse_ok;
    char partial[STATUS_FIELD_MAX];
    size_t partial_len;
} status_parser_t;

/* porcelain-v1 status columns (X/Y): documented codes plus the lowercase
 * submodule variants and type-change 'T'. Anything else is not a record
 * header, so a malformed stream fails closed instead of being misread. */
static bool status_code_ok(char c) {
    switch (c) {
    case ' ':
    case 'M':
    case 'A':
    case 'D':
    case 'R':
    case 'C':
    case 'U':
    case '?':
    case '!':
    case 'T':
    case 'm':
    case 'a':
    case 'd':
    case 'r':
    case 'c':
    case 'u':
    case 't':
        return true;
    default:
        return false;
    }
}

/* Retain one bounded sample; the running total always advances so the caller
 * sees the true stream count even when samples are capped or OOM. */
static void status_add_sample(int *total, char ***samples, int *sample_count, bool *truncated,
                              int max_samples, const char *path, size_t path_len) {
    (*total)++;
    if (*sample_count >= max_samples) {
        *truncated = true;
        return;
    }
    char *copy = (char *)cbm_alloc(CBM_MEM_CLASS_OTHER, path_len + 1);
    if (!copy) {
        *truncated = true;
        return;
    }
    memcpy(copy, path, path_len);
    copy[path_len] = '\0';
    char **grown = (char **)cbm_realloc(CBM_MEM_CLASS_OTHER, *samples,
                                        (size_t)(*sample_count + 1) * sizeof(char *));
    if (!grown) {
        cbm_free(CBM_MEM_CLASS_OTHER, copy);
        *truncated = true;
        return;
    }
    *samples = grown;
    (*samples)[*sample_count] = copy;
    (*sample_count)++;
}

/* Parse one complete NUL-delimited field. Returns false on malformed input,
 * which fails the whole snapshot closed. */
static bool status_parse_record(cbm_worktree_status_t *out, status_parser_t *parser,
                                const char *field, size_t field_len) {
    if (parser->expecting_source) {
        parser->expecting_source = false;
        return true; /* second path of a rename/copy record — not counted */
    }
    if (field_len < STATUS_HEADER_LEN || field[2] != ' ' || !status_code_ok(field[0]) ||
        !status_code_ok(field[1])) {
        return false;
    }
    const char *path = field + STATUS_HEADER_LEN;
    size_t path_len = field_len - STATUS_HEADER_LEN;
    if (field[0] == '?' && field[1] == '?') {
        status_add_sample(&out->untracked_count, &out->untracked_paths,
                          &out->untracked_sample_count, &out->untracked_truncated,
                          parser->max_samples, path, path_len);
        return true;
    }
    if (field[0] == 'R' || field[0] == 'C' || field[1] == 'R' || field[1] == 'C') {
        parser->expecting_source = true;
    }
    status_add_sample(&out->tracked_count, &out->tracked_paths, &out->tracked_sample_count,
                      &out->tracked_truncated, parser->max_samples, path, path_len);
    return true;
}

/* Feed a chunk of the NUL-delimited stream through the bounded record parser. */
static void status_feed(status_parser_t *parser, const char *data, size_t data_len) {
    size_t i = 0;
    while (i < data_len) {
        if (parser->partial_len >= STATUS_FIELD_MAX) {
            parser->parse_ok = false; /* field exceeded the bound: malformed */
            return;
        }
        size_t j = i;
        while (j < data_len && data[j] != '\0' &&
               parser->partial_len + (j - i) < STATUS_FIELD_MAX) {
            j++;
        }
        size_t take = j - i;
        memcpy(parser->partial + parser->partial_len, data + i, take);
        parser->partial_len += take;
        i += take;
        if (i < data_len && data[i] == '\0') {
            if (!status_parse_record(parser->out, parser, parser->partial, parser->partial_len)) {
                parser->parse_ok = false;
                return;
            }
            parser->partial_len = 0;
            i++; /* consume the record terminator */
        } else if (i >= data_len) {
            return; /* chunk exhausted mid-record */
        }
    }
}

int cbm_git_worktree_status(const char *validated_root, int max_samples,
                            cbm_worktree_status_t *out) {
    if (!out) {
        return CBM_NOT_FOUND;
    }
    memset(out, 0, sizeof(*out));
    if (!validated_root || !validated_root[0] || max_samples < 0) {
        return CBM_NOT_FOUND;
    }
    if (!git_validate_repo_path(validated_root)) {
        return CBM_NOT_FOUND;
    }

    char cmd[GIT_CMD_MAX];
#ifdef _WIN32
    const char *null_dev = "NUL";
#else
    const char *null_dev = "/dev/null";
#endif
    int n = snprintf(cmd, sizeof(cmd),
                     "git -C \"%s\" status --porcelain=v1 -z --untracked-files=all 2>%s",
                     validated_root, null_dev);
    if (n < 0 || n >= (int)sizeof(cmd)) {
        return CBM_NOT_FOUND;
    }

    /* An inherited GIT_DIR/GIT_WORK_TREE (a git hook, an editor) overrides
     * `git -C`, which would report another repository's worktree here. */
    FILE *fp = cbm_popen_git(cmd);
    if (!fp) {
        return 0; /* out is zeroed: available=false */
    }

    status_parser_t parser;
    memset(&parser, 0, sizeof(parser));
    parser.out = out;
    parser.max_samples = max_samples;
    parser.parse_ok = true;

    char chunk[STATUS_CHUNK_MAX];
    size_t got;
    bool io_error = false;
    while (parser.parse_ok && (got = fread(chunk, 1, sizeof(chunk), fp)) > 0) {
        status_feed(&parser, chunk, got);
    }
    if (ferror(fp)) {
        io_error = true;
    }
    int rc = cbm_pclose(fp);

    if (rc != 0 || !parser.parse_ok || io_error || parser.partial_len > 0) {
        /* Fail closed: any deviation from a clean, complete status stream is a
         * machine-readable "unavailable", never a clean worktree. */
        cbm_git_worktree_status_free(out);
        return 0;
    }

    out->available = true;
    return 0;
}

void cbm_git_worktree_status_free(cbm_worktree_status_t *st) {
    if (!st) {
        return;
    }
    for (int i = 0; i < st->tracked_sample_count; i++) {
        cbm_free(CBM_MEM_CLASS_OTHER, st->tracked_paths[i]);
    }
    cbm_free(CBM_MEM_CLASS_OTHER, st->tracked_paths);
    for (int i = 0; i < st->untracked_sample_count; i++) {
        cbm_free(CBM_MEM_CLASS_OTHER, st->untracked_paths[i]);
    }
    cbm_free(CBM_MEM_CLASS_OTHER, st->untracked_paths);
    memset(st, 0, sizeof(*st));
}
