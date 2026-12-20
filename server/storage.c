#define _POSIX_C_SOURCE 200809L

#include "api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

#define STORAGE_ROOT "storage"
#define GROUPS_DIR   "storage/groups"
#define COPY_CHUNK_SIZE 65536
#define MAX_COPY_DEPTH  32

// Create directory if it does not exist
static int ensure_dir(const char *path)
{
    struct stat st;
    if (stat(path, &st) == 0) {
        return S_ISDIR(st.st_mode) ? 0 : SS_ERR_IO;
    }

    if (mkdir(path, 0755) != 0) {
        if (errno == EEXIST) {
            return (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) ? 0 : SS_ERR_IO;
        }
        return SS_ERR_IO;
    }
    return 0;
}

// Ensure parent directories storage/ and storage/groups/ exist
static int ensure_parent_dirs(void)
{
    if (ensure_dir(STORAGE_ROOT) != 0 || ensure_dir(GROUPS_DIR) != 0) {
        return SS_ERR_IO;
    }
    return 0;
}

static int has_part_suffix(const char *name)
{
    size_t len = strlen(name);
    return (len >= 5 && strcmp(name + len - 5, ".part") == 0);
}

// Validate single path component: 1-64 chars [A-Za-z0-9._-], reject ., .., and *.part
static int validate_name(const char *name)
{
    if (name == NULL) {
        return 0;
    }
    size_t len = strlen(name);
    if (len < 1 || len > 64) {
        return 0;
    }
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        return 0;
    }
    if (has_part_suffix(name)) {
        return 0;
    }
    for (size_t i = 0; i < len; i++) {
        char c = name[i];
        if (!isalnum((unsigned char)c) && c != '.' && c != '_' && c != '-') {
            return 0;
        }
    }
    return 1;
}

// Validate relative path inside group: 1-64 ASCII chars including '/',
// non-empty components separated by single '/', each passing validate_name().
static int validate_relpath(const char *rel)
{
    if (rel == NULL) {
        return 0;
    }
    size_t len = strlen(rel);
    if (len < 1 || len > 64) {
        return 0;
    }
    if (rel[0] == '/' || rel[len - 1] == '/') {
        return 0;
    }

    const char *p = rel;
    while (*p != '\0') {
        const char *slash = strchr(p, '/');
        size_t clen = slash ? (size_t)(slash - p) : strlen(p);
        if (clen < 1 || clen > 64) {
            return 0;
        }
        char comp[65];
        memcpy(comp, p, clen);
        comp[clen] = '\0';
        if (!validate_name(comp)) {
            return 0;
        }
        if (slash == NULL) {
            break;
        }
        p = slash + 1;
    }

    return 1;
}

// Check whether two relative paths share the exact same parent directory
static int same_parent_dir(const char *a, const char *b)
{
    const char *sa = strrchr(a, '/');
    const char *sb = strrchr(b, '/');
    if ((sa == NULL) != (sb == NULL)) {
        return 0;
    }
    if (sa == NULL) {
        return 1;
    }
    size_t pa = (size_t)(sa - a);
    size_t pb = (size_t)(sb - b);
    return (pa == pb) && (strncmp(a, b, pa) == 0);
}

// Verify group root and every parent component of `rel` with lstat():
// - Rejects symlinks at group root or any parent component -> SS_ERR_INVALID
// - Rejects non-directory parent -> SS_ERR_INVALID
// - Never auto-creates missing parents -> SS_ERR_NOT_FOUND
static int resolve_group_path(int group_id, const char *rel,
                              char *full_path, size_t full_cap)
{
    if (group_id <= 0 || !validate_relpath(rel)) {
        return SS_ERR_INVALID;
    }

    char group_path[512];
    int len = snprintf(group_path, sizeof(group_path), "%s/%d", GROUPS_DIR, group_id);
    if (len < 0 || (size_t)len >= sizeof(group_path)) {
        return SS_ERR_INVALID;
    }

    struct stat st;
    if (lstat(group_path, &st) != 0) {
        return (errno == ENOENT) ? SS_ERR_NOT_FOUND : SS_ERR_IO;
    }
    if (S_ISLNK(st.st_mode)) {
        return SS_ERR_INVALID;
    }
    if (!S_ISDIR(st.st_mode)) {
        return SS_ERR_IO;
    }

    // Walk every parent component before the final '/'
    const char *slash = strchr(rel, '/');
    while (slash != NULL) {
        size_t prefix_len = (size_t)(slash - rel);
        char parent_path[1024];
        int plen = snprintf(parent_path, sizeof(parent_path), "%s/%.*s",
                            group_path, (int)prefix_len, rel);
        if (plen < 0 || (size_t)plen >= sizeof(parent_path)) {
            return SS_ERR_INVALID;
        }
        if (lstat(parent_path, &st) != 0) {
            return (errno == ENOENT) ? SS_ERR_NOT_FOUND : SS_ERR_IO;
        }
        if (S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
            return SS_ERR_INVALID;
        }
        slash = strchr(slash + 1, '/');
    }

    int flen = snprintf(full_path, full_cap, "%s/%s", group_path, rel);
    if (flen < 0 || (size_t)flen >= full_cap) {
        return SS_ERR_INVALID;
    }
    return 0;
}

