#include "audit.h"

#include <pthread.h>
#include <sqlite3.h>
#include <string.h>
#include <time.h>

static sqlite3 *db;
static pthread_mutex_t audit_lock = PTHREAD_MUTEX_INITIALIZER;

int audit_init(void)
{
    pthread_mutex_lock(&audit_lock);
    if (db != NULL) {
        pthread_mutex_unlock(&audit_lock);
        return 0;
    }

    sqlite3 *opened = NULL;
    int ok = sqlite3_open_v2("storage/syncspace.db", &opened,
                             SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX, NULL) == SQLITE_OK;
    if (ok) {
        sqlite3_busy_timeout(opened, 5000);
        ok = sqlite3_exec(opened,
            "CREATE TABLE IF NOT EXISTS activity_logs ("
            "id INTEGER PRIMARY KEY, group_id INTEGER NOT NULL,"
            "user_id INTEGER NOT NULL, unix_ts INTEGER NOT NULL,"
            "action TEXT NOT NULL, target TEXT NOT NULL)",
            NULL, NULL, NULL) == SQLITE_OK;
    }

    if (ok) db = opened;
    else if (opened != NULL) sqlite3_close(opened);
    pthread_mutex_unlock(&audit_lock);
    return ok ? 0 : -1;
}

int audit_record(int uid, int gid, const char *action, const char *target)
{
    if (uid <= 0 || gid <= 0 || action == NULL || target == NULL) return -1;
    if (strcmp(action, "UPLOAD") != 0 && strcmp(action, "RENAME") != 0 &&
        strcmp(action, "DELETE") != 0 && strcmp(action, "COPY") != 0 &&
        strcmp(action, "MOVE") != 0) return -1;

    size_t n = strlen(target);
    if (n == 0 || n >= 132 ||
        strspn(target, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-:/") != n)
        return -1;

    pthread_mutex_lock(&audit_lock);
    sqlite3_stmt *stmt = NULL;
    int ok = db != NULL && sqlite3_prepare_v2(db,
        "INSERT INTO activity_logs(group_id,user_id,unix_ts,action,target) "
        "VALUES(?1,?2,?3,?4,?5)", -1, &stmt, NULL) == SQLITE_OK;
    if (ok) {
        sqlite3_bind_int(stmt, 1, gid);
        sqlite3_bind_int(stmt, 2, uid);
        sqlite3_bind_int64(stmt, 3, (sqlite3_int64)time(NULL));
        sqlite3_bind_text(stmt, 4, action, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, target, -1, SQLITE_TRANSIENT);
        ok = sqlite3_step(stmt) == SQLITE_DONE;
    }
    sqlite3_finalize(stmt);
    pthread_mutex_unlock(&audit_lock);
    return ok ? 0 : -1;
}

int audit_recent(int gid, AuditEntry *out, int capacity)
{
    if (gid <= 0 || capacity < 0 || (capacity > 0 && out == NULL)) return -1;
    if (capacity > 20) capacity = 20;
    if (capacity == 0) return 0;

    pthread_mutex_lock(&audit_lock);
    sqlite3_stmt *stmt = NULL;
    int ok = db != NULL && sqlite3_prepare_v2(db,
        "SELECT user_id,unix_ts,action,target FROM activity_logs "
        "WHERE group_id=?1 ORDER BY id DESC LIMIT ?2", -1, &stmt, NULL) == SQLITE_OK;
    int count = 0;
    if (ok) {
        sqlite3_bind_int(stmt, 1, gid);
        sqlite3_bind_int(stmt, 2, capacity);
        int rc;
        while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
            const char *action = (const char *)sqlite3_column_text(stmt, 2);
            const char *target = (const char *)sqlite3_column_text(stmt, 3);
            if (action == NULL || target == NULL || strlen(action) >= sizeof(out[count].action) ||
                strlen(target) >= sizeof(out[count].target)) {
                ok = 0;
                break;
            }
            out[count].uid = sqlite3_column_int(stmt, 0);
            out[count].unix_ts = (long long)sqlite3_column_int64(stmt, 1);
            strcpy(out[count].action, action);
            strcpy(out[count].target, target);
            count++;
        }
        if (ok && rc != SQLITE_DONE) ok = 0;
    }
    sqlite3_finalize(stmt);
    pthread_mutex_unlock(&audit_lock);
    return ok ? count : -1;
}
