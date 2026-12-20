#define _POSIX_C_SOURCE 200809L

#include "api.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void create_dummy_file(const char *path, const char *content)
{
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    size_t len = strlen(content);
    if (len > 0) {
        assert(fwrite(content, 1, len, fp) == len);
    }
    fclose(fp);
}

static void assert_file_content(const char *path, const char *expected)
{
    FILE *fp = fopen(path, "rb");
    assert(fp != NULL);
    char buf[256] = {0};
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    assert(n == strlen(expected));
    assert(strcmp(buf, expected) == 0);
}

static void test_storage_rename_unit(int gid)
{
    char draft_path[512];
    char final_path[512];
    char other_path[512];
    char sym_path[512];

    snprintf(draft_path, sizeof(draft_path), "storage/groups/%d/draft.txt", gid);
    snprintf(final_path, sizeof(final_path), "storage/groups/%d/final.txt", gid);
    snprintf(other_path, sizeof(other_path), "storage/groups/%d/other.txt", gid);
    snprintf(sym_path, sizeof(sym_path), "storage/groups/%d/link.txt", gid);

    create_dummy_file(draft_path, "DraftVersion1");
    create_dummy_file(other_path, "KeepOriginal");

    // 1. Valid file rename: draft.txt -> final.txt
    assert(storage_rename(gid, "draft.txt", "final.txt") == 0);
    struct stat st;
    assert(lstat(draft_path, &st) != 0);
    assert(lstat(final_path, &st) == 0 && S_ISREG(st.st_mode));
    assert_file_content(final_path, "DraftVersion1");

    // 2. Valid directory rename: docs -> archive
    assert(storage_mkdir(gid, "docs") == 0);
    assert(storage_rename(gid, "docs", "archive") == 0);

    // 3. Missing source -> SS_ERR_NOT_FOUND
    assert(storage_rename(gid, "draft.txt", "new.txt") == SS_ERR_NOT_FOUND);
    assert(storage_rename(gid, "nonexistent_dir", "dir2") == SS_ERR_NOT_FOUND);
    assert(storage_rename(999888, "a.txt", "b.txt") == SS_ERR_NOT_FOUND);

    // 4. Target already exists (file, directory, or self-rename) -> SS_ERR_EXISTS (no overwrite)
    assert(storage_rename(gid, "final.txt", "other.txt") == SS_ERR_EXISTS);
    assert_file_content(other_path, "KeepOriginal");
    assert(storage_rename(gid, "final.txt", "archive") == SS_ERR_EXISTS);
    assert(storage_rename(gid, "final.txt", "final.txt") == SS_ERR_EXISTS);

    // 5. Invalid names and path traversal -> SS_ERR_INVALID
    assert(storage_rename(0, "final.txt", "a.txt") == SS_ERR_INVALID);
    assert(storage_rename(-1, "final.txt", "a.txt") == SS_ERR_INVALID);
    assert(storage_rename(gid, NULL, "a.txt") == SS_ERR_INVALID);
    assert(storage_rename(gid, "final.txt", NULL) == SS_ERR_INVALID);
    assert(storage_rename(gid, "", "a.txt") == SS_ERR_INVALID);
    assert(storage_rename(gid, "final.txt", "") == SS_ERR_INVALID);
    assert(storage_rename(gid, "../outside", "a.txt") == SS_ERR_INVALID);
    assert(storage_rename(gid, "final.txt", "../outside") == SS_ERR_INVALID);
    assert(storage_rename(gid, "sub/file.txt", "a.txt") == SS_ERR_INVALID);
    assert(storage_rename(gid, "final.txt", "sub/file.txt") == SS_ERR_INVALID);
    assert(storage_rename(gid, ".", "a.txt") == SS_ERR_INVALID);
    assert(storage_rename(gid, "..", "a.txt") == SS_ERR_INVALID);
    assert(storage_rename(gid, "final.txt", "temp.part") == SS_ERR_INVALID);
    assert(storage_rename(gid, "temp.part", "a.txt") == SS_ERR_INVALID);

    char long_name[70];
    memset(long_name, 'x', 65);
    long_name[65] = '\0';
    assert(storage_rename(gid, "final.txt", long_name) == SS_ERR_INVALID);
    assert(storage_rename(gid, long_name, "a.txt") == SS_ERR_INVALID);

    // 6. Symlink rejection -> SS_ERR_INVALID
    assert(symlink("final.txt", sym_path) == 0);
    assert(storage_rename(gid, "link.txt", "renamed_link.txt") == SS_ERR_INVALID);
    // Target cannot be a symlink either -> SS_ERR_INVALID
    assert(storage_rename(gid, "final.txt", "link.txt") == SS_ERR_INVALID);
    unlink(sym_path);

    // 7. Nested paths: existing parent succeeds, missing parent -> SS_ERR_NOT_FOUND,
    //    symlink parent -> SS_ERR_INVALID
    assert(storage_mkdir(gid, "nested") == 0);
    char nested_src[512];
    char nested_dst[512];
    snprintf(nested_src, sizeof(nested_src), "storage/groups/%d/nested/a.txt", gid);
    snprintf(nested_dst, sizeof(nested_dst), "storage/groups/%d/nested/b.txt", gid);
    create_dummy_file(nested_src, "NestedData");
    assert(storage_rename(gid, "nested/a.txt", "nested/b.txt") == 0);
    assert(lstat(nested_src, &st) != 0);
    assert_file_content(nested_dst, "NestedData");
    assert(storage_rename(gid, "missing_dir/a.txt", "missing_dir/b.txt") == SS_ERR_NOT_FOUND);

    char sym_dir[512];
    snprintf(sym_dir, sizeof(sym_dir), "storage/groups/%d/symdir", gid);
    assert(symlink("nested", sym_dir) == 0);
    assert(storage_rename(gid, "symdir/b.txt", "symdir/c.txt") == SS_ERR_INVALID);
    unlink(sym_dir);
    assert(storage_delete(gid, "nested/b.txt") == 0);
    assert(storage_delete(gid, "nested") == 0);
}

