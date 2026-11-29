#include "commands_audit.h"
#include "audit.h"
#include "api.h"
#include "net.h"

#include <stdio.h>
#include <string.h>

static int reply(int sock, const char *text)
{
    return send_all(sock, text, strlen(text));
}

int cmd_list_logs(int sock, int uid, int gid)
{
    if (uid <= 0) return reply(sock, "ERR|AUTH_REQUIRED\n");
    if (gid <= 0) return reply(sock, "ERR|BAD_REQUEST\n");

    int role = group_role(uid, gid);
    if (role < 0) return reply(sock, "ERR|NOT_FOUND\n");
    if (role == 0) return reply(sock, "ERR|FORBIDDEN\n");

    AuditEntry logs[20];
    int count = audit_recent(gid, logs, 20);
    if (count < 0) return reply(sock, "ERR|IO\n");

    char line[256];
    snprintf(line, sizeof(line), "OK|LOGS|%d\n", count);
    if (reply(sock, line) < 0) return -1;
    for (int i = 0; i < count; i++) {
        snprintf(line, sizeof(line), "LOG|%d|%lld|%s|%s\n",
                 logs[i].uid, logs[i].unix_ts, logs[i].action, logs[i].target);
        if (reply(sock, line) < 0) return -1;
    }
    return reply(sock, "END\n");
}
