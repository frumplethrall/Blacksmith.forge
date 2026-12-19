/*
 * Blacksmith/bellows/src/bs_bellows_os_fs.c
 * Bellows pure-C23 Darwin/POSIX filesystem, atomic write, and shared-file VM
 * mapping owner.
 *
 * ZERO Metal, ZERO Objective-C, ZERO Core/Nibbler upward deps,
 * ZERO mutable globals (Gate A6a), ZERO raw libc memory primitives (Gate A21).
 */
#include "bs_bellows_os.h"
#include "bs_bellows_mem_ops.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

struct bs_os_file {
    FILE *fp;
};

static const char *const kFileModes[5] = {
    "rb",  /* BS_OS_FILE_READ */
    "wb",  /* BS_OS_FILE_WRITE_TRUNC */
    "ab",  /* BS_OS_FILE_APPEND */
    "r+b", /* BS_OS_FILE_READ_WRITE */
    "w+b", /* BS_OS_FILE_READ_WRITE_TRUNC */
};

static int bs_os_mkdir_one(const char *path) {
    if (!path || path[0] == '\0') return -1;
    struct stat st;
    (void)bs_mem_zero(nullptr, &st, sizeof(st));
    if (stat(path, &st) == 0) return S_ISDIR(st.st_mode) ? 0 : -1;
    return (mkdir(path, 0755) == 0 || errno == EEXIST) ? 0 : -1;
}

int bs_os_getcwd(char *out_buf, size_t cap) {
    if (!out_buf || cap == 0u) return -1;
    out_buf[0] = '\0';
    if (!getcwd(out_buf, cap) || out_buf[0] == '\0') {
        out_buf[0] = '\0';
        return -1;
    }
    return 0;
}

int bs_os_mkdir_p(const char *path) {
    if (!path || path[0] == '\0') return -1;
    char tmp[PATH_MAX];
    int n = snprintf(tmp, sizeof(tmp), "%s", path);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return -1;
    size_t len = (size_t)n;
    while (len > 1u && tmp[len - 1u] == '/') tmp[--len] = '\0';
    for (size_t i = 1u; i < len; i++) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            if (bs_os_mkdir_one(tmp) != 0) return -1;
            tmp[i] = '/';
        }
    }
    return bs_os_mkdir_one(tmp);
}

int bs_os_chmod(const char *path, uint32_t mode) {
    if (!path || path[0] == '\0') return -1;
    return (chmod(path, (mode_t)(mode & 07777u)) == 0) ? 0 : -1;
}

int bs_os_path_exists(const char *path) {
    if (!path || path[0] == '\0') return 0;
    return (access(path, F_OK) == 0) ? 1 : 0;
}

int bs_os_path_writable(const char *path) {
    if (!path || path[0] == '\0') return 0;
    return (access(path, W_OK) == 0) ? 1 : 0;
}

int bs_os_path_executable(const char *path) {
    if (!path || path[0] == '\0') return 0;
    return (access(path, X_OK) == 0) ? 1 : 0;
}

int bs_os_realpath(const char *path, char *out_buf, size_t cap) {
    if (!path || path[0] == '\0' || !out_buf || cap == 0u) return -1;
    out_buf[0] = '\0';
    char resolved[PATH_MAX];
    if (!realpath(path, resolved)) return -1;
    int n = snprintf(out_buf, cap, "%s", resolved);
    if (n < 0 || (size_t)n >= cap) {
        out_buf[0] = '\0';
        return -1;
    }
    return 0;
}

static int bs_os_has_suffix(const char *name, const char *suffix) {
    if (!suffix || suffix[0] == '\0') return 1;
    size_t nlen = strlen(name);
    size_t slen = strlen(suffix);
    return (nlen >= slen && strcmp(name + (nlen - slen), suffix) == 0) ? 1 : 0;
}

static void bs_os_dir_free_names(char **names, size_t count) {
    if (!names) return;
    for (size_t i = 0u; i < count; i++) {
        bs_mem_host_free(nullptr, names[i]);
    }
    bs_mem_host_free(nullptr, names);
}

