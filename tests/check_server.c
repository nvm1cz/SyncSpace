#include <sys/socket.h>
#include <arpa/inet.h>
#include <errno.h>
#include <pthread.h>
#include <unistd.h>
#include <assert.h>
#include <sys/stat.h>
#include <sqlite3.h>
#include "groups_ext.h"

/* Exercise startup on a local ephemeral port and stop after a simulated accept error. */
static int test_bind(int fd, const struct sockaddr *sa, socklen_t len)
{
    struct sockaddr_in addr = *(const struct sockaddr_in *)sa;
    addr.sin_port = 0;
    return bind(fd, (struct sockaddr *)&addr, len);
}
static int pending = -1;
static int stop_accept(void)
{
    if (pending >= 0) {
        int fd = pending;
        pending = -1;
        return fd;
    }
    errno = EMFILE;
    return -1;
}
#define bind test_bind
#define accept(fd,addr,len) stop_accept()
#define pthread_create(thread, attr, fn, arg) ((void)(thread), EAGAIN)
#define main server_main
#include "../server/main.c"
#undef main
#undef pthread_create
#undef bind
#undef accept

static int sock[2], uid = -1;
static void check(const char *input, const char *expected)
{
    char line[MAX_LINE], buf[MAX_LINE] = {0};
    strcpy(line, input);
    assert(dispatch(sock[0], &uid, line) == (strcmp(input, "QUIT") == 0));
    assert(recv_exact(sock[1], buf, strlen(expected)) == 1);
    assert(!strcmp(buf, expected));
}

