#define _POSIX_C_SOURCE 200809L

/*
 * Week 3 File Management Unit & TCP Handler Test Suite (Member 3)
 * Covers:
 * - storage_rename() and storage_delete() filesystem semantics
 * - Symlink rejection, path traversal prevention, no-overwrite guarantee
 * - Empty vs non-empty directory deletion (SS_ERR_NOT_EMPTY / ERR|NOT_EMPTY)
 * - Owner-only (role == 2) access control for cmd_rename() and cmd_delete()
 * - Regression & full workflow with UPLOAD -> RENAME -> LIST_FILES -> DOWNLOAD -> DELETE
 */

#include "api.h"
#include "net.h"
#include "transfer.h"
#include "commands_storage.h"

#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

extern void mock_groups_reset(void);
extern void mock_groups_set_role(int user_id, int group_id, int role);

typedef struct {
    int sock;
    int uid;
    int gid;
    const char *name;
    unsigned long long size;
    int result;
} UploadTask;

typedef struct {
    int sock;
    int uid;
    int gid;
    const char *name;
    int result;
} DownloadTask;

static void *upload_server_thread(void *arg)
{
    UploadTask *task = (UploadTask *)arg;
    task->result = cmd_upload(task->sock, task->uid, task->gid,
                              task->name, task->size);
    return NULL;
}

static void *download_server_thread(void *arg)
{
    DownloadTask *task = (DownloadTask *)arg;
    task->result = cmd_download(task->sock, task->uid, task->gid, task->name);
    return NULL;
}