static int bs_os_dir_collect(const char *dir_path, const char *suffix, int reg_only,
                             char ***out_names, size_t *out_count) {
    DIR *d = opendir(dir_path);
    if (!d) return -1;

    char **names = nullptr;
    size_t count = 0u, cap = 0u;
    struct dirent *ent = nullptr;
    while ((ent = readdir(d)) != nullptr) {
        const char *nm = ent->d_name;
        if (!nm || nm[0] == '\0') continue;
        if (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0) continue;
        if (reg_only && nm[0] == '.') continue;
        if (suffix && !bs_os_has_suffix(nm, suffix)) continue;

        char full[PATH_MAX];
        int fn = snprintf(full, sizeof(full), "%s/%s", dir_path, nm);
        if (fn <= 0 || (size_t)fn >= sizeof(full)) continue;
        if (reg_only) {
            struct stat st;
            if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        }

        if (count == cap) {
            size_t ncap = (cap == 0u) ? 16u : (cap * 2u);
            char **next = (char **)bs_mem_host_realloc(nullptr, names, ncap * sizeof(char *), (uint32_t)sizeof(char *));
            if (!next) {
                (void)closedir(d);
                bs_os_dir_free_names(names, count);
                return -1;
            }
            names = next;
            cap   = ncap;
        }
        size_t nlen = strlen(nm) + 1u;
        char *copy = (char *)bs_mem_host_alloc(nullptr, nlen, 1u);
        if (!copy) {
            (void)closedir(d);
            bs_os_dir_free_names(names, count);
            return -1;
        }
        (void)bs_mem_copy(nullptr, copy, nlen, nm, nlen);
        names[count++] = copy;
    }
    (void)closedir(d);

    for (size_t i = 1u; i < count; i++) {
        char *key = names[i];
        size_t j = i;
        while (j > 0u && strcmp(names[j - 1u], key) > 0) {
            names[j] = names[j - 1u];
            j--;
        }
        names[j] = key;
    }
    *out_names = names;
    *out_count = count;
    return 0;
}

static int bs_os_dir_scan_impl(const char *dir_path, const char *suffix_or_null, int reg_only,
                               bs_os_dir_cb_t cb, void *user_ctx) {
    if (!dir_path || dir_path[0] == '\0' || !cb) return -1;
    char **names = nullptr;
    size_t count = 0u;
    if (bs_os_dir_collect(dir_path, suffix_or_null, reg_only, &names, &count) != 0) return -1;

    int visited = 0;
    for (size_t i = 0u; i < count; i++) {
        char full[PATH_MAX];
        int fn = snprintf(full, sizeof(full), "%s/%s", dir_path, names[i]);
        if (fn <= 0 || (size_t)fn >= sizeof(full)) continue;
        visited++;
        if (cb(names[i], full, user_ctx) != 0) break;
    }
    bs_os_dir_free_names(names, count);
    return visited;
}

int bs_os_dir_scan(const char *dir_path, const char *suffix_or_null,
                   bs_os_dir_cb_t cb, void *user_ctx) {
    return bs_os_dir_scan_impl(dir_path, suffix_or_null, 1, cb, user_ctx);
}

int bs_os_dir_scan_all(const char *dir_path, bs_os_dir_cb_t cb, void *user_ctx) {
    return bs_os_dir_scan_impl(dir_path, nullptr, 0, cb, user_ctx);
}

static void bs_os_fill_stat(const struct stat *st, bs_os_stat_t *out) {
    if (!out) return;
    out->byte_size  = (st->st_size > 0) ? (uint64_t)st->st_size : 0ull;
    out->mtime_sec  = (int64_t)st->st_mtime;
    out->mode       = (uint32_t)(st->st_mode & 07777u);
    out->is_dir     = S_ISDIR(st->st_mode) ? 1 : 0;
    out->is_symlink = S_ISLNK(st->st_mode) ? 1 : 0;
}