static void test_storage_delete_unit(int gid)
{
    char final_path[512];
    char other_path[512];
    char archive_path[512];
    char nonempty_dir[512];
    char child_file[512];
    char sym_path[512];

    snprintf(final_path, sizeof(final_path), "storage/groups/%d/final.txt", gid);
    snprintf(other_path, sizeof(other_path), "storage/groups/%d/other.txt", gid);
    snprintf(archive_path, sizeof(archive_path), "storage/groups/%d/archive", gid);
    snprintf(nonempty_dir, sizeof(nonempty_dir), "storage/groups/%d/non_empty_dir", gid);
    snprintf(child_file, sizeof(child_file), "storage/groups/%d/non_empty_dir/child.txt", gid);
    snprintf(sym_path, sizeof(sym_path), "storage/groups/%d/link.txt", gid);

    // 1. Delete regular file -> 0
    assert(storage_delete(gid, "final.txt") == 0);
    struct stat st;
    assert(lstat(final_path, &st) != 0);

    // 2. Delete already deleted / non-existent item -> SS_ERR_NOT_FOUND
    assert(storage_delete(gid, "final.txt") == SS_ERR_NOT_FOUND);
    assert(storage_delete(999888, "other.txt") == SS_ERR_NOT_FOUND);

    // 3. Delete empty directory -> 0
    assert(storage_delete(gid, "archive") == 0);
    assert(lstat(archive_path, &st) != 0);

    // 4. Delete non-empty directory -> SS_ERR_NOT_EMPTY (must NOT delete recursively)
    assert(storage_mkdir(gid, "non_empty_dir") == 0);
    create_dummy_file(child_file, "ChildData");
    assert(storage_delete(gid, "non_empty_dir") == SS_ERR_NOT_EMPTY);
    assert(lstat(nonempty_dir, &st) == 0 && S_ISDIR(st.st_mode));
    assert(lstat(child_file, &st) == 0 && S_ISREG(st.st_mode));

    // After removing child file, directory becomes empty and can be deleted
    unlink(child_file);
    assert(storage_delete(gid, "non_empty_dir") == 0);
    assert(lstat(nonempty_dir, &st) != 0);

    // 5. Symlink rejection -> SS_ERR_INVALID (neither symlink nor target is deleted)
    assert(symlink("other.txt", sym_path) == 0);
    assert(storage_delete(gid, "link.txt") == SS_ERR_INVALID);
    assert(lstat(sym_path, &st) == 0 && S_ISLNK(st.st_mode));
    assert(lstat(other_path, &st) == 0 && S_ISREG(st.st_mode));
    unlink(sym_path);

    // 6. Invalid names & path traversal -> SS_ERR_INVALID
    assert(storage_delete(0, "other.txt") == SS_ERR_INVALID);
    assert(storage_delete(-1, "other.txt") == SS_ERR_INVALID);
    assert(storage_delete(gid, NULL) == SS_ERR_INVALID);
    assert(storage_delete(gid, "") == SS_ERR_INVALID);
    assert(storage_delete(gid, ".") == SS_ERR_INVALID);
    assert(storage_delete(gid, "..") == SS_ERR_INVALID);
    assert(storage_delete(gid, "../outside") == SS_ERR_INVALID);
    assert(storage_delete(gid, "a//b") == SS_ERR_INVALID);
    assert(storage_delete(gid, "/abs") == SS_ERR_INVALID);
    assert(storage_delete(gid, "a/b") == SS_ERR_NOT_FOUND);
    assert(storage_delete(gid, "file.part") == SS_ERR_INVALID);
    assert(storage_delete(gid, "a.part/file.txt") == SS_ERR_INVALID);

    // Cleanup remaining file and group directory
    assert(storage_delete(gid, "other.txt") == 0);
    char group_dir[512];
    snprintf(group_dir, sizeof(group_dir), "storage/groups/%d", gid);
    rmdir(group_dir);
}

int main(void)
{
    int gid = 400000 + (int)getpid();
    assert(storage_create_group(gid) == 0);

    test_storage_rename_unit(gid);
    test_storage_delete_unit(gid);

    puts("STORAGE3 C1 (STORAGE_RENAME & STORAGE_DELETE) TEST PASS");
    return 0;
}
