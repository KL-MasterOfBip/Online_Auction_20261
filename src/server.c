#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <ctype.h>
#include <time.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "common.h"
#include "client_handler.h"
#include "room.h"
#include "user.h"
#include "item.h"
#include "logger.h"

/* Noi cap phat bo nho that cho cac bien dung chung. */
Client clients[MAX_CLIENTS];
User users[MAX_USERS];
AuctionRoom rooms[MAX_ROOMS];
AuctionItem items[MAX_ITEMS];
int user_count = 0;
int next_room_id = 1;
int next_item_id = 1;

static long long server_monotonic_ms(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0) return -1;
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

int send_all(int socket_fd, const char *data, int length) {
    int total = 0;
    while (total < length) {
        ssize_t sent = send(socket_fd, data + total,
                            (size_t)(length - total), MSG_DONTWAIT);
        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) {
            if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK ||
                             errno == ENOBUFS)) {
                for (int i = 0; i < MAX_CLIENTS; i++) {
                    if (clients[i].socket_fd == socket_fd) {
                        if (!clients[i].slow_drop_logged) {
                            const char *name = clients[i].user_index >= 0 &&
                                clients[i].user_index < user_count
                                ? users[clients[i].user_index].username : "guest";
                            log_event("CLIENT_SLOW_DROPPED fd=%d user=%s", socket_fd, name);
                            clients[i].slow_drop_logged = 1;
                        }
                        break;
                    }
                }
                shutdown(socket_fd, SHUT_RDWR);
            }
            return -1;
        }
        total += (int)sent;
    }
    return total;
}

int send_message(int socket_fd, const char *message) {
    return send_all(socket_fd, message, (int)strlen(message));
}

/* Dua slot client ve trang thai sach de dung chung cho accept va close. */
static void reset_client(int index) {
    Client *client = &clients[index];
    client->socket_fd = -1;
    memset(client->buffer, 0, sizeof(client->buffer));
    client->length = 0;
    client->user_index = -1;
    client->current_room_id = -1;
    client->input_state = INPUT_COMMAND;
    memset(client->pending_username, 0, sizeof(client->pending_username));
    client->pending_stop_item_id = 0;
    client->last_activity_ms = 0;
    client->slow_drop_logged = 0;
    memset(client->pending_item_name, 0, sizeof(client->pending_item_name));
    client->pending_start_price = 0;
    client->pending_item_id = 0;
}

static void close_client(int index) {
    int socket_fd = clients[index].socket_fd;
    if (socket_fd < 0) {
        reset_client(index);
        return;
    }

    int user_index = clients[index].user_index;
    const char *username = (user_index >= 0 && user_index < user_count)
                               ? users[user_index].username : "guest";
    int old_room_id = clients[index].current_room_id;
    log_event("CLIENT_DISCONNECTED fd=%d user=%s room_id=%d",
              socket_fd, username, old_room_id);

    /* Roi phong truoc khi reset de co the thong bao MEMBER_LEFT. */
    remove_client_from_room(index);

    if (user_index >= 0 && user_index < user_count) {
        users[user_index].is_logged_in = 0;
        users[user_index].client_fd = -1;
    }

    close(socket_fd);
    reset_client(index);
}

static void process_client_timeouts(long long now_ms) {
    if (now_ms < 0) return;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        Client *client = &clients[i];
        if (client->socket_fd < 0 || client->last_activity_ms <= 0) continue;
        if (now_ms - client->last_activity_ms >= CLIENT_IDLE_TIMEOUT_MS) {
            const char *username = client->user_index >= 0 &&
                client->user_index < user_count
                ? users[client->user_index].username : "guest";
            log_event("CLIENT_TIMEOUT fd=%d user=%s idle_ms=%lld",
                      client->socket_fd, username,
                      now_ms - client->last_activity_ms);
            close_client(i);
        }
    }
}

int parse_port(const char *text) {
    if (text == NULL || text[0] == '\0') {
        return -1;
    }
    long value = 0;
    for (const char *p = text; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') {
            return -1;
        }
        value = value * 10 + (*p - '0');
        if (value > 65535) {
            return -1;
        }
    }
    return value >= 1 ? (int)value : -1;
}