int bs_os_stat(const char *path, bs_os_stat_t *out) {
    if (!path || path[0] == '\0') return -1;
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    bs_os_fill_stat(&st, out);
    return 0;
}

int bs_os_lstat(const char *path, bs_os_stat_t *out) {
    if (!path || path[0] == '\0') return -1;
    struct stat st;
    if (lstat(path, &st) != 0) return -1;
    bs_os_fill_stat(&st, out);
    return 0;
}

int bs_os_unlink(const char *path) {
    if (!path || path[0] == '\0') return -1;
    return (unlink(path) == 0) ? 0 : -1;
}

static int bs_os_remove_tree_depth(const char *path, uint32_t depth) {
    if (!path || path[0] == '\0' || strcmp(path, "/") == 0 || depth > 64u) return -1;
    struct stat st;
    if (lstat(path, &st) != 0) return (errno == ENOENT) ? 0 : -1;
    if (!S_ISDIR(st.st_mode)) {
        return (unlink(path) == 0 || errno == ENOENT) ? 0 : -1;
    }
    DIR *d = opendir(path);
    if (!d) return (errno == ENOENT) ? 0 : -1;
    int rc = 0;
    struct dirent *ent = nullptr;
    while ((ent = readdir(d)) != nullptr) {
        const char *nm = ent->d_name;
        if (!nm || nm[0] == '\0' || strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0) continue;
        char child[PATH_MAX];
        int n = snprintf(child, sizeof(child), "%s/%s", path, nm);
        if (n <= 0 || (size_t)n >= sizeof(child)) { rc = -1; continue; }
        if (bs_os_remove_tree_depth(child, depth + 1u) != 0) rc = -1;
    }
    (void)closedir(d);
    if (rmdir(path) != 0 && errno != ENOENT) rc = -1;
    return rc;
}

int bs_os_remove_tree(const char *path) {
    return bs_os_remove_tree_depth(path, 0u);
}

int bs_os_rename(const char *src_path, const char *dst_path) {
    if (!src_path || src_path[0] == '\0' || !dst_path || dst_path[0] == '\0') return -1;
    return (rename(src_path, dst_path) == 0) ? 0 : -1;
}

int bs_os_symlink(const char *target, const char *link_path, int replace) {
    if (!target || target[0] == '\0' || !link_path || link_path[0] == '\0') return -1;
    if (!replace) return (symlink(target, link_path) == 0) ? 0 : -1;

    char tmp_path[PATH_MAX];
    int created = 0;
    for (unsigned attempt = 0u; attempt < 16u && !created; attempt++) {
        int n = snprintf(tmp_path, sizeof(tmp_path), "%s.lnk.%u.%lx.%u",
                         link_path, (unsigned)getpid(), (unsigned long)(uintptr_t)&created, attempt);
        if (n <= 0 || (size_t)n >= sizeof(tmp_path)) return -1;
        if (symlink(target, tmp_path) == 0) {
            created = 1;
        } else if (errno != EEXIST) {
            return -1;
        }
    }
    if (!created) return -1;
    if (rename(tmp_path, link_path) != 0) {
        (void)unlink(tmp_path);
        return -1;
    }
    return 0;
}

int bs_os_readlink(const char *link_path, char *out_buf, size_t cap) {
    if (!out_buf || cap == 0u) return -1;
    out_buf[0] = '\0';
    if (!link_path || link_path[0] == '\0') return -1;
    ssize_t n = readlink(link_path, out_buf, cap);
    if (n < 0 || (size_t)n >= cap) {
        out_buf[0] = '\0';
        return -1;
    }
    out_buf[(size_t)n] = '\0';
    return 0;
}

int bs_os_truncate(const char *path, uint64_t size) {
    if (!path || path[0] == '\0') return -1;
    return (truncate(path, (off_t)size) == 0) ? 0 : -1;
}

