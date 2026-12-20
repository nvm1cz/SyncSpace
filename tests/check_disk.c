#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/stat.h>

/* Inject one filesystem fault at a time. Real calls handle all other paths. */
static int rename_error, mkdir_error, write_error, read_error, delete_error;
static int fake_rename(const char *a, const char *b)
{
    if (!rename_error) return rename(a, b);
    errno = rename_error;
    return -1;
}
static int fake_mkdir(const char *p, mode_t mode)
{
    if (!mkdir_error) return mkdir(p, mode);
    errno = mkdir_error;
    return -1;
}
static ssize_t fake_write(int fd, const void *data, size_t len)
{
    if (!write_error) return write(fd, data, len);
    errno = write_error;
    write_error = 0;
    return -1;
}
static ssize_t fake_read(int fd, void *data, size_t len)
{
    if (!read_error) return read(fd, data, len);
    errno = read_error;
    read_error = 0;
    return -1;
}
static int fake_delete(const char *p, int directory)
{
    if (!delete_error) return directory ? rmdir(p) : unlink(p);
    errno = delete_error;
    return -1;
}
#define rename fake_rename
#define mkdir fake_mkdir
#define read fake_read
#define write fake_write
#define unlink(p) fake_delete(p, 0)
#define rmdir(p) fake_delete(p, 1)
#include "../server/storage.c"

int main(void)
{
    mkdir_error = EACCES;
    assert(storage_create_group(1) == SS_ERR_IO);
    mkdir_error = 0;
    assert(storage_create_group(1) == 0);
    assert(storage_mkdir(1, "folder") == 0);
    FILE *f = fopen("storage/groups/1/folder/item", "w");
    assert(f && fputs("hello", f) >= 0 && fclose(f) == 0);
    const char *source = "folder/item";
    int errors[] = {ENOENT, EEXIST, EINVAL, EIO};
    int results[] = {SS_ERR_NOT_FOUND, SS_ERR_EXISTS, SS_ERR_INVALID, SS_ERR_IO};
    for (int i = 0; i < 4; i++) {
        rename_error = errors[i];
        assert(storage_move(1, source, "new") == results[i]);
        assert(storage_rename(1, source, "folder/new") == results[i]);
    }
    rename_error = 0;
    for (int i = 0; i < 2; i++) {
        delete_error = i ? EIO : ENOENT;
        assert(storage_delete(1, source) == (i ? SS_ERR_IO : SS_ERR_NOT_FOUND));
        assert(storage_delete(1, "folder") == (i ? SS_ERR_IO : SS_ERR_NOT_FOUND));
    }
    delete_error = 0;
    mkdir_error = EEXIST;
    assert(storage_mkdir(1, "x") == SS_ERR_EXISTS);
    assert(storage_copy(1, "folder", "x") == SS_ERR_EXISTS);
    mkdir_error = ENOENT;
    assert(storage_mkdir(1, "x") == SS_ERR_NOT_FOUND);
    mkdir_error = ENOSPC;
    assert(storage_copy(1, "folder", "x") == SS_ERR_FULL);
    mkdir_error = EACCES;
    assert(storage_create_group(2) == SS_ERR_IO);
    assert(storage_mkdir(1, "x") == SS_ERR_IO);
    assert(storage_copy(1, "folder", "x") == SS_ERR_IO);
    mkdir_error = 0;

    write_error = ENOSPC;
    assert(storage_copy(1, "folder", "backup") == SS_ERR_FULL);
    assert(access("storage/groups/1/backup", F_OK) == -1);
    write_error = EIO;
    assert(storage_copy(1, source, "new") == SS_ERR_IO);
    read_error = EIO;
    assert(storage_copy(1, source, "new") == SS_ERR_IO);
    assert(access("storage/groups/1/new", F_OK) == -1);
    read_error = write_error = EINTR;
    assert(storage_copy(1, source, "new") == 0);
    f = fopen("storage/groups/1/new", "r");
    char buf[8];
    assert(f && fgets(buf, sizeof(buf), f) && !strcmp(buf, "hello"));
    fclose(f);
    assert(copy_file_internal("missing", "dest") == SS_ERR_NOT_FOUND);
    assert(copy_file_internal("storage/groups/1/new", "storage/groups/1/new") == SS_ERR_EXISTS);
    assert(copy_file_internal("storage/groups/1/new", "missing/path") == SS_ERR_IO);
    assert(copy_dir_internal("missing", "tmpdir", 0) == SS_ERR_IO);
    assert(access("tmpdir", F_OK) < 0);
    assert(copy_dir_internal("a", "b", MAX_COPY_DEPTH + 1) == SS_ERR_INVALID);
    assert(!validate_name(NULL) && !validate_name(""));
    assert(resolve_group_path(1, "x", buf, sizeof(buf)) == SS_ERR_INVALID);
    puts("DISK FAILURE AND CLEANUP PASS");
}
