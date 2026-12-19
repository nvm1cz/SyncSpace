#include "api.h"
#include "groups_ext.h"
#include "commands_groups.h"
#include "net.h"
#ifdef SYNCSPACE_PERSISTENT
#include "persistence.h"
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static void check(int sock, const char *expected)
{
    char line[128];
    assert(recv_line(sock, line, sizeof(line)) > 0);
    assert(strcmp(line, expected) == 0);
}

int main(int argc, char **argv)
{
#ifdef SYNCSPACE_PERSISTENT
    assert(persistence_init() == 0);
    if (argc == 2 && strcmp(argv[1], "restart") == 0) {
        int ids[2];
        assert(group_list_invites(3, ids, 2) == 1 && ids[0] == 2);
        assert(group_list_invites(2, ids, 2) == 0);
        assert(group_role(2, 1) == 0);
        assert(group_role(2, 2) == 1);
        assert(group_role(3, 1) == 0);
        puts("W4 RESTART PASS");
        return 0;
    }
    assert(auth_register("owner", "demo") == 1);
    assert(auth_register("member", "demo") == 2);
    assert(auth_register("other", "demo") == 3);
#else
    (void)argc;
    (void)argv;
#endif
    assert(group_create(1, "A") == 1);
    assert(group_create(1, "B") == 2);
    int s[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, s) == 0);
    int sock = s[0], peer = s[1];

    assert(cmd_list_invites(sock, 0) == 0);
    check(peer, "ERR|AUTH_REQUIRED\n");
    assert(cmd_invite(sock, 2, 1, 3) == 0);
    check(peer, "ERR|FORBIDDEN\n");
    assert(group_invite(1, 1, 1) == SS_ERR_EXISTS);
#ifdef SYNCSPACE_PERSISTENT
    assert(group_invite(1, 1, 99) == SS_ERR_NOT_FOUND);
#endif
    assert(cmd_invite(sock, 1, 1, 2) == 0);
    check(peer, "OK|INVITE\n");
    assert(group_invite(1, 1, 2) == SS_ERR_EXISTS);
    assert(group_request_join(2, 1) == SS_ERR_EXISTS);
    assert(group_request_join(3, 1) == 0);
    assert(group_invite(1, 1, 3) == SS_ERR_EXISTS);
    assert(cmd_accept_invite(sock, 3, 1) == 0);
    check(peer, "ERR|NOT_FOUND\n");
    assert(group_invite(1, 2, 3) == 0);
    assert(cmd_list_invites(sock, 2) == 0);
    check(peer, "OK|INVITES|1\n");
    check(peer, "INVITE|1\n");
    check(peer, "END\n");
    assert(cmd_reject_invite(sock, 2, 1) == 0);
    check(peer, "OK|REJECT_INVITE\n");
    assert(group_role(2, 1) == 0);
    assert(group_invite(1, 1, 2) == 0);
    assert(cmd_accept_invite(sock, 2, 1) == 0);
    check(peer, "OK|ACCEPT_INVITE\n");
    assert(group_role(2, 1) == 1);
    assert(group_invite(1, 1, 2) == SS_ERR_EXISTS);
    assert(group_answer_invite(2, 1, 1) == SS_ERR_NOT_FOUND);
    assert(cmd_list_invites(sock, 2) == 0);
    check(peer, "OK|INVITES|0\n");
    check(peer, "END\n");

    assert(group_approve_join(1, 1, 3) == 0);
    assert(group_invite(1, 2, 2) == 0);
    assert(group_answer_invite(2, 2, 1) == 0);
    assert(cmd_leave_group(sock, 1, 1) == 0);
    check(peer, "ERR|FORBIDDEN\n");
    assert(group_kick(1, 1, 1) == GROUP_FORBIDDEN);
    assert(cmd_kick(sock, 2, 1, 3) == 0);
    check(peer, "ERR|FORBIDDEN\n");
    assert(cmd_kick(sock, 1, 1, 2) == 0);
    check(peer, "OK|KICK\n");
    assert(group_kick(1, 1, 2) == SS_ERR_NOT_FOUND);
    assert(cmd_list_members(sock, 2, 1) == 0);
    check(peer, "ERR|FORBIDDEN\n");
    assert(group_role(2, 2) == 1);
    assert(cmd_leave_group(sock, 3, 1) == 0);
    check(peer, "OK|LEAVE_GROUP\n");
    assert(group_role(3, 1) == 0);
    assert(group_role(1, 1) == 2);

    close(sock);
    close(peer);
    puts("W4 GROUPS PASS");
    return 0;
}