// Create group root directory: storage/groups/<group_id>
int storage_create_group(int group_id)
{
    if (group_id <= 0) {
        return SS_ERR_INVALID;
    }

    if (ensure_parent_dirs() != 0) {
        return SS_ERR_IO;
    }

    char group_path[512];
    int len = snprintf(group_path, sizeof(group_path), "%s/%d", GROUPS_DIR, group_id);
    if (len < 0 || (size_t)len >= sizeof(group_path)) {
        return SS_ERR_INVALID;
    }

    struct stat st;
    if (stat(group_path, &st) == 0) {
        return S_ISDIR(st.st_mode) ? 0 : SS_ERR_IO;
    }

    if (mkdir(group_path, 0755) != 0) {
        if (errno == EEXIST) {
            return (stat(group_path, &st) == 0 && S_ISDIR(st.st_mode)) ? 0 : SS_ERR_IO;
        }
        return SS_ERR_IO;
    }

    return 0;
}

// Create a subfolder under group root (parent must already exist): storage/groups/<group_id>/<rel>
int storage_mkdir(int group_id, const char *rel)
{
    char path[1024];
    int rc = resolve_group_path(group_id, rel, path, sizeof(path));
    if (rc != 0) {
        return rc;
    }

    struct stat st;
    if (lstat(path, &st) == 0) {
        if (S_ISLNK(st.st_mode)) {
            return SS_ERR_INVALID;
        }
        return SS_ERR_EXISTS;
    }
    if (errno != ENOENT) {
        return SS_ERR_IO;
    }

    if (mkdir(path, 0755) != 0) {
        if (errno == EEXIST) {
            return SS_ERR_EXISTS;
        }
        if (errno == ENOENT) {
            return SS_ERR_NOT_FOUND;
        }
        return SS_ERR_IO;
    }

    return 0;
}

// List immediate items in group root (".") or an existing nested directory
int storage_list(int group_id, const char *rel, FileInfo *out, int capacity)
{
    if (group_id <= 0 || rel == NULL || out == NULL || capacity <= 0) {
        return SS_ERR_INVALID;
    }

    char dir_path[1024];
    struct stat dir_st;
    if (strcmp(rel, ".") == 0) {
        int len = snprintf(dir_path, sizeof(dir_path), "%s/%d", GROUPS_DIR, group_id);
        if (len < 0 || (size_t)len >= sizeof(dir_path)) {
            return SS_ERR_INVALID;
        }
        if (lstat(dir_path, &dir_st) != 0) {
            return (errno == ENOENT) ? SS_ERR_NOT_FOUND : SS_ERR_IO;
        }
        if (S_ISLNK(dir_st.st_mode)) {
            return SS_ERR_INVALID;
        }
        if (!S_ISDIR(dir_st.st_mode)) {
            return SS_ERR_IO;
        }
    } else {
        int rc = resolve_group_path(group_id, rel, dir_path, sizeof(dir_path));
        if (rc != 0) {
            return rc;
        }
        if (lstat(dir_path, &dir_st) != 0) {
            return (errno == ENOENT) ? SS_ERR_NOT_FOUND : SS_ERR_IO;
        }
        if (S_ISLNK(dir_st.st_mode) || !S_ISDIR(dir_st.st_mode)) {
            return SS_ERR_INVALID;
        }
    }

    DIR *dir = opendir(dir_path);
    if (!dir) {
        return (errno == ENOENT) ? SS_ERR_NOT_FOUND : SS_ERR_IO;
    }

    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        if (has_part_suffix(entry->d_name)) {
            continue;
        }

        if (count >= capacity) {
            closedir(dir);
            return SS_ERR_FULL;
        }

        char item_path[1280];
        int len = snprintf(item_path, sizeof(item_path), "%s/%s", dir_path, entry->d_name);
        if (len < 0 || (size_t)len >= sizeof(item_path)) {
            continue;
        }

        struct stat st;
        if (lstat(item_path, &st) != 0) {
            continue;
        }

        if (S_ISLNK(st.st_mode)) {
            continue;
        }

        if (strlen(entry->d_name) >= sizeof(out[count].name)) {
            continue;
        }

        snprintf(out[count].name, sizeof(out[count].name), "%.64s", entry->d_name);
        if (S_ISDIR(st.st_mode)) {
            out[count].is_dir = 1;
            out[count].size = 0;
        } else {
            out[count].is_dir = 0;
            out[count].size = (long long)st.st_size;
        }

        count++;
    }

    closedir(dir);
    return count;
}

