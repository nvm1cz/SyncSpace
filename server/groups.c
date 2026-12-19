#include "groups_ext.h"
#include "../common/api.h"
#ifdef SYNCSPACE_PERSISTENT
#include "persistence.h"
#include <stdio.h>
#include <unistd.h>
#endif
#include <pthread.h>
#include <string.h>

typedef struct {
    int id;
    char name[32];
    int owner_id;
} Group;

static Group groups[100];
static int group_count = 0;
static pthread_mutex_t group_lock = PTHREAD_MUTEX_INITIALIZER;
typedef struct {
    int user_id;
    int group_id;
} JoinRequest;

static JoinRequest requests[1000];
static int request_count = 0;

static JoinRequest invites[1000];
static int invite_count = 0;

typedef JoinRequest GroupMember;

static GroupMember members[1000];
static int member_count = 0;


static int valid_name(const char *name)
{
    if (name == NULL) return 0;

    int len = strlen(name);
    if (len < 1 || len > 31) return 0;

    for (int i = 0; i < len; i++)
    {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') ||
              (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') ||
              c == '_' || c == '-'))
            return 0;
    }
    return 1;
}

int group_create(int owner_id, const char *name)
{
    if (owner_id <= 0 || !valid_name(name))
        return SS_ERR_INVALID;

    pthread_mutex_lock(&group_lock);

    for (int i = 0; i < group_count; i++)
    {
        if (groups[i].owner_id == owner_id &&
            strcmp(groups[i].name, name) == 0)
        {
            pthread_mutex_unlock(&group_lock);
            return SS_ERR_EXISTS;
        }
    }

    if (group_count == 100)
    {
        pthread_mutex_unlock(&group_lock);
        return SS_ERR_FULL;
    }

#ifdef SYNCSPACE_PERSISTENT
    int id = group_count + 1;
    if (persistence_group_path_is_unused(id) != 0) {
        pthread_mutex_unlock(&group_lock);
        return SS_ERR_IO;
    }
#else
    int id = group_count + 1;
#endif
    if (storage_create_group(id) != 0)
    {
    pthread_mutex_unlock(&group_lock);
    return SS_ERR_IO;
    }

#ifdef SYNCSPACE_PERSISTENT
    if (persistence_add_group(id, owner_id, name) != 0) {
        char path[128];
        snprintf(path, sizeof(path), "storage/groups/%d", id);
        rmdir(path); /* best effort: newly created empty directory */
        pthread_mutex_unlock(&group_lock);
        return SS_ERR_IO;
    }
#endif
    groups[group_count].id = id;
    groups[group_count].owner_id = owner_id;
    strcpy(groups[group_count].name, name);

    group_count++;

    pthread_mutex_unlock(&group_lock);
    return id;
}


static int find_pair(const JoinRequest *list, int count, int uid, int gid)
{
    for (int i = 0; i < count; i++)
        if (list[i].user_id == uid && list[i].group_id == gid) return i;
    return -1;
}

static int role_locked(int uid, int gid)
{
    if (gid <= 0 || gid > group_count) return -1;
    if (groups[gid - 1].owner_id == uid) return 2;
    return find_pair(members, member_count, uid, gid) >= 0 ? 1 : 0;
}

int group_role(int user_id, int group_id)
{
    pthread_mutex_lock(&group_lock);
    int role = role_locked(user_id, group_id);
    pthread_mutex_unlock(&group_lock);
    return role;
}

int group_list(int user_id, GroupInfo *out, int capacity)
{
    if (user_id <= 0 || capacity < 0 ||
        (capacity > 0 && out == NULL))
        return SS_ERR_INVALID;

    pthread_mutex_lock(&group_lock);
    int count = 0;

    for (int i = 0; i < group_count; i++)
    {
        int role = role_locked(user_id, groups[i].id);
        if (role == 0) continue;

        if (count >= capacity)
        {
            pthread_mutex_unlock(&group_lock);
            return SS_ERR_INVALID;
        }

        out[count].id = groups[i].id;
        strcpy(out[count].name, groups[i].name);
        out[count].role = role;
        count++;
    }

    pthread_mutex_unlock(&group_lock);
    return count;
}