static void make_socket_pair(int sv[2])
{
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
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

static void test_storage_layer_unit(int gid)
{
    char draft_path[512];
    char final_path[512];
    char other_path[512];
    char sym_path[512];
    char child_path[512];

    snprintf(draft_path, sizeof(draft_path), "storage/groups/%d/draft.txt", gid);
    snprintf(final_path, sizeof(final_path), "storage/groups/%d/final.txt", gid);
    snprintf(other_path, sizeof(other_path), "storage/groups/%d/other.txt", gid);
    snprintf(sym_path, sizeof(sym_path), "storage/groups/%d/link.txt", gid);
    snprintf(child_path, sizeof(child_path), "storage/groups/%d/non_empty_dir/child.txt", gid);

    create_dummy_file(draft_path, "DraftPayload");
    create_dummy_file(other_path, "OtherPayload");

    // 1. Valid file and directory rename
    assert(storage_rename(gid, "draft.txt", "final.txt") == 0);
    assert(storage_mkdir(gid, "docs") == 0);
    assert(storage_rename(gid, "docs", "archive") == 0);

    // 2. Source not found -> SS_ERR_NOT_FOUND
    assert(storage_rename(gid, "draft.txt", "x.txt") == SS_ERR_NOT_FOUND);
    assert(storage_delete(gid, "draft.txt") == SS_ERR_NOT_FOUND);
    assert(storage_rename(999777, "a.txt", "b.txt") == SS_ERR_NOT_FOUND);
    assert(storage_delete(999777, "a.txt") == SS_ERR_NOT_FOUND);

    // 3. Target already exists -> SS_ERR_EXISTS
    assert(storage_rename(gid, "final.txt", "other.txt") == SS_ERR_EXISTS);
    assert(storage_rename(gid, "final.txt", "archive") == SS_ERR_EXISTS);
    assert(storage_rename(gid, "final.txt", "final.txt") == SS_ERR_EXISTS);

    // 4. Invalid names and path traversal -> SS_ERR_INVALID
    assert(storage_rename(0, "final.txt", "a.txt") == SS_ERR_INVALID);
    assert(storage_rename(gid, "../outside", "a.txt") == SS_ERR_INVALID);
    assert(storage_rename(gid, "final.txt", "../outside") == SS_ERR_INVALID);
    assert(storage_rename(gid, "final.txt", "a/b") == SS_ERR_INVALID);
    assert(storage_rename(gid, "final.txt", "temp.part") == SS_ERR_INVALID);
    assert(storage_delete(0, "final.txt") == SS_ERR_INVALID);
    assert(storage_delete(gid, "../outside") == SS_ERR_INVALID);
    assert(storage_delete(gid, "a//b") == SS_ERR_INVALID);
    assert(storage_delete(gid, "a/b") == SS_ERR_NOT_FOUND);
    assert(storage_delete(gid, "temp.part") == SS_ERR_INVALID);

    // 5. Symlink rejection -> SS_ERR_INVALID
    assert(symlink("final.txt", sym_path) == 0);
    assert(storage_rename(gid, "link.txt", "new_link.txt") == SS_ERR_INVALID);
    assert(storage_delete(gid, "link.txt") == SS_ERR_INVALID);
    unlink(sym_path);

    // 6. Non-empty directory delete -> SS_ERR_NOT_EMPTY
    assert(storage_mkdir(gid, "non_empty_dir") == 0);
    create_dummy_file(child_path, "Inside");
    assert(storage_delete(gid, "non_empty_dir") == SS_ERR_NOT_EMPTY);
    unlink(child_path);
    assert(storage_delete(gid, "non_empty_dir") == 0);

    // 7. Delete empty directory and regular files -> 0
    assert(storage_delete(gid, "archive") == 0);
    assert(storage_delete(gid, "final.txt") == 0);
    assert(storage_delete(gid, "other.txt") == 0);
}

static void test_tcp_permissions_and_errors(int gid)
{
    int sv[2];
    make_socket_pair(sv);

    // uid=1: Owner (role 2), uid=2: Member (role 1), uid=3: Outsider (role 0)
    mock_groups_set_role(1, gid, 2);
    mock_groups_set_role(2, gid, 1);
    mock_groups_set_role(3, gid, 0);
    mock_groups_set_role(1, 999999, -1);

    char draft_path[512];
    char child_path[512];
    snprintf(draft_path, sizeof(draft_path), "storage/groups/%d/draft.txt", gid);
    snprintf(child_path, sizeof(child_path), "storage/groups/%d/non_empty_dir/child.txt", gid);
    create_dummy_file(draft_path, "HelloSyncSpace");

    // Guest (uid <= 0) -> ERR|AUTH_REQUIRED
    assert(cmd_rename(sv[0], -1, gid, "draft.txt", "final.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|AUTH_REQUIRED\n");
    assert(cmd_delete(sv[0], 0, gid, "draft.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|AUTH_REQUIRED\n");

    // Missing group -> ERR|NOT_FOUND
    assert(cmd_rename(sv[0], 1, 999999, "draft.txt", "final.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|NOT_FOUND\n");
    assert(cmd_delete(sv[0], 1, 999999, "draft.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|NOT_FOUND\n");

    // Outsider (role 0) -> ERR|FORBIDDEN
    assert(cmd_rename(sv[0], 3, gid, "draft.txt", "final.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|FORBIDDEN\n");
    assert(cmd_delete(sv[0], 3, gid, "draft.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|FORBIDDEN\n");

    // Member (role 1) -> ERR|FORBIDDEN
    assert(cmd_rename(sv[0], 2, gid, "draft.txt", "final.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|FORBIDDEN\n");
    assert(cmd_delete(sv[0], 2, gid, "draft.txt") == 0);
    assert_recv_line_eq(sv[1], "ERR|FORBIDDEN\n");

    // Owner (role 2) -> OK|RENAME & OK|DELETE & ERR|NOT_EMPTY
    assert(cmd_rename(sv[0], 1, gid, "draft.txt", "final.txt") == 0);
    assert_recv_line_eq(sv[1], "OK|RENAME\n");

    assert(cmd_mkdir(sv[0], 1, gid, "non_empty_dir") == 0);
    assert_recv_line_eq(sv[1], "OK|MKDIR\n");
    create_dummy_file(child_path, "NestedData");

    assert(cmd_delete(sv[0], 1, gid, "non_empty_dir") == 0);
    assert_recv_line_eq(sv[1], "ERR|NOT_EMPTY\n");

    unlink(child_path);
    assert(cmd_delete(sv[0], 1, gid, "non_empty_dir") == 0);
    assert_recv_line_eq(sv[1], "OK|DELETE\n");

    assert(cmd_delete(sv[0], 1, gid, "final.txt") == 0);
    assert_recv_line_eq(sv[1], "OK|DELETE\n");

    close(sv[0]);
    close(sv[1]);
}

static void test_full_upload_rename_download_delete_workflow(int gid)
{
    int sv[2];
    make_socket_pair(sv);

    mock_groups_set_role(1, gid, 2); // Owner
    mock_groups_set_role(2, gid, 1); // Member

    const unsigned char payload[] = "SyncSpaceWeek3BinaryPayload\x00\xFF\nEnd";
    const size_t size = sizeof(payload);

    // 1. Member (uid=2, role=1) uploads report_v1.bin
    UploadTask up = {sv[0], 2, gid, "report_v1.bin", size, -99};
    pthread_t up_th;
    assert(pthread_create(&up_th, NULL, upload_server_thread, &up) == 0);
    assert_recv_line_eq(sv[1], "READY\n");
    assert(send_all(sv[1], payload, size) == 0);
    assert_recv_line_eq(sv[1], "OK|UPLOAD\n");
    pthread_join(up_th, NULL);
    assert(up.result == 0);

    // 2. Member tries to rename report_v1.bin -> ERR|FORBIDDEN
    assert(cmd_rename(sv[0], 2, gid, "report_v1.bin", "report_final.bin") == 0);
    assert_recv_line_eq(sv[1], "ERR|FORBIDDEN\n");

    // 3. Owner (uid=1, role=2) renames report_v1.bin -> report_final.bin -> OK|RENAME
    assert(cmd_rename(sv[0], 1, gid, "report_v1.bin", "report_final.bin") == 0);
    assert_recv_line_eq(sv[1], "OK|RENAME\n");

    // 4. Member downloads old name -> ERR|NOT_FOUND
    assert(cmd_download(sv[0], 2, gid, "report_v1.bin") == 0);
    assert_recv_line_eq(sv[1], "ERR|NOT_FOUND\n");

    // 5. Member lists files -> sees ITEM|F|report_final.bin|<size>
    assert(cmd_list_files(sv[0], 2, gid, ".") == 0);
    assert_recv_line_eq(sv[1], "OK|FILES|1\n");
    char expected_item[128];
    snprintf(expected_item, sizeof(expected_item),
             "ITEM|F|report_final.bin|%zu\n", size);
    assert_recv_line_eq(sv[1], expected_item);
    assert_recv_line_eq(sv[1], "END\n");

    // 6. Member downloads report_final.bin and verifies exact bytes
    DownloadTask dl = {sv[0], 2, gid, "report_final.bin", -99};
    pthread_t dl_th;
    assert(pthread_create(&dl_th, NULL, download_server_thread, &dl) == 0);

    char expected_header[64];
    snprintf(expected_header, sizeof(expected_header), "FILE|%zu\n", size);
    assert_recv_line_eq(sv[1], expected_header);

    unsigned char recv_buf[sizeof(payload)];
    assert(recv_exact(sv[1], recv_buf, size) == 1);
    assert(memcmp(recv_buf, payload, size) == 0);
    pthread_join(dl_th, NULL);
    assert(dl.result == 0);

    // 7. Member tries to delete report_final.bin -> ERR|FORBIDDEN
    assert(cmd_delete(sv[0], 2, gid, "report_final.bin") == 0);
    assert_recv_line_eq(sv[1], "ERR|FORBIDDEN\n");

    // 8. Owner deletes report_final.bin -> OK|DELETE
    assert(cmd_delete(sv[0], 1, gid, "report_final.bin") == 0);
    assert_recv_line_eq(sv[1], "OK|DELETE\n");

    // 9. Member lists files -> OK|FILES|0
    assert(cmd_list_files(sv[0], 2, gid, ".") == 0);
    assert_recv_line_eq(sv[1], "OK|FILES|0\n");
    assert_recv_line_eq(sv[1], "END\n");

    close(sv[0]);
    close(sv[1]);
}

int main(void)
{
    mock_groups_reset();

    int gid = 600000 + (int)getpid();
    assert(storage_create_group(gid) == 0);

    test_storage_layer_unit(gid);
    test_tcp_permissions_and_errors(gid);
    test_full_upload_rename_download_delete_workflow(gid);

    char group_dir[512];
    snprintf(group_dir, sizeof(group_dir), "storage/groups/%d", gid);
    rmdir(group_dir);

    puts("STORAGE MANAGE TEST PASS");
    return 0;
}