// Rename a file or directory within the same parent directory inside group storage
int storage_rename(int group_id, const char *old_name, const char *new_name)
{
    if (group_id <= 0 || !validate_relpath(old_name) || !validate_relpath(new_name)) {
        return SS_ERR_INVALID;
    }
    if (!same_parent_dir(old_name, new_name)) {
        return SS_ERR_INVALID;
    }

    char old_path[1024];
    int rc = resolve_group_path(group_id, old_name, old_path, sizeof(old_path));
    if (rc != 0) {
        return rc;
    }

    char new_path[1024];
    rc = resolve_group_path(group_id, new_name, new_path, sizeof(new_path));
    if (rc != 0) {
        return rc;
    }

    struct stat old_st;
    if (lstat(old_path, &old_st) != 0) {
        return (errno == ENOENT) ? SS_ERR_NOT_FOUND : SS_ERR_IO;
    }
    if (S_ISLNK(old_st.st_mode)) {
        return SS_ERR_INVALID;
    }
    if (!S_ISREG(old_st.st_mode) && !S_ISDIR(old_st.st_mode)) {
        return SS_ERR_INVALID;
    }

    struct stat new_st;
    if (lstat(new_path, &new_st) == 0) {
        if (S_ISLNK(new_st.st_mode)) return SS_ERR_INVALID;
        return SS_ERR_EXISTS;
    }
    if (errno != ENOENT) {
        return SS_ERR_IO;
    }

    if (rename(old_path, new_path) != 0) {
        if (errno == ENOENT) {
            return SS_ERR_NOT_FOUND;
        }
        if (errno == EEXIST || errno == ENOTEMPTY) {
            return SS_ERR_EXISTS;
        }
        if (errno == EINVAL) {
            return SS_ERR_INVALID;
        }
        return SS_ERR_IO;
    }

    return 0;
}

// Delete a file or an empty directory inside group storage
int storage_delete(int group_id, const char *name)
{
    char target_path[1024];
    int rc = resolve_group_path(group_id, name, target_path, sizeof(target_path));
    if (rc != 0) {
        return rc;
    }

    struct stat target_st;
    if (lstat(target_path, &target_st) != 0) {
        return (errno == ENOENT) ? SS_ERR_NOT_FOUND : SS_ERR_IO;
    }
    if (S_ISLNK(target_st.st_mode)) {
        return SS_ERR_INVALID;
    }

    if (S_ISDIR(target_st.st_mode)) {
        if (rmdir(target_path) != 0) {
            if (errno == ENOTEMPTY || errno == EEXIST) {
                return SS_ERR_NOT_EMPTY;
            }
            if (errno == ENOENT) {
                return SS_ERR_NOT_FOUND;
            }
            return SS_ERR_IO;
        }
        return 0;
    }

    if (S_ISREG(target_st.st_mode)) {
        if (unlink(target_path) != 0) {
            if (errno == ENOENT) {
                return SS_ERR_NOT_FOUND;
            }
            return SS_ERR_IO;
        }
        return 0;
    }

    return SS_ERR_INVALID;
}