size_t bs_os_read_prefix(const char *path, void *dst, size_t max_bytes) {
    if (!path || path[0] == '\0' || !dst || max_bytes == 0u) return 0u;
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0u;
    size_t n = fread(dst, 1u, max_bytes, fp);
    (void)fclose(fp);
    return n;
}

void *bs_os_read_file_alloc(bs_mem_t *mem, const char *path, size_t max_bytes, size_t *out_len) {
    if (out_len) *out_len = 0u;
    if (!path || path[0] == '\0') return NULL;
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { (void)fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz < 0 || (max_bytes > 0u && (size_t)sz > max_bytes)) { (void)fclose(fp); return NULL; }
    if (fseek(fp, 0, SEEK_SET) != 0) { (void)fclose(fp); return NULL; }
    size_t len = (size_t)sz;
    uint8_t *buf = (uint8_t *)bs_mem_host_alloc(mem, len + 1u, 16u);
    if (!buf) { (void)fclose(fp); return NULL; }
    size_t got = (len > 0u) ? fread(buf, 1u, len, fp) : 0u;
    (void)fclose(fp);
    if (got != len) {
        bs_mem_host_free(mem, buf);
        return NULL;
    }
    buf[len] = '\0';
    if (out_len) *out_len = len;
    return buf;
}

static int bs_os_write_all_fd(int fd, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    size_t off = 0u;
    while (off < len) {
        ssize_t wr = write(fd, p + off, len - off);
        if (wr < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (wr == 0) return -1;
        off += (size_t)wr;
    }
    return 0;
}

int bs_os_write_file_atomic(const char *path, const void *data, size_t len) {
    if (!path || path[0] == '\0') return -1;
    if (len > 0u && !data) return -1;
    mode_t mode = 0644;
    struct stat st;
    if (stat(path, &st) == 0) mode = st.st_mode & 0777;

    char tmp_path[PATH_MAX];
    int fd = -1;
    for (unsigned attempt = 0u; attempt < 16u && fd < 0; attempt++) {
        int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%u.%lx.%u",
                         path, (unsigned)getpid(), (unsigned long)(uintptr_t)&fd, attempt);
        if (n <= 0 || (size_t)n >= sizeof(tmp_path)) return -1;
        fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, mode);
        if (fd < 0 && errno != EEXIST) return -1;
    }
    if (fd < 0) return -1;

    int ok = (len == 0u || bs_os_write_all_fd(fd, data, len) == 0) ? 1 : 0;
    if (ok) {
        while (fsync(fd) != 0) {
            if (errno == EINTR) continue;
            if (errno == EINVAL || errno == ENOTSUP) break;
            ok = 0;
            break;
        }
    }
    if (close(fd) != 0) ok = 0;
    if (!ok || rename(tmp_path, path) != 0) {
        (void)unlink(tmp_path);
        return -1;
    }
    return 0;
}

static int bs_os_copy_fd_loop(int src_fd, int dst_fd) {
    uint8_t buf[16384];
    for (;;) {
        ssize_t n = read(src_fd, buf, sizeof(buf));
        if (n > 0) {
            if (bs_os_write_all_fd(dst_fd, buf, (size_t)n) != 0) return -1;
            continue;
        }
        if (n == 0) return 0;
        if (errno == EINTR) continue;
        return -1;
    }
}

