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

    // Cleanup remaining file
    assert(storage_delete(gid, "other.txt") == 0);
}

static void create_binary_file(const char *path, const unsigned char *data, size_t len)
{
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    if (len > 0) {
        assert(fwrite(data, 1, len, fp) == len);
    }
    fclose(fp);
}

static void assert_binary_file(const char *path, const unsigned char *expected, size_t len)
{
    struct stat st;
    assert(lstat(path, &st) == 0 && S_ISREG(st.st_mode));
    assert((size_t)st.st_size == len);
    FILE *fp = fopen(path, "rb");
    assert(fp != NULL);
    if (len > 0) {
        unsigned char *buf = malloc(len);
        assert(buf != NULL);
        assert(fread(buf, 1, len, fp) == len);
        assert(memcmp(buf, expected, len) == 0);
        free(buf);
    }
    fclose(fp);
}

static void test_storage_copy_and_move_unit(int gid)
{
    char p1[512], p2[512], p3[512], p4[512], p5[512];
    struct stat st;

    // 1. Empty file (0 bytes): COPY preserves source, MOVE removes source
    snprintf(p1, sizeof(p1), "storage/groups/%d/empty.bin", gid);
    snprintf(p2, sizeof(p2), "storage/groups/%d/empty_copy.bin", gid);
    snprintf(p3, sizeof(p3), "storage/groups/%d/empty_moved.bin", gid);
    create_binary_file(p1, NULL, 0);
    assert(storage_copy(gid, "empty.bin", "empty_copy.bin") == 0);
    assert_binary_file(p1, NULL, 0);
    assert_binary_file(p2, NULL, 0);
    assert(storage_move(gid, "empty_copy.bin", "empty_moved.bin") == 0);
    assert(lstat(p2, &st) != 0);
    assert_binary_file(p3, NULL, 0);

    // 2. Large binary file (> 64 KiB): COPY and MOVE preserve every byte
    const size_t big_len = 65536 + 1029;
    unsigned char *big = malloc(big_len);
    assert(big != NULL);
    for (size_t i = 0; i < big_len; i++) {
        big[i] = (unsigned char)((i * 37 + 11) & 0xFF);
    }
    assert(storage_mkdir(gid, "docs") == 0);
    assert(storage_mkdir(gid, "docs/sub") == 0);
    snprintf(p1, sizeof(p1), "storage/groups/%d/docs/big.bin", gid);
    snprintf(p2, sizeof(p2), "storage/groups/%d/docs/sub/note.txt", gid);
    snprintf(p3, sizeof(p3), "storage/groups/%d/docs/temp.part", gid);
    snprintf(p4, sizeof(p4), "storage/groups/%d/docs/sym.txt", gid);
    create_binary_file(p1, big, big_len);
    create_dummy_file(p2, "NestedSubfile");
    create_dummy_file(p3, "PartialShouldSkip");
    assert(symlink("big.bin", p4) == 0);

    // 3. Recursive directory COPY skips .part and symlinks, keeps source intact
    assert(storage_copy(gid, "docs", "backup") == 0);
    snprintf(p5, sizeof(p5), "storage/groups/%d/backup/big.bin", gid);
    assert_binary_file(p5, big, big_len);
    assert_binary_file(p1, big, big_len); // source still intact
    snprintf(p5, sizeof(p5), "storage/groups/%d/backup/sub/note.txt", gid);
    assert_file_content(p5, "NestedSubfile");
    snprintf(p5, sizeof(p5), "storage/groups/%d/backup/temp.part", gid);
    assert(lstat(p5, &st) != 0); // .part must NOT be copied
    snprintf(p5, sizeof(p5), "storage/groups/%d/backup/sym.txt", gid);
    assert(lstat(p5, &st) != 0); // symlink must NOT be copied

    // 4. Duplicate destination -> SS_ERR_EXISTS
    assert(storage_copy(gid, "docs", "backup") == SS_ERR_EXISTS);
    assert(storage_move(gid, "docs/big.bin", "backup/big.bin") == SS_ERR_EXISTS);

    // 5. Forbid moving or copying a directory into itself or its descendant -> SS_ERR_INVALID
    assert(storage_copy(gid, "docs", "docs") == SS_ERR_INVALID);
    assert(storage_copy(gid, "docs", "docs/clone") == SS_ERR_INVALID);
    assert(storage_copy(gid, "docs", "docs/sub/clone") == SS_ERR_INVALID);
    assert(storage_move(gid, "docs", "docs") == SS_ERR_INVALID);
    assert(storage_move(gid, "docs", "docs/inner") == SS_ERR_INVALID);
    assert(storage_move(gid, "docs", "docs/sub/inner") == SS_ERR_INVALID);

    // 6. Missing source or missing parent -> SS_ERR_NOT_FOUND
    assert(storage_copy(gid, "missing.txt", "x.txt") == SS_ERR_NOT_FOUND);
    assert(storage_copy(gid, "docs/big.bin", "no_parent/big.bin") == SS_ERR_NOT_FOUND);
    assert(storage_move(gid, "missing.txt", "x.txt") == SS_ERR_NOT_FOUND);
    assert(storage_move(gid, "docs/big.bin", "no_parent/big.bin") == SS_ERR_NOT_FOUND);

    // 7. Invalid paths & symlinks -> SS_ERR_INVALID
    assert(storage_copy(gid, "../etc", "x") == SS_ERR_INVALID);
    assert(storage_copy(gid, "docs/big.bin", "a//b") == SS_ERR_INVALID);
    assert(storage_copy(gid, "docs/sym.txt", "copied_sym.txt") == SS_ERR_INVALID);
    assert(storage_move(gid, "docs/sym.txt", "moved_sym.txt") == SS_ERR_INVALID);
    assert(storage_copy(gid, "empty.bin", "docs/sym.txt") == SS_ERR_INVALID);
    assert(storage_move(gid, "empty.bin", "docs/sym.txt") == SS_ERR_INVALID);

    // 8. MOVE nested file out and MOVE entire directory
    assert(storage_move(gid, "backup/big.bin", "moved_big.bin") == 0);
    snprintf(p5, sizeof(p5), "storage/groups/%d/backup/big.bin", gid);
    assert(lstat(p5, &st) != 0); // source removed
    snprintf(p5, sizeof(p5), "storage/groups/%d/moved_big.bin", gid);
    assert_binary_file(p5, big, big_len);

    assert(storage_move(gid, "backup", "archive_backup") == 0);
    snprintf(p5, sizeof(p5), "storage/groups/%d/backup", gid);
    assert(lstat(p5, &st) != 0);
    snprintf(p5, sizeof(p5), "storage/groups/%d/archive_backup/sub/note.txt", gid);
    assert_file_content(p5, "NestedSubfile");

    // Cleanup
    free(big);
    unlink(p3); // docs/temp.part
    unlink(p4); // docs/sym.txt
    assert(storage_delete(gid, "docs/sub/note.txt") == 0);
    assert(storage_delete(gid, "docs/sub") == 0);
    assert(storage_delete(gid, "docs/big.bin") == 0);
    assert(storage_delete(gid, "docs") == 0);
    assert(storage_delete(gid, "archive_backup/sub/note.txt") == 0);
    assert(storage_delete(gid, "archive_backup/sub") == 0);
    assert(storage_delete(gid, "archive_backup") == 0);
    assert(storage_delete(gid, "moved_big.bin") == 0);
    assert(storage_delete(gid, "empty.bin") == 0);
    assert(storage_delete(gid, "empty_moved.bin") == 0);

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
    test_storage_copy_and_move_unit(gid);

    puts("STORAGE3 C1 (STORAGE_RENAME, DELETE, COPY & MOVE) TEST PASS");
    return 0;
}
