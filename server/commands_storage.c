#include "commands_storage.h"
#include "api.h"
#include "audit.h"
#include "net.h"
#include "transfer.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define MAX_LIST_ITEMS 256

/* Serialize name checks, mutations and their audit order across clients.
 * Never hold this mutex during socket I/O or streaming. */
static pthread_mutex_t mutation_lock = PTHREAD_MUTEX_INITIALIZER;

static int send_line(int sock, const char *line)
{
    return send_all(sock, line, strlen(line));
}

static int check_group_access(int sock, int uid, int gid, int *passed)
{
    *passed = 0;

    if (uid <= 0) {
        return send_line(sock, "ERR|AUTH_REQUIRED\n");
    }
    if (gid <= 0) {
        return send_line(sock, "ERR|BAD_REQUEST\n");
    }

    int role = group_role(uid, gid);
    if (role < 0) {
        return send_line(sock, "ERR|NOT_FOUND\n");
    }
    if (role == 0) {
        return send_line(sock, "ERR|FORBIDDEN\n");
    }

    *passed = 1;
    return 0;
}

static int check_group_owner(int sock, int uid, int gid, int *passed)
{
    *passed = 0;

    if (uid <= 0) {
        return send_line(sock, "ERR|AUTH_REQUIRED\n");
    }
    if (gid <= 0) {
        return send_line(sock, "ERR|BAD_REQUEST\n");
    }

    int role = group_role(uid, gid);
    if (role < 0) {
        return send_line(sock, "ERR|NOT_FOUND\n");
    }
    if (role < 2) {
        return send_line(sock, "ERR|FORBIDDEN\n");
    }

    *passed = 1;
    return 0;
}

int cmd_mkdir(int sock, int uid, int gid, const char *name)
{
    int passed = 0;
    if (check_group_access(sock, uid, gid, &passed) < 0) {
        return -1;
    }
    if (!passed) {
        return 0;
    }

    pthread_mutex_lock(&mutation_lock);
    int rc = storage_mkdir(gid, name);
    pthread_mutex_unlock(&mutation_lock);
    if (rc == 0) {
        return send_line(sock, "OK|MKDIR\n");
    }
    if (rc == SS_ERR_EXISTS) {
        return send_line(sock, "ERR|EXISTS\n");
    }
    if (rc == SS_ERR_NOT_FOUND) {
        return send_line(sock, "ERR|NOT_FOUND\n");
    }
    if (rc == SS_ERR_INVALID) {
        return send_line(sock, "ERR|BAD_REQUEST\n");
    }
    return send_line(sock, "ERR|IO\n");
}

int cmd_list_files(int sock, int uid, int gid, const char *rel)
{
    int passed = 0;
    if (check_group_access(sock, uid, gid, &passed) < 0) {
        return -1;
    }
    if (!passed) {
        return 0;
    }

    FileInfo items[MAX_LIST_ITEMS];
    int n = storage_list(gid, rel, items, MAX_LIST_ITEMS);
    if (n < 0) {
        if (n == SS_ERR_INVALID) {
            return send_line(sock, "ERR|BAD_REQUEST\n");
        }
        if (n == SS_ERR_NOT_FOUND) {
            return send_line(sock, "ERR|NOT_FOUND\n");
        }
        if (n == SS_ERR_FULL) {
            return send_line(sock, "ERR|FULL\n");
        }
        return send_line(sock, "ERR|IO\n");
    }

    char header[64];
    int hlen = snprintf(header, sizeof(header), "OK|FILES|%d\n", n);
    if (hlen < 0 || (size_t)hlen >= sizeof(header)) {
        return send_line(sock, "ERR|IO\n");
    }
    if (send_all(sock, header, (size_t)hlen) < 0) {
        return -1;
    }

    for (int i = 0; i < n; i++) {
        char line[256];
        char type = items[i].is_dir ? 'D' : 'F';
        long long size = items[i].is_dir ? 0 : items[i].size;
        int len = snprintf(line, sizeof(line), "ITEM|%c|%s|%lld\n",
                           type, items[i].name, size);
        if (len < 0 || (size_t)len >= sizeof(line)) {
            return -1;
        }
        if (send_all(sock, line, (size_t)len) < 0) {
            return -1;
        }
    }

    return send_line(sock, "END\n");
}