int bs_os_copy_file(const char *src_path, const char *dst_path) {
    if (!src_path || src_path[0] == '\0' || !dst_path || dst_path[0] == '\0') return -1;
    int src_fd = open(src_path, O_RDONLY);
    if (src_fd < 0) return -1;
    struct stat st;
    if (fstat(src_fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        (void)close(src_fd);
        return -1;
    }
    mode_t mode = st.st_mode & 0777;

    char tmp_path[PATH_MAX];
    int dst_fd = -1;
    for (unsigned attempt = 0u; attempt < 16u && dst_fd < 0; attempt++) {
        int n = snprintf(tmp_path, sizeof(tmp_path), "%s.cp.%u.%lx.%u",
                         dst_path, (unsigned)getpid(), (unsigned long)(uintptr_t)&dst_fd, attempt);
        if (n <= 0 || (size_t)n >= sizeof(tmp_path)) {
            (void)close(src_fd);
            return -1;
        }
        dst_fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, mode);
        if (dst_fd < 0 && errno != EEXIST) {
            (void)close(src_fd);
            return -1;
        }
    }
    if (dst_fd < 0) {
        (void)close(src_fd);
        return -1;
    }

    int ok = (bs_os_copy_fd_loop(src_fd, dst_fd) == 0) ? 1 : 0;
    (void)close(src_fd);
    if (ok) {
        while (fsync(dst_fd) != 0) {
            if (errno == EINTR) continue;
            if (errno == EINVAL || errno == ENOTSUP) break;
            ok = 0;
            break;
        }
    }
    if (close(dst_fd) != 0) ok = 0;
    if (!ok || rename(tmp_path, dst_path) != 0) {
        (void)unlink(tmp_path);
        return -1;
    }
    return 0;
}

int bs_os_write_temp_file(const char *prefix, const void *data, size_t len,
                          char *out_path, size_t out_cap) {
    if (!prefix || prefix[0] == '\0' || !out_path || out_cap == 0u) return -1;
    if (len > 0u && !data) return -1;
    out_path[0] = '\0';
    char tmpl[PATH_MAX];
    int n = snprintf(tmpl, sizeof(tmpl), "%sXXXXXX", prefix);
    if (n <= 0 || (size_t)n >= sizeof(tmpl) || (size_t)n >= out_cap) return -1;
    int fd = mkstemp(tmpl);
    if (fd < 0) return -1;
    int ok = (len == 0u || bs_os_write_all_fd(fd, data, len) == 0) ? 1 : 0;
    if (close(fd) != 0) ok = 0;
    if (!ok) {
        (void)unlink(tmpl);
        return -1;
    }
    (void)snprintf(out_path, out_cap, "%s", tmpl);
    return 0;
}

bs_os_file_t *bs_os_file_open(const char *path, bs_os_file_mode_t mode) {
    if (!path || path[0] == '\0' || (uint32_t)mode >= 5u) return NULL;
    FILE *fp = fopen(path, kFileModes[(uint32_t)mode]);
    if (!fp) return NULL;
    bs_os_file_t *f = (bs_os_file_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*f));
    if (!f) {
        (void)fclose(fp);
        return NULL;
    }
    f->fp = fp;
    return f;
}

bs_os_file_t *bs_os_file_open_locked(const char *path, int truncate_on_lock, int *out_busy) {
    if (out_busy) *out_busy = 0;
    if (!path || path[0] == '\0') return NULL;
    int fd = -1;
    for (unsigned attempt = 0u; attempt < 4u; attempt++) {
        fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd < 0) return NULL;
        int fl_rc;
        do {
            fl_rc = flock(fd, LOCK_EX | LOCK_NB);
        } while (fl_rc != 0 && errno == EINTR);
        if (fl_rc != 0) {
            int err = errno;
            (void)close(fd);
            if (out_busy && (err == EWOULDBLOCK || err == EAGAIN)) *out_busy = 1;
            return NULL;
        }
        struct stat fst, pst;
        if (fstat(fd, &fst) == 0 && stat(path, &pst) == 0 &&
            fst.st_dev == pst.st_dev && fst.st_ino == pst.st_ino) {
            break;
        }
        (void)close(fd);
        fd = -1;
    }
    if (fd < 0) {
        if (out_busy) *out_busy = 1;
        return NULL;
    }
    if (truncate_on_lock && (ftruncate(fd, 0) != 0 || lseek(fd, 0, SEEK_SET) != 0)) {
        (void)close(fd);
        return NULL;
    }
    FILE *fp = fdopen(fd, "r+b");
    if (!fp) {
        (void)close(fd);
        return NULL;
    }
    bs_os_file_t *f = (bs_os_file_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*f));
    if (!f) {
        (void)fclose(fp);
        return NULL;
    }
    f->fp = fp;
    return f;
}

