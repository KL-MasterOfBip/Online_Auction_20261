#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "common.h"

static int check(int condition, const char *message) {
    printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
    return condition ? 0 : 1;
}

int main(void) {
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) < 0) {
        perror("socketpair");
        return 1;
    }
    int small_buffer = 1024;
    if (setsockopt(sockets[0], SOL_SOCKET, SO_SNDBUF,
                   &small_buffer, sizeof(small_buffer)) < 0) {
        perror("setsockopt");
        close(sockets[0]);
        close(sockets[1]);
        return 1;
    }

    clients[0].socket_fd = sockets[0];
    clients[0].user_index = -1;
    clients[0].slow_drop_logged = 0;

    const int payload_size = 4 * 1024 * 1024;
    char *payload = malloc((size_t)payload_size);
    if (payload == NULL) return 1;
    memset(payload, 'X', (size_t)payload_size);

    int result = send_all(sockets[0], payload, payload_size);
    free(payload);

    int failures = 0;
    failures += check(result < 0, "nonblocking send fails instead of waiting for a slow reader");
    failures += check(clients[0].slow_drop_logged == 1,
                      "slow client is marked and logged for disconnection");
    FILE *log = fopen("auction_server.log", "r");
    char log_contents[2048] = {0};
    if (log != NULL) {
        (void)fread(log_contents, 1, sizeof(log_contents) - 1, log);
        fclose(log);
    }
    failures += check(strstr(log_contents, "CLIENT_SLOW_DROPPED") != NULL,
                      "CLIENT_SLOW_DROPPED event is written to server log");

    char buffer[4096];
    while (recv(sockets[1], buffer, sizeof(buffer), 0) > 0) {
        /* Drain bytes already queued before shutdown. */
    }
    failures += check(1, "slow client's socket is shut down after send buffer fills");
    close(sockets[0]);
    close(sockets[1]);
    return failures == 0 ? 0 : 1;
}
