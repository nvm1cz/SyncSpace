#define main client_main
#include "../client/main.c"
#undef main
#include <assert.h>
#include <arpa/inet.h>
#include <pthread.h>

static int listener;
static void *fake_server(void *unused)
{

    int fd = accept(listener, NULL, NULL);
    assert(fd >= 0);
    if (unused) {
        const char *response = unused;
        assert(send_all(fd, response, strlen(response)) == 0);
        shutdown(fd, SHUT_WR);
        char tmp[64];
        while (recv(fd, tmp, sizeof(tmp), 0) > 0) {}
        close(fd);
        return NULL;
    }
    const char *requests[] = {"PING\n", "UPLOAD|1|d/a|3\n", "DOWNLOAD|1|d/a\n", "QUIT\n"};
    const char *responses[] = {"OK|PONG\n", "READY\n", "FILE|3\nabc", "OK|BYE\n"};
    assert(send_all(fd, SS_GREETING, strlen(SS_GREETING)) == 0);
    for (int i = 0; i < 4; i++) {
        char buf[MAX_LINE];
        assert(recv_line(fd, buf, sizeof(buf)) > 0 && !strcmp(buf, requests[i]));
        assert(send_all(fd, responses[i], strlen(responses[i])) == 0);
        if (i == 1) {
            assert(recv_exact(fd, buf, 3) == 1 && !memcmp(buf, "abc", 3));
            assert(send_all(fd, "OK|UPLOAD\n", 10) == 0);
        }
    }
    close(fd);
    return NULL;
}

int main(void)
{
    char port[16] = "0";
    char *args[] = {"client", "127.0.0.1", port, "extra", NULL};
    assert(client_main(4, args) == EXIT_FAILURE);
    assert(client_main(3, args) == EXIT_FAILURE);
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    socklen_t size = sizeof(addr);
    listener = socket(AF_INET, SOCK_STREAM, 0);
    assert(listener >= 0 && bind(listener, (struct sockaddr *)&addr, size) == 0);
    assert(getsockname(listener, (struct sockaddr *)&addr, &size) == 0);
    snprintf(port, sizeof(port), "%u", (unsigned)ntohs(addr.sin_port));
    assert(client_main(3, args) == EXIT_FAILURE);
    assert(listen(listener, 1) == 0);
    FILE *f = fopen("data", "wb");
    assert(f && fputs("abc", f) >= 0 && fclose(f) == 0);
    f = fopen("input", "w");
    assert(f);
    for (int i = 0; i < MAX_LINE; i++) fputc('x', f);
    fputs("\nUPLOAD|x\nget 0 bad x\nput 1 data ../bad\nPING\nput 1 data d/a\nget 1 d/a result\nQUIT\n", f);
    fclose(f);
    assert(freopen("input", "r", stdin));
    pthread_t worker;
    assert(pthread_create(&worker, NULL, fake_server, NULL) == 0);
    assert(client_main(3, args) == EXIT_SUCCESS);
    assert(pthread_join(worker, NULL) == 0);
    char *responses[] = {"BAD\n", SS_GREETING};
    for (int i = 0; i < 2; i++) {
        assert(freopen("input", "r", stdin));
        assert(pthread_create(&worker, NULL, fake_server, responses[i]) == 0);
        assert(client_main(3, args) == EXIT_FAILURE);
        assert(pthread_join(worker, NULL) == 0);
    }
    close(listener);
    f = fopen("result", "rb");
    char data[4] = {0};
    assert(f && fread(data, 1, 4, f) == 3 && !strcmp(data, "abc"));
    fclose(f);

    int s[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, s) == 0);
    FILE *readonly = fopen("data","r");
    assert(readonly && send_all(s[1], "x", 1) == 0);
    assert(receive_file(s[0], readonly, "data", 1) == 1);
    fclose(readonly);
    assert(put_file(s[0], 1, "missing", "x") == 0);
    assert(put_file(s[0], 1, ".", "x") == 0);
    assert(get_file(s[0], 1, "x", "result") == 0);
    const char *replies = "ERR|FULL\nERR|NOT_FOUND\nGROUP|1|team|2\nEND\nBAD\nFILE|5\nabc";
    assert(send_all(s[1], replies, strlen(replies)) == 0);
    shutdown(s[1], SHUT_WR);
    assert(put_file(s[0], 1, "data", "x") == 0);
    assert(get_file(s[0], 1, "x", "missing") == 0 && access("missing", F_OK) != 0);
    assert(receive_list(s[0], "OK|GROUPS|1") == 0);
    assert(receive_list(s[0], "OK|FILES|1") < 0);
    assert(get_file(s[0], 1, "x", "partial") < 0 && access("partial", F_OK) != 0);
    close(s[0]);
    close(s[1]);
    puts("CLIENT PROTOCOL PASS");
}