size_t bs_os_file_read(bs_os_file_t *f, void *dst, size_t len) {
    if (!f || !f->fp || !dst || len == 0u) return 0u;
    return fread(dst, 1u, len, f->fp);
}

int bs_os_file_gets(bs_os_file_t *f, char *buf, size_t cap) {
    if (!f || !f->fp || !buf || cap == 0u) return -1;
    if (cap > (size_t)INT_MAX) cap = (size_t)INT_MAX;
    if (!fgets(buf, (int)cap, f->fp)) {
        buf[0] = '\0';
        return -1;
    }
    return 0;
}

int bs_os_file_seek(bs_os_file_t *f, int64_t offset, bs_os_seek_t whence) {
    static const int kWhence[3] = { SEEK_SET, SEEK_CUR, SEEK_END };
    if (!f || !f->fp || (uint32_t)whence >= 3u) return -1;
    return (fseeko(f->fp, (off_t)offset, kWhence[(uint32_t)whence]) == 0) ? 0 : -1;
}

int64_t bs_os_file_tell(bs_os_file_t *f) {
    if (!f || !f->fp) return -1;
    return (int64_t)ftello(f->fp);
}

size_t bs_os_file_write(bs_os_file_t *f, const void *data, size_t len) {
    if (!data || len == 0u) return 0u;
    FILE *out = (f && f->fp) ? f->fp : stderr;
    return fwrite(data, 1u, len, out);
}

int bs_os_file_puts(bs_os_file_t *f, const char *s) {
    if (!s) return -1;
    FILE *out = (f && f->fp) ? f->fp : stderr;
    return (fputs(s, out) != EOF) ? 0 : -1;
}

int bs_os_file_printf(bs_os_file_t *f, const char *fmt, ...) {
    if (!fmt) return -1;
    FILE *out = (f && f->fp) ? f->fp : stderr;
    va_list ap;
    va_start(ap, fmt);
    int rc = vfprintf(out, fmt, ap);
    va_end(ap);
    return rc;
}

int bs_os_stdout_printf(const char *fmt, ...) {
    if (!fmt) return -1;
    va_list ap;
    va_start(ap, fmt);
    int rc = vprintf(fmt, ap);
    va_end(ap);
    return rc;
}

void bs_os_file_flush(bs_os_file_t *f) {
    FILE *out = (f && f->fp) ? f->fp : stderr;
    (void)fflush(out);
}

int bs_os_file_truncate(bs_os_file_t *f, uint64_t size) {
    if (!f || !f->fp) return -1;
    (void)fflush(f->fp);
    int fd = fileno(f->fp);
    if (fd < 0) return -1;
    return (ftruncate(fd, (off_t)size) == 0) ? 0 : -1;
}

int bs_os_file_close(bs_os_file_t *f) {
    if (!f) return 0;
    int rc = 0;
    if (f->fp) {
        rc = (fclose(f->fp) == 0) ? 0 : -1;
        f->fp = NULL;
    }
    bs_mem_host_free(NULL, f);
    return rc;
}

void *bs_os_map_shared_file(const char *path, size_t byte_len, int unlink_after_map) {
    if (!path || path[0] == '\0' || byte_len == 0u) return NULL;
    int fd = open(path, O_RDWR);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 ||
        ((size_t)st.st_size < byte_len && ftruncate(fd, (off_t)byte_len) != 0)) {
        (void)close(fd);
        return NULL;
    }
    void *ptr = mmap(NULL, byte_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    (void)close(fd);
    if (ptr == MAP_FAILED) return NULL;
    if (unlink_after_map) (void)unlink(path);
    return ptr;
}

void bs_os_unmap(void *ptr, size_t byte_len) {
    if (!ptr || byte_len == 0u) return;
    (void)munmap(ptr, byte_len);
}