int cmd_upload(int sock, int uid, int gid, const char *name,
               unsigned long long size)
{
    int passed = 0;
    if (check_group_access(sock, uid, gid, &passed) < 0) {
        return -1;
    }
    if (!passed) {
        return 0;
    }

    if (!transfer_validate_relpath(name)) {
        return send_line(sock, "ERR|BAD_REQUEST\n");
    }

    int fd = -1;
    char dest_path[1024];
    char part_path[1024];
    int rc = transfer_open_temp(gid, name, &fd,
                                dest_path, sizeof(dest_path),
                                part_path, sizeof(part_path));
    if (rc != 0) {
        if (rc == SS_ERR_EXISTS) {
            return send_line(sock, "ERR|EXISTS\n");
        }
        if (rc == SS_ERR_NOT_FOUND) {
            return send_line(sock, "ERR|NOT_FOUND\n");
        }
        if (rc == SS_ERR_INVALID) {
            return send_line(sock, "ERR|BAD_REQUEST\n");
        }
        return send_line(sock, "ERR|IO\n");
    }

    if (send_line(sock, "READY\n") < 0) {
        transfer_abort_temp(fd, part_path);
        return -1;
    }

    rc = transfer_recv_to_fd(sock, fd, size);
    if (rc != 0) {
        transfer_abort_temp(fd, part_path);
        return -1;
    }

    if (close(fd) != 0) {
        unlink(part_path);
        return -1;
    }

    pthread_mutex_lock(&mutation_lock);
    rc = transfer_commit_temp(part_path, dest_path);
#ifdef SYNCSPACE_PERSISTENT
    if (rc == 0 && audit_record(uid, gid, "UPLOAD", name) != 0) rc = SS_ERR_IO;
#endif
    pthread_mutex_unlock(&mutation_lock);
    if (rc != 0) {
        if (rc == SS_ERR_EXISTS) {
            return send_line(sock, "ERR|EXISTS\n");
        }
        if (rc == SS_ERR_INVALID) {
            return send_line(sock, "ERR|BAD_REQUEST\n");
        }
        return send_line(sock, "ERR|IO\n");
    }

    return send_line(sock, "OK|UPLOAD\n");
}

int cmd_download(int sock, int uid, int gid, const char *name)
{
    int passed = 0;
    if (check_group_access(sock, uid, gid, &passed) < 0) {
        return -1;
    }
    if (!passed) {
        return 0;
    }

    if (!transfer_validate_relpath(name)) {
        return send_line(sock, "ERR|BAD_REQUEST\n");
    }

    int fd = -1;
    unsigned long long size = 0;
    errno = 0;
    int rc = transfer_open_download(gid, name, &fd, &size);
    if (rc != 0) {
        if (rc == SS_ERR_INVALID) {
            return send_line(sock, "ERR|BAD_REQUEST\n");
        }
        if (rc == SS_ERR_NOT_FOUND || errno == ENOENT) {
            return send_line(sock, "ERR|NOT_FOUND\n");
        }
        return send_line(sock, "ERR|IO\n");
    }

    char header[64];
    int hlen = snprintf(header, sizeof(header), "FILE|%llu\n", size);
    if (hlen < 0 || (size_t)hlen >= sizeof(header)) {
        close(fd);
        return send_line(sock, "ERR|IO\n");
    }

    if (send_all(sock, header, (size_t)hlen) < 0) {
        close(fd);
        return -1;
    }

    rc = transfer_send_from_fd(sock, fd, size);
    close(fd);
    if (rc != 0) {
        return -1;
    }

    return 0;
}

int cmd_rename(int sock, int uid, int gid, const char *old_name,
               const char *new_name)
{
    int passed = 0;
    if (check_group_owner(sock, uid, gid, &passed) < 0) {
        return -1;
    }
    if (!passed) {
        return 0;
    }

    pthread_mutex_lock(&mutation_lock);
    int rc = storage_rename(gid, old_name, new_name);
#ifdef SYNCSPACE_PERSISTENT
    if (rc == 0) {
        char target[64 + 1 + 64 + 1];
        snprintf(target, sizeof(target), "%s:%s", old_name, new_name);
        if (audit_record(uid, gid, "RENAME", target) != 0) rc = SS_ERR_IO;
    }
#endif
    pthread_mutex_unlock(&mutation_lock);
    if (rc == 0) {
        return send_line(sock, "OK|RENAME\n");
    }
    if (rc == SS_ERR_INVALID) {
        return send_line(sock, "ERR|BAD_REQUEST\n");
    }
    if (rc == SS_ERR_NOT_FOUND) {
        return send_line(sock, "ERR|NOT_FOUND\n");
    }
    if (rc == SS_ERR_EXISTS) {
        return send_line(sock, "ERR|EXISTS\n");
    }
    return send_line(sock, "ERR|IO\n");
}

