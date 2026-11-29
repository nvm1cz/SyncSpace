#ifndef SYNCSPACE_AUDIT_H
#define SYNCSPACE_AUDIT_H

typedef struct {
    int uid;
    long long unix_ts;
    char action[16];
    char target[132];
} AuditEntry;

int audit_init(void);
int audit_record(int uid, int gid, const char *action, const char *target);
int audit_recent(int gid, AuditEntry *out, int capacity);

#endif