int group_request_join(int user_id, int group_id)
{
    if (user_id <= 0 || group_id <= 0)
        return SS_ERR_INVALID;

    pthread_mutex_lock(&group_lock);

    int role = role_locked(user_id, group_id);
    if (role != 0 || find_pair(requests, request_count, user_id, group_id) >= 0 ||
        find_pair(invites, invite_count, user_id, group_id) >= 0) {
        pthread_mutex_unlock(&group_lock);
        return role < 0 ? SS_ERR_INVALID : SS_ERR_EXISTS;
    }

    if (request_count >= 1000)
    {
        pthread_mutex_unlock(&group_lock);
        return SS_ERR_FULL;
    }

#ifdef SYNCSPACE_PERSISTENT
    if (persistence_add_request(group_id, user_id) != 0) {
        pthread_mutex_unlock(&group_lock);
        return SS_ERR_IO;
    }
#endif
    requests[request_count].user_id = user_id;
    requests[request_count].group_id = group_id;
    request_count++;

    pthread_mutex_unlock(&group_lock);
    return 0;
}

int group_approve_join(int owner_id, int group_id, int user_id)
{
    if (owner_id <= 0 || group_id <= 0 || user_id <= 0)
        return SS_ERR_INVALID;

    pthread_mutex_lock(&group_lock);

    int is_owner = 0;

    for (int i = 0; i < group_count; i++)
    {
        if (groups[i].id == group_id)
        {
            is_owner = (groups[i].owner_id == owner_id);
            break;
        }
    }

    if (!is_owner)
    {
        pthread_mutex_unlock(&group_lock);
        return SS_ERR_INVALID;
    }

    int request_index = -1;

    for (int i = 0; i < request_count; i++)
    {
        if (requests[i].group_id == group_id &&
            requests[i].user_id == user_id)
        {
            request_index = i;
            break;
        }
    }

    if (request_index == -1)
    {
        pthread_mutex_unlock(&group_lock);
        return SS_ERR_INVALID;
    }

    if (member_count >= 1000)
    {
        pthread_mutex_unlock(&group_lock);
        return SS_ERR_FULL;
    }

#ifdef SYNCSPACE_PERSISTENT
    if (persistence_approve_request(group_id, user_id) != 0) {
        pthread_mutex_unlock(&group_lock);
        return SS_ERR_IO;
    }
#endif
    members[member_count].user_id = user_id;
    members[member_count].group_id = group_id;
    member_count++;

    for (int i = request_index; i < request_count - 1; i++)
        requests[i] = requests[i + 1];

    request_count--;

    pthread_mutex_unlock(&group_lock);
    return 0;
}

int group_list_members(int group_id, int *out, int capacity)
{
    if (group_id <= 0 || out == NULL || capacity <= 0)
        return SS_ERR_INVALID;

    pthread_mutex_lock(&group_lock);

    int count = 0;
    int found = 0;

    for (int i = 0; i < group_count; i++)
    {
        if (groups[i].id == group_id)
        {
            found = 1;
            out[count++] = groups[i].owner_id;
            break;
        }
    }

    if (!found)
    {
        pthread_mutex_unlock(&group_lock);
        return SS_ERR_INVALID;
    }

    for (int i = 0; i < member_count; i++)
    {
        if (members[i].group_id == group_id)
        {
            if (count >= capacity)
            {
                pthread_mutex_unlock(&group_lock);
                return SS_ERR_FULL;
            }

            out[count++] = members[i].user_id;
        }
    }

    pthread_mutex_unlock(&group_lock);
    return count;
}

int group_list_requests(int owner_id, int group_id, int *out, int capacity)
{
    if (owner_id <= 0 || group_id <= 0 ||
        out == NULL || capacity <= 0)
        return SS_ERR_INVALID;

    pthread_mutex_lock(&group_lock);

    int is_owner = 0;

    for (int i = 0; i < group_count; i++)
    {
        if (groups[i].id == group_id &&
            groups[i].owner_id == owner_id)
        {
            is_owner = 1;
            break;
        }
    }

    if (!is_owner)
    {
        pthread_mutex_unlock(&group_lock);
        return SS_ERR_INVALID;
    }

    int count = 0;

    for (int i = 0; i < request_count; i++)
    {
        if (requests[i].group_id == group_id)
        {
            if (count >= capacity)
            {
                pthread_mutex_unlock(&group_lock);
                return SS_ERR_FULL;
            }

            out[count++] = requests[i].user_id;
        }
    }

    pthread_mutex_unlock(&group_lock);
    return count;
}

#ifdef SYNCSPACE_PERSISTENT
int group_restore(int id, int owner_id, const char *name)
{
    if (id != group_count + 1 || id > 100 || owner_id <= 0 || !valid_name(name))
        return -1;
    groups[group_count].id = id;
    groups[group_count].owner_id = owner_id;
    strcpy(groups[group_count].name, name);
    group_count++;
    return 0;
}

