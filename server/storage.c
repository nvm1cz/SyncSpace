#define _POSIX_C_SOURCE 200809L

#include "api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <unistd.h>
#include <errno.h>

#define STORAGE_ROOT "storage"
#define GROUPS_DIR   "storage/groups"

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

// Validate folder/file name: 1-64 chars [A-Za-z0-9._-], reject ., .., and *.part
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

// Create a direct subfolder under group root: storage/groups/<group_id>/<rel>
int storage_mkdir(int group_id, const char *rel)
{
    if (group_id <= 0 || rel == NULL) {
        return SS_ERR_INVALID;
    }

    if (!validate_name(rel)) {
        return SS_ERR_INVALID;
    }

    char group_path[512];
    snprintf(group_path, sizeof(group_path), "%s/%d", GROUPS_DIR, group_id);

    struct stat st;
    if (stat(group_path, &st) != 0 || !S_ISDIR(st.st_mode)) {
        return SS_ERR_IO;
    }

    char path[1024];
    int len = snprintf(path, sizeof(path), "%s/%s", group_path, rel);
    if (len < 0 || (size_t)len >= sizeof(path)) {
        return SS_ERR_INVALID;
    }

    if (stat(path, &st) == 0) {
        return SS_ERR_EXISTS;
    }

    if (mkdir(path, 0755) != 0) {
        if (errno == EEXIST) {
            return SS_ERR_EXISTS;
        }
        return SS_ERR_IO;
    }

    return 0;
}

// List items in group root directory (rel must be "." in Week 1)
int storage_list(int group_id, const char *rel, FileInfo *out, int capacity)
{
    if (group_id <= 0 || rel == NULL || out == NULL || capacity <= 0) {
        return SS_ERR_INVALID;
    }

    if (strcmp(rel, ".") != 0) {
        return SS_ERR_INVALID;
    }

    char dir_path[512];
    snprintf(dir_path, sizeof(dir_path), "%s/%d", GROUPS_DIR, group_id);

    DIR *dir = opendir(dir_path);
    if (!dir) {
        return SS_ERR_INVALID;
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

        char item_path[1024];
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

// Rename a file or directory directly under group root: storage/groups/<group_id>/
int storage_rename(int group_id, const char *old_name, const char *new_name)
{
    if (group_id <= 0 || !validate_name(old_name) || !validate_name(new_name)) {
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
    if (S_ISLNK(st.st_mode)) return SS_ERR_INVALID;
    if (!S_ISDIR(st.st_mode)) {
        return SS_ERR_IO;
    }

    char old_path[1024];
    len = snprintf(old_path, sizeof(old_path), "%s/%s", group_path, old_name);
    if (len < 0 || (size_t)len >= sizeof(old_path)) {
        return SS_ERR_INVALID;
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

    char new_path[1024];
    len = snprintf(new_path, sizeof(new_path), "%s/%s", group_path, new_name);
    if (len < 0 || (size_t)len >= sizeof(new_path)) {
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

// Delete a file or an empty directory directly under group root: storage/groups/<group_id>/
int storage_delete(int group_id, const char *name)
{
    if (group_id <= 0 || !validate_name(name)) {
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
    if (S_ISLNK(st.st_mode)) return SS_ERR_INVALID;
    if (!S_ISDIR(st.st_mode)) {
        return SS_ERR_IO;
    }

    char target_path[1024];
    len = snprintf(target_path, sizeof(target_path), "%s/%s", group_path, name);
    if (len < 0 || (size_t)len >= sizeof(target_path)) {
        return SS_ERR_INVALID;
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