static void session(const char *input, const char *expected)
{
    int pair[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    assert(send_all(pair[1], input, strlen(input)) == 0);
    shutdown(pair[1], SHUT_WR);
    int *fd = malloc(sizeof(int));
    assert(fd);
    *fd = pair[0];
    handle_client(fd);
    char buf[256];
    assert(recv_line(pair[1], buf, sizeof(buf)) > 0 && !strcmp(buf, SS_GREETING));
    assert(recv_line(pair[1], buf, sizeof(buf)) > 0 && !strcmp(buf, expected));
    assert(recv_line(pair[1], buf, sizeof(buf)) == 0);
    close(pair[1]);
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "address")) {
        char *args[] = {"server", "9090", "invalid", NULL};
        assert(server_main(3, args) == EXIT_FAILURE);
        puts("INVALID ADDRESS PASS");
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "invalid")) {
        assert(rmdir("storage/groups/3") == 0);
        assert(persistence_init() < 0);
        puts("MISSING DIRECTORY DETECTED PASS");
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "restore")) {
        assert(persistence_init() == 0);
        assert(auth_login("alice", "abc") == 1);
        assert(group_role(2, 1) == 1);
        int ids[4];
        assert(group_list_invites(2, ids, 4) == 1 && ids[0] == 2);
        assert(group_list_requests(1, 3, ids, 4) == 1 && ids[0] == 2);
        assert(group_restore(1, 0, "") < 0);
        assert(group_restore_member(0, 0) < 0);
        assert(group_restore_request(0, 0) < 0);
        puts("RESTORE PASS");
        return 0;
    }
    char *bad[] = {"server", "0", NULL};
    assert(server_main(4, argv) == EXIT_FAILURE);
    assert(server_main(2, bad) == EXIT_FAILURE);
    FILE *block = fopen("storage", "w");
    assert(block && fclose(block) == 0);
    assert(persistence_init() != 0);
    assert(unlink("storage") == 0);
    assert(mkdir("storage", 0700) == 0);
    assert(mkdir("storage/syncspace.db", 0700) == 0);
    assert(persistence_init() != 0);
    assert(rmdir("storage/syncspace.db") == 0);
    assert(storage_create_group(1) == 0);
    assert(persistence_init() != 0);
    assert(rmdir("storage/groups/1") == 0);
    int pair[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    pending = pair[0];
    assert(server_main(1, argv) == EXIT_FAILURE);
    char ch;
    assert(pending == -1 && recv(pair[1], &ch, 1, 0) == 0);
    close(pair[1]);
    session("PING\n", "OK|PONG\n");
    session("bad", SS_BAD_REQUEST);
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sock) == 0);
    check("X", "ERR|UNKNOWN_COMMAND\n");
    check("PING|x", SS_BAD_REQUEST);
    check("PING|", SS_BAD_REQUEST);
    check("LOGIN|abc|wrong", "ERR|INVALID_CREDENTIALS\n");
    check("LIST_GROUPS", SS_AUTH_REQUIRED);
    check("REGISTER|bad name|x", SS_BAD_REQUEST);
    check("REGISTER|alice|abc", "OK|REGISTER|1\n");
    check("REGISTER|alice|abc", "ERR|EXISTS\n");
    check("REGISTER|bob|abc", "OK|REGISTER|2\n");
    check("LOGIN|alice|abc", "OK|LOGIN|1\n");
    check("LOGIN|alice|abc", "ERR|ALREADY_AUTHENTICATED\n");
    check("INVITE|0|1", SS_BAD_REQUEST);
    check("KICK|1|0", SS_BAD_REQUEST);
    check("UPLOAD|1|tmp|-1", SS_BAD_REQUEST);
    check("CREATE_GROUP|bad name", SS_BAD_REQUEST);
    assert(group_create(999, "orphan") == SS_ERR_IO);
    check("CREATE_GROUP|A", "OK|GROUP|1\n");
    check("CREATE_GROUP|B", "OK|GROUP|2\n");
    check("CREATE_GROUP|C", "OK|GROUP|3\n");
    check("INVITE|1|2", "OK|INVITE\n");
    check("INVITE|2|2", "OK|INVITE\n");
    check("LOGOUT", "OK|LOGOUT\n");
    check("LOGIN|bob|abc", "OK|LOGIN|2\n");
    int id;
    assert(group_list_invites(2, &id, 1) == SS_ERR_FULL);
    check("LIST_INVITES", "OK|INVITES|2\nINVITE|1\nINVITE|2\nEND\n");
    sqlite3 *db;
    assert(sqlite3_open("storage/syncspace.db", &db) == SQLITE_OK);
    assert(sqlite3_exec(db, "CREATE TRIGGER fail BEFORE INSERT ON members BEGIN SELECT RAISE(ABORT,'test'); END", NULL,NULL,NULL) == SQLITE_OK);
    check("ACCEPT_INVITE|1", "ERR|IO\n");
    assert(group_role(2, 1) == 0);
    assert(sqlite3_exec(db, "DROP TRIGGER fail", NULL,NULL,NULL) == SQLITE_OK);
    sqlite3_close(db);
    check("ACCEPT_INVITE|1", "OK|ACCEPT_INVITE\n");
    check("REJECT_INVITE|2", "OK|REJECT_INVITE\n");
    check("LEAVE_GROUP|1", "OK|LEAVE_GROUP\n");
    check("REQUEST_JOIN|1", "OK|REQUESTED\n");
    check("REQUEST_JOIN|3", "OK|REQUESTED\n");
    check("LOGOUT", "OK|LOGOUT\n");
    check("LOGIN|alice|abc", "OK|LOGIN|1\n");
    check("LIST_REQUESTS|1", "OK|REQUESTS|1\nREQUEST|2\nEND\n");
    check("APPROVE_JOIN|1|2", "OK|APPROVED\n");
    check("KICK|1|2", "OK|KICK\n");
    check("INVITE|2|2", "OK|INVITE\n");
    assert(group_request_join(2, 1) == 0 && group_approve_join(1, 1, 2) == 0);
    check("LIST_MEMBERS|1", "OK|MEMBERS|2\nMEMBER|1|2\nMEMBER|2|1\nEND\n");
    check("LIST_GROUPS", "OK|GROUPS|3\nGROUP|1|A|2\nGROUP|2|B|2\nGROUP|3|C|2\nEND\n");
    check("LIST_LOGS|1", "OK|LOGS|0\nEND\n");
    check("LIST_FILES|1|.", "OK|FILES|0\nEND\n");
    check("MKDIR|1|dir", "OK|MKDIR\n");
    check("UPLOAD|1|x|0", "READY\nOK|UPLOAD\n");
    check("DOWNLOAD|1|x", "FILE|0\n");
    check("COPY|1|x|y", "OK|COPY\n");
    check("MOVE|1|x|dir/x", "OK|MOVE\n");
    check("RENAME|1|y|z", "OK|RENAME\n");
    check("DELETE|1|z", "OK|DELETE\n");
    assert(group_list(1, NULL, 1) == SS_ERR_INVALID);
    assert(group_request_join(0, 1) == SS_ERR_INVALID);
    assert(group_approve_join(0, 1, 2) == SS_ERR_INVALID);
    assert(group_list_members(1, NULL, 1) == SS_ERR_INVALID);
    assert(group_list_requests(1, 1, NULL, 1) == SS_ERR_INVALID);
    assert(group_request_join(999, 1) == SS_ERR_IO);
    for (int i = 3; i <= 100; i++) {
        char name[16];
        snprintf(name, sizeof(name), "u%d", i);
        assert(auth_register(name, "demo") == i);
    }
    check("REGISTER|extra|abc", "ERR|FULL\n");
    check("QUIT", "OK|BYE\n");
    close(sock[0]);
    close(sock[1]);
    puts("SERVER COMMANDS PASS");
    fflush(stdout);
    return 0;
}