int cmd_delete(int sock, int uid, int gid, const char *name)
{
    int passed = 0;
    if (check_group_owner(sock, uid, gid, &passed) < 0) {
        return -1;
    }
    if (!passed) {
        return 0;
    }

    pthread_mutex_lock(&mutation_lock);
    int rc = storage_delete(gid, name);
#ifdef SYNCSPACE_PERSISTENT
    if (rc == 0 && audit_record(uid, gid, "DELETE", name) != 0) rc = SS_ERR_IO;
#endif
    pthread_mutex_unlock(&mutation_lock);
    if (rc == 0) {
        return send_line(sock, "OK|DELETE\n");
    }
    if (rc == SS_ERR_INVALID) {
        return send_line(sock, "ERR|BAD_REQUEST\n");
    }
    if (rc == SS_ERR_NOT_FOUND) {
        return send_line(sock, "ERR|NOT_FOUND\n");
    }
    if (rc == SS_ERR_NOT_EMPTY) {
        return send_line(sock, "ERR|NOT_EMPTY\n");
    }
    return send_line(sock, "ERR|IO\n");
}

int cmd_copy(int sock, int uid, int gid, const char *src, const char *dst)
{
    int passed = 0;
    if (check_group_owner(sock, uid, gid, &passed) < 0) {
        return -1;
    }
    if (!passed) {
        return 0;
    }

    pthread_mutex_lock(&mutation_lock);
    int rc = storage_copy(gid, src, dst);
#ifdef SYNCSPACE_PERSISTENT
    if (rc == 0) {
        char target[64 + 1 + 64 + 1];
        snprintf(target, sizeof(target), "%s:%s", src, dst);
        if (audit_record(uid, gid, "COPY", target) != 0) rc = SS_ERR_IO;
    }
#endif
    pthread_mutex_unlock(&mutation_lock);
    if (rc == 0) {
        return send_line(sock, "OK|COPY\n");
    }
    if (rc == SS_ERR_INVALID) {
        return send_line(sock, "ERR|BAD_REQUEST\n");
    }
    if (rc == SS_ERR_NOT_FOUND) {
        return send_line(sock, "ERR|NOT_FOUND\n");
    }
    if (rc == SS_ERR_EXISTS) {
        return send_line(sock, "ERR|EXISTS\n");
    }
    if (rc == SS_ERR_FULL) {
        return send_line(sock, "ERR|FULL\n");
    }
    return send_line(sock, "ERR|IO\n");
}

int cmd_move(int sock, int uid, int gid, const char *src, const char *dst)
{
    int passed = 0;
    if (check_group_owner(sock, uid, gid, &passed) < 0) {
        return -1;
    }
    if (!passed) {
        return 0;
    }

    pthread_mutex_lock(&mutation_lock);
    int rc = storage_move(gid, src, dst);
#ifdef SYNCSPACE_PERSISTENT
    if (rc == 0) {
        char target[64 + 1 + 64 + 1];
        snprintf(target, sizeof(target), "%s:%s", src, dst);
        if (audit_record(uid, gid, "MOVE", target) != 0) rc = SS_ERR_IO;
    }
#endif
    pthread_mutex_unlock(&mutation_lock);
    if (rc == 0) {
        return send_line(sock, "OK|MOVE\n");
    }
    if (rc == SS_ERR_INVALID) {
        return send_line(sock, "ERR|BAD_REQUEST\n");
    }
    if (rc == SS_ERR_NOT_FOUND) {
        return send_line(sock, "ERR|NOT_FOUND\n");
    }
    if (rc == SS_ERR_EXISTS) {
        return send_line(sock, "ERR|EXISTS\n");
    }
    if (rc == SS_ERR_FULL) {
        return send_line(sock, "ERR|FULL\n");
    }
    return send_line(sock, "ERR|IO\n");
}