static int is_same_or_subpath(const char *parent, const char *child)
{
    size_t plen = strlen(parent);
    if (strncmp(child, parent, plen) != 0) {
        return 0;
    }
    return child[plen] == '\0' || child[plen] == '/';
}

static int write_all_fd(int fd, const char *buf, size_t len)
{
    size_t written = 0;
    while (written < len) {
        ssize_t n = write(fd, buf + written, len - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == ENOSPC || errno == EDQUOT) {
                return SS_ERR_FULL;
            }
            return SS_ERR_IO;
        }
        if (n == 0) {
            return SS_ERR_IO;
        }
        written += (size_t)n;
    }
    return 0;
}

static int copy_file_internal(const char *src_path, const char *dst_path)
{
    int src_flags = O_RDONLY;
#ifdef O_NOFOLLOW
    src_flags |= O_NOFOLLOW;
#endif
    int src_fd = open(src_path, src_flags);
    if (src_fd < 0) {
        return (errno == ENOENT) ? SS_ERR_NOT_FOUND : SS_ERR_IO;
    }

    struct stat sst;
    if (fstat(src_fd, &sst) != 0 || !S_ISREG(sst.st_mode)) {
        close(src_fd);
        return SS_ERR_INVALID;
    }

    int dst_flags = O_WRONLY | O_CREAT | O_EXCL;
#ifdef O_NOFOLLOW
    dst_flags |= O_NOFOLLOW;
#endif
    int dst_fd = open(dst_path, dst_flags, 0644);
    if (dst_fd < 0) {
        int saved = errno;
        close(src_fd);
        if (saved == EEXIST) {
            return SS_ERR_EXISTS;
        }
        if (saved == ENOSPC || saved == EDQUOT) {
            return SS_ERR_FULL;
        }
        return SS_ERR_IO;
    }

    char buf[COPY_CHUNK_SIZE];
    int rc = 0;
    for (;;) {
        ssize_t n = read(src_fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            rc = SS_ERR_IO;
            break;
        }
        if (n == 0) {
            break;
        }
        rc = write_all_fd(dst_fd, buf, (size_t)n);
        if (rc != 0) {
            break;
        }
    }

    close(src_fd);
    if (close(dst_fd) != 0 && rc == 0) {
        rc = (errno == ENOSPC || errno == EDQUOT) ? SS_ERR_FULL : SS_ERR_IO;
    }

    if (rc != 0) {
        unlink(dst_path);
        return rc;
    }
    return 0;
}

static void remove_tree_cleanup(const char *path, int depth)
{
    if (depth > MAX_COPY_DEPTH + 4) {
        return;
    }
    struct stat st;
    if (lstat(path, &st) != 0) {
        return;
    }
    if (S_ISDIR(st.st_mode)) {
        DIR *dir = opendir(path);
        if (dir != NULL) {
            struct dirent *entry;
            while ((entry = readdir(dir)) != NULL) {
                if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
                    continue;
                }
                char child[1536];
                int len = snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
                if (len > 0 && (size_t)len < sizeof(child)) {
                    remove_tree_cleanup(child, depth + 1);
                }
            }
            closedir(dir);
        }
        rmdir(path);
    } else {
        unlink(path);
    }
}

static int copy_dir_internal(const char *src_path, const char *dst_path, int depth)
{
    if (depth > MAX_COPY_DEPTH) {
        return SS_ERR_INVALID;
    }

    if (mkdir(dst_path, 0755) != 0) {
        if (errno == EEXIST) {
            return SS_ERR_EXISTS;
        }
        if (errno == ENOSPC || errno == EDQUOT) {
            return SS_ERR_FULL;
        }
        return SS_ERR_IO;
    }

    DIR *dir = opendir(src_path);
    if (dir == NULL) {
        rmdir(dst_path);
        return SS_ERR_IO;
    }

    int rc = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        if (has_part_suffix(entry->d_name)) {
            continue;
        }

        char child_src[1536];
        char child_dst[1536];
        int slen = snprintf(child_src, sizeof(child_src), "%s/%s", src_path, entry->d_name);
        int dlen = snprintf(child_dst, sizeof(child_dst), "%s/%s", dst_path, entry->d_name);
        if (slen < 0 || (size_t)slen >= sizeof(child_src) ||
            dlen < 0 || (size_t)dlen >= sizeof(child_dst)) {
            rc = SS_ERR_INVALID;
            break;
        }

        struct stat cst;
        if (lstat(child_src, &cst) != 0) {
            rc = SS_ERR_IO;
            break;
        }
        if (S_ISLNK(cst.st_mode)) {
            continue;
        }
        if (S_ISREG(cst.st_mode)) {
            rc = copy_file_internal(child_src, child_dst);
        } else if (S_ISDIR(cst.st_mode)) {
            rc = copy_dir_internal(child_src, child_dst, depth + 1);
        } else {
            continue;
        }

        if (rc != 0) {
            break;
        }
    }

    closedir(dir);
    if (rc != 0) {
        remove_tree_cleanup(dst_path, 0);
        return rc;
    }
    return 0;
}

