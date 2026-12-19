#define _DARWIN_C_SOURCE 1
#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L
#include "audit.h"
#include "commands_audit.h"
#include "net.h"

#include <assert.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* Only this test supplies a fake group role. The real server uses groups.c. */
int group_role(int uid, int gid)
{
    if (gid != 1 && gid != 2) return -1;
    if (uid == 1) return 2;
    if (uid == 2) return 1;
    return 0;
}

static void check_line(int sock, const char *expected)
{
    char text[256];
    assert(recv_line(sock, text, sizeof(text)) > 0);
    assert(strcmp(text, expected) == 0);
}

static void check_error(int uid, int gid, const char *expected)
{
    int pair[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    assert(cmd_list_logs(pair[0], uid, gid) == 0);
    check_line(pair[1], expected);
    close(pair[0]);
    close(pair[1]);
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--write") == 0) {
        assert(audit_init() == 0);
        assert(audit_record(1, 1, "UPLOAD", "draft.txt") == 0);
        assert(audit_record(2, 2, "DELETE", "other.txt") == 0);
        assert(audit_record(1, 1, "RENAME", "draft.txt:final.txt") == 0);
        return 0;
    }

    char *program = realpath(argv[0], NULL);
    assert(program != NULL);
    char directory[] = "/tmp/syncspace-audit-XXXXXX";
    assert(mkdtemp(directory) != NULL);
    assert(chdir(directory) == 0);
    assert(mkdir("storage", 0700) == 0);

    /* The real server creates this DB in persistence_init(). */
    sqlite3 *initial = NULL;
    assert(sqlite3_open("storage/syncspace.db", &initial) == SQLITE_OK);
    assert(sqlite3_close(initial) == SQLITE_OK);

    /* Start SQLite in a fresh process, including on macOS. */
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        execl(program, program, "--write", (char *)NULL);
        _exit(127);
    }
    free(program);
    int status;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    assert(audit_init() == 0);
    AuditEntry entries[20];
    assert(audit_recent(1, entries, 20) == 2);
    assert(strcmp(entries[0].action, "RENAME") == 0);
    assert(strcmp(entries[0].target, "draft.txt:final.txt") == 0);
    assert(strcmp(entries[1].action, "UPLOAD") == 0);
    assert(entries[0].unix_ts > 0);
    assert(audit_recent(2, entries, 20) == 1);
    assert(strcmp(entries[0].target, "other.txt") == 0);
    assert(audit_record(1, 1, "PASSWORD", "secret") == -1);
    assert(audit_record(1, 1, "UPLOAD", "bad|name") == -1);

    /* More than 20 events: only the 20 newest are returned. */
    for (int i = 0; i < 23; i++) {
        char name[32];
        snprintf(name, sizeof(name), "file%d.txt", i);
        assert(audit_record(1, 1, "UPLOAD", name) == 0);
    }
    assert(audit_recent(1, entries, 20) == 20);
    assert(strcmp(entries[0].target, "file22.txt") == 0);
    assert(strcmp(entries[19].target, "file3.txt") == 0);

    /* Verify exact TCP list framing and role permissions. */
    int pair[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    assert(cmd_list_logs(pair[0], 2, 2) == 0);
    check_line(pair[1], "OK|LOGS|1\n");
    char text[256];
    assert(recv_line(pair[1], text, sizeof(text)) > 0);
    assert(strncmp(text, "LOG|2|", 6) == 0);
    assert(strstr(text, "|DELETE|other.txt\n") != NULL);
    check_line(pair[1], "END\n");
    close(pair[0]);
    close(pair[1]);

    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    assert(cmd_list_logs(pair[0], 1, 1) == 0);
    check_line(pair[1], "OK|LOGS|20\n");
    for (int i = 22; i >= 3; i--) {
        char expected[64];
        snprintf(expected, sizeof(expected), "|UPLOAD|file%d.txt\n", i);
        assert(recv_line(pair[1], text, sizeof(text)) > 0);
        assert(strncmp(text, "LOG|1|", 6) == 0);
        assert(strstr(text, expected) != NULL);
    }
    check_line(pair[1], "END\n");
    close(pair[0]);
    close(pair[1]);

    check_error(-1, 1, "ERR|AUTH_REQUIRED\n");
    check_error(1, 0, "ERR|BAD_REQUEST\n");
    check_error(3, 1, "ERR|FORBIDDEN\n");
    check_error(1, 99, "ERR|NOT_FOUND\n");

    puts("WEEK 3 AUDIT TEST PASS");
    return 0;
}