int group_restore_member(int group_id, int user_id)
{
    if (group_id <= 0 || group_id > group_count || user_id <= 0 || member_count >= 1000)
        return -1;
    members[member_count].group_id = group_id;
    members[member_count].user_id = user_id;
    member_count++;
    return 0;
}

int group_restore_request(int group_id, int user_id)
{
    if (group_id <= 0 || group_id > group_count || user_id <= 0 || request_count >= 1000)
        return -1;
    requests[request_count].group_id = group_id;
    requests[request_count].user_id = user_id;
    request_count++;
    return 0;
}
#endif

int group_invite(int owner, int gid, int uid)
{
    if (owner <= 0 || gid <= 0 || uid <= 0) return SS_ERR_INVALID;

    pthread_mutex_lock(&group_lock);
    int result = 0;
    if (gid > group_count) result = SS_ERR_NOT_FOUND;
    else if (role_locked(owner, gid) != 2) result = GROUP_FORBIDDEN;
    else if (role_locked(uid, gid) != 0 ||
             find_pair(invites, invite_count, uid, gid) >= 0 ||
             find_pair(requests, request_count, uid, gid) >= 0)
        result = SS_ERR_EXISTS;
    else if (invite_count >= 1000) result = SS_ERR_FULL;
    else {
#ifdef SYNCSPACE_PERSISTENT
        result = persistence_add_invite(gid, uid);
#endif
        if (result == 0) invites[invite_count++] = (JoinRequest){uid, gid};
    }
    pthread_mutex_unlock(&group_lock);
    return result;
}

int group_list_invites(int uid, int *out, int capacity)
{
    if (uid <= 0 || !out || capacity <= 0) return SS_ERR_INVALID;
    pthread_mutex_lock(&group_lock);
    int count = 0;
    for (int i = 0; i < invite_count; i++) {
        if (invites[i].user_id != uid) continue;
        if (count == capacity) {
            pthread_mutex_unlock(&group_lock);
            return SS_ERR_FULL;
        }
        out[count++] = invites[i].group_id;
    }
    pthread_mutex_unlock(&group_lock);
    return count;
}

int group_answer_invite(int uid, int gid, int accept)
{
    if (uid <= 0 || gid <= 0 || (accept != 0 && accept != 1)) return SS_ERR_INVALID;

    pthread_mutex_lock(&group_lock);
    int index = find_pair(invites, invite_count, uid, gid);
    int result = 0;
    if (index < 0) result = SS_ERR_NOT_FOUND;
    else if (accept && member_count >= 1000) result = SS_ERR_FULL;
#ifdef SYNCSPACE_PERSISTENT
    else if (persistence_answer_invite(gid, uid, accept) != 0) result = SS_ERR_IO;
#endif
    if (result == 0) {
        if (accept) members[member_count++] = invites[index];
        for (int i = index; i < invite_count - 1; i++)
            invites[i] = invites[i + 1];
        invite_count--;
    }
    pthread_mutex_unlock(&group_lock);
    return result;
}

#ifdef SYNCSPACE_PERSISTENT
int group_restore_invite(int gid, int uid)
{
    if (uid <= 0 || role_locked(uid, gid) != 0 || invite_count >= 1000 ||
        find_pair(requests, request_count, uid, gid) >= 0) return -1;
    invites[invite_count++] = (JoinRequest){uid, gid};
    return 0;
}
#endif

static int remove_member(int actor, int gid, int uid, int kick)
{
    if (actor <= 0 || gid <= 0 || uid <= 0) return SS_ERR_INVALID;

    pthread_mutex_lock(&group_lock);
    int role = role_locked(actor, gid);
    int index = find_pair(members, member_count, uid, gid);
    int result = 0;
    if (role < 0) result = SS_ERR_NOT_FOUND;
    else if (kick && (role != 2 || actor == uid)) result = GROUP_FORBIDDEN;
    else if (!kick && role != 1) result = GROUP_FORBIDDEN;
    else if (index < 0) result = SS_ERR_NOT_FOUND;
#ifdef SYNCSPACE_PERSISTENT
    else if (persistence_remove_member(gid, uid) != 0) result = SS_ERR_IO;
#endif
    if (result == 0) {
        for (int i = index; i < member_count - 1; i++)
            members[i] = members[i + 1];
        member_count--;
    }
    pthread_mutex_unlock(&group_lock);
    return result;
}

int group_leave(int uid, int gid)
{
    return remove_member(uid, gid, uid, 0);
}

int group_kick(int owner, int gid, int uid)
{
    return remove_member(owner, gid, uid, 1);
}