// Move a file or directory within the same group using rename()
int storage_move(int group_id, const char *src, const char *dst)
{
    if (group_id <= 0 || !validate_relpath(src) || !validate_relpath(dst)) {
        return SS_ERR_INVALID;
    }

    char src_path[1024];
    int rc = resolve_group_path(group_id, src, src_path, sizeof(src_path));
    if (rc != 0) {
        return rc;
    }

    struct stat src_st;
    if (lstat(src_path, &src_st) != 0) {
        return (errno == ENOENT) ? SS_ERR_NOT_FOUND : SS_ERR_IO;
    }
    if (S_ISLNK(src_st.st_mode) || (!S_ISREG(src_st.st_mode) && !S_ISDIR(src_st.st_mode))) {
        return SS_ERR_INVALID;
    }

    if (S_ISDIR(src_st.st_mode) && is_same_or_subpath(src, dst)) {
        return SS_ERR_INVALID;
    }

    char dst_path[1024];
    rc = resolve_group_path(group_id, dst, dst_path, sizeof(dst_path));
    if (rc != 0) {
        return rc;
    }

    struct stat dst_st;
    if (lstat(dst_path, &dst_st) == 0) {
        if (S_ISLNK(dst_st.st_mode)) {
            return SS_ERR_INVALID;
        }
        return SS_ERR_EXISTS;
    }
    if (errno != ENOENT) {
        return SS_ERR_IO;
    }

    if (rename(src_path, dst_path) != 0) {
        if (errno == ENOENT) {
            return SS_ERR_NOT_FOUND;
        }
        if (errno == EEXIST || errno == ENOTEMPTY) {
            return SS_ERR_EXISTS;
        }
        if (errno == EINVAL) {
            return SS_ERR_INVALID;
        }
        return SS_ERR_IO;
    }

    return 0;
}

// Copy a file or directory tree within the same group (preserves source, skips symlinks and .part)
int storage_copy(int group_id, const char *src, const char *dst)
{
    if (group_id <= 0 || !validate_relpath(src) || !validate_relpath(dst)) {
        return SS_ERR_INVALID;
    }

    char src_path[1024];
    int rc = resolve_group_path(group_id, src, src_path, sizeof(src_path));
    if (rc != 0) {
        return rc;
    }

    struct stat src_st;
    if (lstat(src_path, &src_st) != 0) {
        return (errno == ENOENT) ? SS_ERR_NOT_FOUND : SS_ERR_IO;
    }
    if (S_ISLNK(src_st.st_mode) || (!S_ISREG(src_st.st_mode) && !S_ISDIR(src_st.st_mode))) {
        return SS_ERR_INVALID;
    }

    if (S_ISDIR(src_st.st_mode) && is_same_or_subpath(src, dst)) {
        return SS_ERR_INVALID;
    }

    char dst_path[1024];
    rc = resolve_group_path(group_id, dst, dst_path, sizeof(dst_path));
    if (rc != 0) {
        return rc;
    }

    struct stat dst_st;
    if (lstat(dst_path, &dst_st) == 0) {
        if (S_ISLNK(dst_st.st_mode)) {
            return SS_ERR_INVALID;
        }
        return SS_ERR_EXISTS;
    }
    if (errno != ENOENT) {
        return SS_ERR_IO;
    }

    if (S_ISREG(src_st.st_mode)) {
        return copy_file_internal(src_path, dst_path);
    }
    return copy_dir_internal(src_path, dst_path, 0);
}