int main(int argc, char *argv[]) {
    int server_fd;
    int option = 1;
    int port = PORT;
    struct sockaddr_in server_address;

    if (argc > 2) {
        fprintf(stderr, "Usage: %s [port]\n", argv[0]);
        return 1;
    }
    if (argc == 2) {
        port = parse_port(argv[1]);
        if (port < 0) {
            fprintf(stderr, "Invalid port: %s (expected 1-65535)\n", argv[1]);
            fprintf(stderr, "Usage: %s [port]\n", argv[0]);
            return 1;
        }
    }

    signal(SIGPIPE, SIG_IGN);

    for (int i = 0; i < MAX_CLIENTS; i++) {
        reset_client(i);
    }

    memset(rooms, 0, sizeof(rooms));
    memset(items, 0, sizeof(items));

    if (load_users() < 0) {
        fprintf(stderr, "Warning: could not load users.db; starting with an empty user database\n");
    }

    server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) {
        perror("socket");
        return 1;
    }

    if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &option, sizeof(option)) < 0) {
        perror("setsockopt");
        close(server_fd);
        return 1;
    }

    memset(&server_address, 0, sizeof(server_address));
    server_address.sin_family = AF_INET;
    server_address.sin_addr.s_addr = INADDR_ANY;
    server_address.sin_port = htons((uint16_t)port);

    if (bind(server_fd, (struct sockaddr *)&server_address, sizeof(server_address)) < 0) {
        perror("bind");
        close(server_fd);
        return 1;
    }
    
    if (listen(server_fd, 10) < 0) {
        perror("listen");
        close(server_fd);
        return 1;
    }

    printf("Auction server is running on port %d\n", port);
    log_event("SERVER_START port=%d", port);

    while (1) {
        process_client_timeouts(server_monotonic_ms());
        fd_set read_fds;
        int max_fd = server_fd;

        FD_ZERO(&read_fds);
        FD_SET(server_fd, &read_fds);

        for (int i = 0; i < MAX_CLIENTS; i++) {
            int client_fd = clients[i].socket_fd;
            if (client_fd >= 0) {
                FD_SET(client_fd, &read_fds);
                if (client_fd > max_fd) {
                    max_fd = client_fd;
                }
            }
        }

        long long wait_ms = process_auction_timers();
        long long now_ms = server_monotonic_ms();
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (clients[i].socket_fd < 0 || clients[i].last_activity_ms <= 0) continue;
            long long idle_left = CLIENT_IDLE_TIMEOUT_MS - (now_ms - clients[i].last_activity_ms);
            if (wait_ms < 0 || idle_left < wait_ms) wait_ms = idle_left > 0 ? idle_left : 0;
        }
        struct timeval timeout;
        if (wait_ms >= 0) {
            timeout.tv_sec = wait_ms / 1000;
            timeout.tv_usec = (wait_ms % 1000) * 1000;
        }
        int activity = select(max_fd + 1, &read_fds, NULL, NULL,
                              wait_ms >= 0 ? &timeout : NULL);
        if (activity < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("select");
            break;
        }

        if (FD_ISSET(server_fd, &read_fds)) {
            int client_fd = accept(server_fd, NULL, NULL);

            if (client_fd >= 0) {
                int added = 0;

                if (client_fd >= FD_SETSIZE) {
                    close(client_fd);
                    continue;
                }

                for (int i = 0; i < MAX_CLIENTS; i++) {
                    if (clients[i].socket_fd < 0) {
                        reset_client(i);
                        clients[i].socket_fd = client_fd;
                        clients[i].last_activity_ms = server_monotonic_ms();

                        send_message(client_fd,
                                     "OK Connected to auction server\n");
                        added = 1;
                        printf("Client connected: %d\n", client_fd);
                        log_event("CLIENT_CONNECTED fd=%d", client_fd);
                        break;
                    }
                }

                if (!added) {
                    send_message(client_fd, "ERROR Server is full\n");
                    close(client_fd);
                }
            }
        }

        for (int i = 0; i < MAX_CLIENTS; i++) {
            int client_fd = clients[i].socket_fd;

            if (client_fd < 0 || !FD_ISSET(client_fd, &read_fds)) {
                continue;
            }

            char incoming[BUFFER_SIZE];
            int received = (int)recv(client_fd, incoming, sizeof(incoming), 0);

            if (received > 0) {
                clients[i].last_activity_ms = server_monotonic_ms();
            }

            if (received <= 0) {
                printf("Client disconnected: %d\n", client_fd);
                close_client(i);
                continue;
            }

            for (int j = 0; j < received; j++) {
                char ch = incoming[j];

                if (ch == '\n') {
                    clients[i].buffer[clients[i].length] = '\0';
                    /* Chi QUIT dung cu phap o che do lenh moi dong ket noi. */
                    char *line = clients[i].buffer;
                    while (isspace((unsigned char)*line)) {
                        line++;
                    }
                    int should_close = clients[i].input_state == INPUT_COMMAND &&
                        strncmp(line, "QUIT", 4) == 0 &&
                        strspn(line + 4, " \t\r\v\f") == strlen(line + 4);
                    /* Xu ly moc het han truoc ca khi socket lien tuc co lenh. */
                    process_auction_timers();
                    handle_command(i, clients[i].buffer);
                    memset(clients[i].buffer, 0, sizeof(clients[i].buffer));

                    clients[i].length = 0;

                    if (should_close) {
                        close_client(i);
                        break;
                    }
                }
                else if (clients[i].length < BUFFER_SIZE - 1) {
                    clients[i].buffer[clients[i].length++] = ch;
                }
                else {
                    send_message(client_fd, "ERROR Command too long\n");
                    close_client(i);
                    break;
                }
            }
        }
    }

    for (int i = 0; i < MAX_CLIENTS; i++) {
        close_client(i);
    }

    log_event("SERVER_STOP");
    close(server_fd);
    return 0;
}