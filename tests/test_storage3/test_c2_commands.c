#define _POSIX_C_SOURCE 200809L

#include "api.h"
#include "net.h"
#include "commands_storage.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

extern void mock_groups_reset(void);
extern void mock_groups_set_role(int user_id, int group_id, int role);

static void make_socket_pair(int sv[2])
{
    int rc = socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    assert(rc == 0);
}

static void assert_recv_line_eq(int sock, const char *expected)
{
    char buf[MAX_LINE];
    int n = recv_line(sock, buf, sizeof(buf));
    assert(n > 0);
    assert(strcmp(buf, expected) == 0);
}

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

static void test_owner_only_access_control(int gid)
{
    int sv[2];
    make_socket_pair(sv);

    // uid=1 -> leader (role=2), uid=2 -> member (role=1), uid=3 -> outsider (role=0)
    mock_groups_set_role(1, gid, 2);
    mock_groups_set_role(2, gid, 1);
    mock_groups_set_role(3, gid, 0);
    mock_groups_set_role(1, 999999, -1);

    char draft_path[512];
    snprintf(draft_path, sizeof(draft_path), "storage/groups/%d/draft.txt", gid);
    create_dummy_file(draft_path, "ImportantData");

    // 1. Unauthenticated user (uid <= 0) -> ERR|AUTH_REQUIRED
    assert(cmd_rename(sv[0], -1, gid, "draft.txt", "hacked.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|AUTH_REQUIRED\n");
    assert(cmd_delete(sv[0], 0, gid, "draft.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|AUTH_REQUIRED\n");
    assert(cmd_copy(sv[0], -1, gid, "draft.txt", "copy.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|AUTH_REQUIRED\n");
    assert(cmd_move(sv[0], 0, gid, "draft.txt", "move.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|AUTH_REQUIRED\n");

    // 2. Invalid gid (gid <= 0) -> ERR|BAD_REQUEST
    assert(cmd_rename(sv[0], 1, 0, "draft.txt", "new.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|BAD_REQUEST\n");
    assert(cmd_delete(sv[0], 1, -5, "draft.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|BAD_REQUEST\n");
    assert(cmd_copy(sv[0], 1, 0, "draft.txt", "copy.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|BAD_REQUEST\n");
    assert(cmd_move(sv[0], 1, -5, "draft.txt", "move.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|BAD_REQUEST\n");

    // 3. Non-existent group (role == -1) -> ERR|NOT_FOUND
    assert(cmd_rename(sv[0], 1, 999999, "draft.txt", "new.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|NOT_FOUND\n");
    assert(cmd_delete(sv[0], 1, 999999, "draft.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|NOT_FOUND\n");
    assert(cmd_copy(sv[0], 1, 999999, "draft.txt", "copy.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|NOT_FOUND\n");
    assert(cmd_move(sv[0], 1, 999999, "draft.txt", "move.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|NOT_FOUND\n");

    // 4. Outsider (role == 0) -> ERR|FORBIDDEN
    assert(cmd_rename(sv[0], 3, gid, "draft.txt", "new.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|FORBIDDEN\n");
    assert(cmd_delete(sv[0], 3, gid, "draft.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|FORBIDDEN\n");
    assert(cmd_copy(sv[0], 3, gid, "draft.txt", "copy.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|FORBIDDEN\n");
    assert(cmd_move(sv[0], 3, gid, "draft.txt", "move.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|FORBIDDEN\n");

    // 5. Regular Member (role == 1) -> ERR|FORBIDDEN (only Owner role == 2 allowed!)
    assert(cmd_rename(sv[0], 2, gid, "draft.txt", "member_rename.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|FORBIDDEN\n");
    assert(cmd_delete(sv[0], 2, gid, "draft.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|FORBIDDEN\n");
    assert(cmd_copy(sv[0], 2, gid, "draft.txt", "member_copy.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|FORBIDDEN\n");
    assert(cmd_move(sv[0], 2, gid, "draft.txt", "member_move.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|FORBIDDEN\n");

    // Verify draft.txt is still intact on disk
    struct stat st;
    assert(lstat(draft_path, &st) == 0 && S_ISREG(st.st_mode));

    close(sv[0]);
    close(sv[1]);
}

static void test_owner_rename_and_delete_handlers(int gid)
{
    int sv[2];
    make_socket_pair(sv);
    mock_groups_set_role(1, gid, 2); // Owner

    char conflict_path[512];
    char nonempty_child[512];
    char sym_path[512];
    snprintf(conflict_path, sizeof(conflict_path), "storage/groups/%d/existing.txt", gid);
    snprintf(nonempty_child, sizeof(nonempty_child), "storage/groups/%d/non_empty_dir/item.txt", gid);
    snprintf(sym_path, sizeof(sym_path), "storage/groups/%d/sym.txt", gid);

    create_dummy_file(conflict_path, "ExistingFile");

    // 1. RENAME|gid|draft.txt|final.txt -> OK|RENAME
    assert(cmd_rename(sv[0], 1, gid, "draft.txt", "final.txt") == 0);
    assert_recv_line_eq(sv[1], "OK|RENAME\n");

    // 2. RENAME source not found -> ERR|NOT_FOUND
    assert(cmd_rename(sv[0], 1, gid, "draft.txt", "final2.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|NOT_FOUND\n");

    // 3. RENAME target already exists -> ERR|EXISTS
    assert(cmd_rename(sv[0], 1, gid, "final.txt", "existing.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|EXISTS\n");

    // 4. RENAME invalid name / path traversal / symlink -> ERR|BAD_REQUEST
    assert(cmd_rename(sv[0], 1, gid, "../final.txt", "a.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|BAD_REQUEST\n");
    assert(cmd_rename(sv[0], 1, gid, "final.txt", "sub/a.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|BAD_REQUEST\n");
    assert(cmd_rename(sv[0], 1, gid, "final.txt", "upload.part") == 0);
    assert_recv_line_eq(sv[1], "ERR|BAD_REQUEST\n");

    assert(symlink("final.txt", sym_path) == 0);
    assert(cmd_rename(sv[0], 1, gid, "sym.txt", "sym_renamed.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|BAD_REQUEST\n");

    // 5. DELETE symlink -> ERR|BAD_REQUEST
    assert(cmd_delete(sv[0], 1, gid, "sym.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|BAD_REQUEST\n");
    unlink(sym_path);

    // 6. DELETE invalid name -> ERR|BAD_REQUEST
    assert(cmd_delete(sv[0], 1, gid, "../outside") == 0);
    assert_recv_line_eq(sv[1], "ERR|BAD_REQUEST\n");
    assert(cmd_delete(sv[0], 1, gid, "temp.part") == 0);
    assert_recv_line_eq(sv[1], "ERR|BAD_REQUEST\n");

    // 7. DELETE|gid|non_empty_dir -> ERR|NOT_EMPTY
    assert(cmd_mkdir(sv[0], 1, gid, "non_empty_dir") == 0);
    assert_recv_line_eq(sv[1], "OK|MKDIR\n");
    create_dummy_file(nonempty_child, "InsideDir");

    assert(cmd_delete(sv[0], 1, gid, "non_empty_dir") == 0);
    assert_recv_line_eq(sv[1], "ERR|NOT_EMPTY\n");

    // 8. DELETE empty directory after removing child -> OK|DELETE
    unlink(nonempty_child);
    assert(cmd_delete(sv[0], 1, gid, "non_empty_dir") == 0);
    assert_recv_line_eq(sv[1], "OK|DELETE\n");

    // 9. DELETE|gid|final.txt -> OK|DELETE, and second delete -> ERR|NOT_FOUND
    assert(cmd_delete(sv[0], 1, gid, "final.txt") == 0);
    assert_recv_line_eq(sv[1], "OK|DELETE\n");
    assert(cmd_delete(sv[0], 1, gid, "final.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|NOT_FOUND\n");

    // 10. COPY and MOVE TCP handler tests (files, folders, duplicates, errors)
    assert(cmd_mkdir(sv[0], 1, gid, "docs") == 0);
    assert_recv_line_eq(sv[1], "OK|MKDIR\n");
    char doc_file[512];
    snprintf(doc_file, sizeof(doc_file), "storage/groups/%d/docs/a.txt", gid);
    create_dummy_file(doc_file, "CopyMovePayload");

    assert(cmd_copy(sv[0], 1, gid, "docs", "backup") == 0);
    assert_recv_line_eq(sv[1], "OK|COPY\n");
    assert(cmd_copy(sv[0], 1, gid, "docs", "backup") == 0);
    assert_recv_line_eq(sv[1], "ERR|EXISTS\n");
    assert(cmd_copy(sv[0], 1, gid, "docs", "docs/sub") == 0);
    assert_recv_line_eq(sv[1], "ERR|BAD_REQUEST\n");
    assert(cmd_copy(sv[0], 1, gid, "missing", "backup2") == 0);
    assert_recv_line_eq(sv[1], "ERR|NOT_FOUND\n");

    assert(cmd_move(sv[0], 1, gid, "backup/a.txt", "b.txt") == 0);
    assert_recv_line_eq(sv[1], "OK|MOVE\n");
    assert(cmd_move(sv[0], 1, gid, "backup/a.txt", "c.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|NOT_FOUND\n");
    assert(cmd_move(sv[0], 1, gid, "docs", "docs/nested") == 0);
    assert_recv_line_eq(sv[1], "ERR|BAD_REQUEST\n");
    assert(cmd_move(sv[0], 1, gid, "docs/a.txt", "b.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|EXISTS\n");
    assert(cmd_move(sv[0], 1, gid, "docs/a.txt", "missing_dir/c.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|NOT_FOUND\n");

    // Cleanup remaining files and directories
    assert(cmd_delete(sv[0], 1, gid, "b.txt") == 0);
    assert_recv_line_eq(sv[1], "OK|DELETE\n");
    assert(cmd_delete(sv[0], 1, gid, "backup") == 0);
    assert_recv_line_eq(sv[1], "OK|DELETE\n");
    assert(cmd_delete(sv[0], 1, gid, "docs/a.txt") == 0);
    assert_recv_line_eq(sv[1], "OK|DELETE\n");
    assert(cmd_delete(sv[0], 1, gid, "docs") == 0);
    assert_recv_line_eq(sv[1], "OK|DELETE\n");
    assert(cmd_delete(sv[0], 1, gid, "existing.txt") == 0);
    assert_recv_line_eq(sv[1], "OK|DELETE\n");

    close(sv[0]);
    close(sv[1]);

    char group_dir[512];
    snprintf(group_dir, sizeof(group_dir), "storage/groups/%d", gid);
    rmdir(group_dir);
}

int main(void)
{
    mock_groups_reset();

    int gid = 500000 + (int)getpid();
    assert(storage_create_group(gid) == 0);

    test_owner_only_access_control(gid);
    test_owner_rename_and_delete_handlers(gid);

    puts("STORAGE3 C2 (CMD_RENAME & CMD_DELETE HANDLERS) TEST PASS");
    return 0;
}
