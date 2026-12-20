#define _POSIX_C_SOURCE 200809L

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

static void test_end_to_end_storage_workflow(int gid)
{
    int sv[2];
    make_socket_pair(sv);

    mock_groups_set_role(1, gid, 2); // Owner
    mock_groups_set_role(2, gid, 1); // Member

    const unsigned char payload[] = "SyncSpaceWeek3C3WorkflowTest\x00\x01\xFE\xFF\nDone";
    const size_t size = sizeof(payload);

    // 1. Member uploads draft.bin
    UploadTask up = {sv[0], 2, gid, "draft.bin", size, -99};
    pthread_t up_th;
    assert(pthread_create(&up_th, NULL, upload_server_thread, &up) == 0);
    assert_recv_line_eq(sv[1], "READY\n");
    assert(send_all(sv[1], payload, size) == 0);
    assert_recv_line_eq(sv[1], "OK|UPLOAD\n");
    pthread_join(up_th, NULL);
    assert(up.result == 0);

    // 2. Owner renames draft.bin -> final.bin
    assert(cmd_rename(sv[0], 1, gid, "draft.bin", "final.bin") == 0);
    assert_recv_line_eq(sv[1], "OK|RENAME\n");

    // 3. Member creates directory "releases" and owner renames it to "v1_releases"
    assert(cmd_mkdir(sv[0], 2, gid, "releases") == 0);
    assert_recv_line_eq(sv[1], "OK|MKDIR\n");
    assert(cmd_rename(sv[0], 1, gid, "releases", "v1_releases") == 0);
    assert_recv_line_eq(sv[1], "OK|RENAME\n");

    // 4. Member downloads final.bin and checks byte-for-byte integrity
    DownloadTask dl = {sv[0], 2, gid, "final.bin", -99};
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

    // 5. Owner deletes both final.bin and v1_releases
    assert(cmd_delete(sv[0], 1, gid, "final.bin") == 0);
    assert_recv_line_eq(sv[1], "OK|DELETE\n");
    assert(cmd_delete(sv[0], 1, gid, "v1_releases") == 0);
    assert_recv_line_eq(sv[1], "OK|DELETE\n");

    // 6. Member lists files -> empty
    assert(cmd_list_files(sv[0], 2, gid, ".") == 0);
    assert_recv_line_eq(sv[1], "OK|FILES|0\n");
    assert_recv_line_eq(sv[1], "END\n");

    // 7. Week 4 nested workflow: MKDIR -> UPLOAD (0B + >64KiB) -> COPY -> MOVE -> DOWNLOAD
    assert(cmd_mkdir(sv[0], 2, gid, "docs") == 0);
    assert_recv_line_eq(sv[1], "OK|MKDIR\n");

    UploadTask up_zero = {sv[0], 2, gid, "docs/empty.bin", 0, -99};
    assert(pthread_create(&up_th, NULL, upload_server_thread, &up_zero) == 0);
    assert_recv_line_eq(sv[1], "READY\n");
    assert_recv_line_eq(sv[1], "OK|UPLOAD\n");
    pthread_join(up_th, NULL);
    assert(up_zero.result == 0);

    const size_t large_sz = 65536 + 512;
    unsigned char *large_buf = malloc(large_sz);
    assert(large_buf != NULL);
    for (size_t i = 0; i < large_sz; i++) {
        large_buf[i] = (unsigned char)((i * 19 + 5) & 0xFF);
    }

    UploadTask up_large = {sv[0], 2, gid, "docs/big.bin", large_sz, -99};
    assert(pthread_create(&up_th, NULL, upload_server_thread, &up_large) == 0);
    assert_recv_line_eq(sv[1], "READY\n");
    assert(send_all(sv[1], large_buf, large_sz) == 0);
    assert_recv_line_eq(sv[1], "OK|UPLOAD\n");
    pthread_join(up_th, NULL);
    assert(up_large.result == 0);

    // Regular member cannot COPY or MOVE -> ERR|FORBIDDEN
    assert(cmd_copy(sv[0], 2, gid, "docs", "backup") == 0);
    assert_recv_line_eq(sv[1], "ERR|FORBIDDEN\n");
    assert(cmd_move(sv[0], 2, gid, "docs/big.bin", "big.bin") == 0);
    assert_recv_line_eq(sv[1], "ERR|FORBIDDEN\n");

    // Owner copies docs -> backup, then moves backup/big.bin -> moved.bin
    assert(cmd_copy(sv[0], 1, gid, "docs", "backup") == 0);
    assert_recv_line_eq(sv[1], "OK|COPY\n");
    assert(cmd_move(sv[0], 1, gid, "backup/big.bin", "moved.bin") == 0);
    assert_recv_line_eq(sv[1], "OK|MOVE\n");

    // Moved source is gone; original in docs and destination moved.bin both match byte-for-byte
    assert(cmd_download(sv[0], 1, gid, "backup/big.bin") == 0);
    assert_recv_line_eq(sv[1], "ERR|NOT_FOUND\n");

    unsigned char *dl_buf = malloc(large_sz);
    assert(dl_buf != NULL);
    const char *check_paths[2] = {"docs/big.bin", "moved.bin"};
    for (int i = 0; i < 2; i++) {
        DownloadTask dl_big = {sv[0], 1, gid, check_paths[i], -99};
        assert(pthread_create(&dl_th, NULL, download_server_thread, &dl_big) == 0);
        snprintf(expected_header, sizeof(expected_header), "FILE|%zu\n", large_sz);
        assert_recv_line_eq(sv[1], expected_header);
        assert(recv_exact(sv[1], dl_buf, large_sz) == 1);
        assert(memcmp(dl_buf, large_buf, large_sz) == 0);
        pthread_join(dl_th, NULL);
        assert(dl_big.result == 0);
    }
    free(dl_buf);
    free(large_buf);

    // Clean up nested workflow items
    assert(cmd_delete(sv[0], 1, gid, "moved.bin") == 0);
    assert_recv_line_eq(sv[1], "OK|DELETE\n");
    assert(cmd_delete(sv[0], 1, gid, "backup/empty.bin") == 0);
    assert_recv_line_eq(sv[1], "OK|DELETE\n");
    assert(cmd_delete(sv[0], 1, gid, "backup") == 0);
    assert_recv_line_eq(sv[1], "OK|DELETE\n");
    assert(cmd_delete(sv[0], 1, gid, "docs/empty.bin") == 0);
    assert_recv_line_eq(sv[1], "OK|DELETE\n");
    assert(cmd_delete(sv[0], 1, gid, "docs/big.bin") == 0);
    assert_recv_line_eq(sv[1], "OK|DELETE\n");
    assert(cmd_delete(sv[0], 1, gid, "docs") == 0);
    assert_recv_line_eq(sv[1], "OK|DELETE\n");

    close(sv[0]);
    close(sv[1]);
}

int main(void)
{
    mock_groups_reset();

    int gid = 700000 + (int)getpid();
    assert(storage_create_group(gid) == 0);

    test_end_to_end_storage_workflow(gid);

    char group_dir[512];
    snprintf(group_dir, sizeof(group_dir), "storage/groups/%d", gid);
    rmdir(group_dir);

    puts("STORAGE3 C3 (WORKFLOW & REGRESSION) TEST PASS");
    return 0;
}
