#include "api.h"
#include "net.h"
#include "transfer.h"
#include "commands_storage.h"
#include <assert.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>

static void touch(const char *path)
{
    int fd = open(path, O_CREAT | O_WRONLY, 0600);
    assert(fd >= 0 && write(fd, "x", 1) == 1);
    close(fd);
}
static void expect(int fd, const char *expected)
{
    char s[128];
    assert(recv_line(fd, s, sizeof(s)) > 0 && !strcmp(s, expected));
}
int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    char dest[128], part[128];
    int fd, s[2];
    unsigned long long size;
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, s) == 0);
    assert(recv_line(-1, NULL, 1) == -1);
    assert(recv_line(-1, dest, sizeof(dest)) == -1);
    assert(recv_exact(-1, dest, 1) == -1);
    assert(send_all(-1, "abc", 3) == -1);
    assert(send_all(s[1], "a\0b\n", 4) == 0);
    assert(recv_line(s[0], dest, sizeof(dest)) == -1);
    expect(s[0], "b\n");
    assert(send_all(s[1], "abc", 3) == 0);
    assert(recv_line(s[0], dest, 3) == -1);
    assert(transfer_recv_to_fd(s[0], -1, 1) == SS_ERR_IO);
    assert(transfer_send_from_fd(s[0], -1, 1) == -1);
    assert(transfer_open_download(1, "x", NULL, &size) == SS_ERR_INVALID);
    assert(transfer_open_download(1, "x", &fd, &size) == SS_ERR_NOT_FOUND);
    assert(transfer_open_temp(1,"x",NULL,dest,128,part,128) == SS_ERR_INVALID);
    assert(transfer_open_temp(1,"x",&fd,dest,2,part,128) == SS_ERR_INVALID);
    assert(transfer_build_paths(1,"x",dest,128,part,2) == SS_ERR_INVALID);
    assert(transfer_build_paths(0,"x",dest,128,part,128) == SS_ERR_INVALID);
    assert(transfer_commit_temp(NULL, "x") == SS_ERR_INVALID);
    assert(transfer_commit_temp("missing","x") == SS_ERR_IO);
    touch("tmp");
    assert(transfer_commit_temp("tmp", "missing/x") == SS_ERR_IO);
    assert(access("tmp", F_OK) < 0);
    assert(storage_create_group(1) == 0);
    touch("storage/groups/2");
    assert(symlink("1", "storage/groups/3") == 0);
    FileInfo items[4];
    assert(storage_list(2,".",items,4) == SS_ERR_IO);
    assert(storage_list(3,".",items,4) == SS_ERR_INVALID);
    assert(storage_list(4,".",items,4) == SS_ERR_NOT_FOUND);
    assert(storage_move(0, "x", "y") == SS_ERR_INVALID);
    assert(storage_move(3, "x", "y") == SS_ERR_INVALID);
    assert(storage_copy(3, "x", "y") == SS_ERR_INVALID);
    assert(storage_rename(1,"x","missing/y") == SS_ERR_INVALID);
    assert(transfer_open_download(3,"x",&fd,&size) == SS_ERR_INVALID);
    assert(transfer_open_download(2,"x",&fd,&size) == SS_ERR_IO);
    assert(mkfifo("storage/groups/1/pipe",0600) == 0);
    assert(storage_delete(1,"pipe") == SS_ERR_INVALID);
    assert(storage_rename(1,"pipe","y") == SS_ERR_INVALID);
    assert(cmd_mkdir(s[0],1,0,"x") == 0);
    expect(s[1],"ERR|BAD_REQUEST\n");
    assert(cmd_mkdir(s[0],1,2,"x") == 0);
    assert(cmd_list_files(s[0],1,2,".") == 0);
    assert(cmd_upload(s[0],1,2,"x",0) == 0);
    assert(cmd_download(s[0],1,2,"x") == 0);
    assert(cmd_rename(s[0],1,2,"x","y") == 0);
    assert(cmd_delete(s[0],1,2,"x") == 0);
    assert(cmd_copy(s[0],1,2,"x","y") == 0);
    assert(cmd_move(s[0],1,2,"x","y") == 0);
    for (int i = 0; i < 8; i++) expect(s[1],"ERR|IO\n");
    assert(cmd_upload(s[0],1,3,"x",0) == 0);
    expect(s[1],"ERR|BAD_REQUEST\n");
    for (int i = 0; i < 257; i++) {
        snprintf(dest, sizeof(dest), "storage/groups/1/f%d", i);
        touch(dest);
    }
    assert(cmd_list_files(s[0],1,1,".") == 0);
    expect(s[1],"ERR|FULL\n");
    assert(cmd_mkdir(-1,0,1,"x") == -1);
    assert(cmd_list_files(-1,0,1,".") == -1);
    assert(cmd_upload(-1,0,1,"x",0) == -1);
    assert(cmd_download(-1,0,1,"x") == -1);
    assert(cmd_rename(-1,0,1,"x","y") == -1);
    assert(cmd_delete(-1,0,1,"x") == -1);
    assert(cmd_copy(-1,0,1,"x","y") == -1);
    assert(cmd_move(-1,0,1,"x","y") == -1);
    assert(cmd_upload(-1,1,1,"x",0) == -1);
    assert(access("storage/groups/1/x.part",F_OK) < 0);
    assert(cmd_download(-1,1,1,"f1") == -1);
    fd = open(dest,O_RDONLY);
    assert(fd >= 0 && transfer_send_from_fd(-1,fd,1) == -1);
    assert(transfer_send_from_fd(s[0],fd,1) == -1);
    close(fd);
    shutdown(s[1],SHUT_WR);
    assert(recv_exact(s[0],dest,1) == 0);
    close(s[0]);
    close(s[1]);
    puts("SOCKET AND FILE ERRORS PASS");
}
