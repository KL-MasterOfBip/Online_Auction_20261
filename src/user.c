#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>
#include "common.h"
#include "user.h"
#include "room.h"
#include "logger.h"

#define USERS_DB "users.db"
#define USERS_DB_TMP "users.db.tmp"

#ifndef MAX_LOGIN_FAILURES
#define MAX_LOGIN_FAILURES 5
#endif

#ifndef LOGIN_LOCK_MS
#define LOGIN_LOCK_MS 60000LL
#endif

static long long monotonic_ms(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0) {
        return -1;
    }
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void send_account_locked(int socket_fd, long long remaining_ms) {
    long long seconds = (remaining_ms + 999) / 1000;
    if (seconds < 1) {
        seconds = 1;
    }
    char message[96];
    snprintf(message, sizeof(message),
             "ERROR Account temporarily locked. Try again in %lld %s\n",
             seconds, seconds == 1 ? "second" : "seconds");
    send_message(socket_fd, message);
}

static int valid_field(const char *value, size_t capacity) {
    size_t length = strlen(value);
    if (length == 0 || length >= capacity || strchr(value, ':') != NULL) {
        return 0;
    }
    for (size_t i = 0; i < length; i++) {
        if (isspace((unsigned char)value[i])) return 0;
    }
    return 1;
}

int find_user(const char *username) {
    for (int i = 0; i < user_count; i++) {
        if (strcmp(users[i].username, username) == 0) return i;
    }
    return -1;
}

int load_users(void) {
    FILE *file = fopen(USERS_DB, "r");
    if (file == NULL) {
        if (access(USERS_DB, F_OK) != 0) return 0;
        return -1;
    }

    User loaded[MAX_USERS];
    int count = 0;
    char line[USERNAME_SIZE + PASSWORD_SIZE + 4];
    while (fgets(line, sizeof(line), file) != NULL) {
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] == '\0') continue;
        char *separator = strchr(line, ':');
        if (separator == NULL || count >= MAX_USERS) {
            fclose(file);
            return -1;
        }
        *separator++ = '\0';
        if (!valid_field(line, USERNAME_SIZE) ||
            !valid_field(separator, PASSWORD_SIZE)) {
            fclose(file);
            return -1;
        }
        for (int i = 0; i < count; i++) {
            if (strcmp(loaded[i].username, line) == 0) {
                fclose(file);
                return -1;
            }
        }
        memset(&loaded[count], 0, sizeof(loaded[count]));
        memcpy(loaded[count].username, line, strlen(line) + 1);
        memcpy(loaded[count].password, separator, strlen(separator) + 1);
        loaded[count].client_fd = -1;
        count++;
    }
    if (ferror(file)) {
        fclose(file);
        return -1;
    }
    fclose(file);
    memcpy(users, loaded, (size_t)count * sizeof(loaded[0]));
    user_count = count;
    log_event("USERS_LOADED count=%d", user_count);
    return 0;
}

// Ghi vao file tam, chi thay users.db khi ghi thanh cong.
int save_users(void) {
    FILE *file = fopen(USERS_DB_TMP, "w");
    if (file == NULL) return -1;
    if (fchmod(fileno(file), S_IRUSR | S_IWUSR) < 0) {
        fclose(file);
        unlink(USERS_DB_TMP);
        return -1;
    }
    for (int i = 0; i < user_count; i++) {
        if (fprintf(file, "%s:%s\n", users[i].username, users[i].password) < 0) {
            fclose(file);
            unlink(USERS_DB_TMP);
            return -1;
        }
    }
    int write_error = fflush(file) != 0 || fsync(fileno(file)) != 0;
    if (fclose(file) != 0) write_error = 1;
    if (write_error) {
        unlink(USERS_DB_TMP);
        return -1;
    }
    if (rename(USERS_DB_TMP, USERS_DB) < 0) {
        unlink(USERS_DB_TMP);
        return -1;
    }
    return 0;
}

void register_user(int client_index, const char *username, const char *password) {
    Client *client = &clients[client_index];
    if (client->user_index >= 0) {
        send_message(client->socket_fd, "ERROR Cannot register while logged in\n");
        return;
    }
    if (!valid_field(username, USERNAME_SIZE) || !valid_field(password, PASSWORD_SIZE)) {
        send_message(client->socket_fd, "ERROR Invalid username or password\n");
        return;
    }
    if (find_user(username) >= 0) {
        send_message(client->socket_fd, "ERROR Username already exists\n");
        return;
    }
    if (user_count >= MAX_USERS) {
        send_message(client->socket_fd, "ERROR User database is full\n");
        return;
    }

    User *user = &users[user_count];
    memset(user, 0, sizeof(*user));
    snprintf(user->username, sizeof(user->username), "%s", username);
    snprintf(user->password, sizeof(user->password), "%s", password);
    user->client_fd = -1;
    user_count++;
    if (save_users() < 0) {
        user_count--;
        memset(user, 0, sizeof(*user));
        send_message(client->socket_fd, "ERROR Could not save account database\n");
        return;
    }
    log_event("REGISTER_SUCCESS username=%s", username);
    send_message(client->socket_fd, "OK Account registered\n");
}

void login_user(int client_index, const char *username, const char *password) {
    Client *client = &clients[client_index];
    if (client->user_index >= 0) {
        send_message(client->socket_fd, "ERROR Already logged in\n");
        return;
    }
    int index = find_user(username);
    long long now = monotonic_ms();
    int tracked = index >= 0 && now >= 0;

    if (tracked && users[index].locked_until_ms > now) {
        log_event("LOGIN_BLOCKED username=%s fd=%d", username, client->socket_fd);
        send_account_locked(client->socket_fd, users[index].locked_until_ms - now);
        return;
    }

    if (index < 0 || strcmp(users[index].password, password) != 0) {
        if (tracked) {
            users[index].failed_logins++;
            log_event("LOGIN_FAILED username=%s fd=%d attempts=%d",
                      username, client->socket_fd, users[index].failed_logins);
            if (users[index].failed_logins >= MAX_LOGIN_FAILURES) {
                users[index].failed_logins = 0;
                users[index].locked_until_ms = now + LOGIN_LOCK_MS;
                log_event("ACCOUNT_LOCKED username=%s fd=%d seconds=%lld",
                          username, client->socket_fd, LOGIN_LOCK_MS / 1000);
                send_account_locked(client->socket_fd, LOGIN_LOCK_MS);
                return;
            }
        }
        else {
            log_event("LOGIN_FAILED username=%s fd=%d", username, client->socket_fd);
        }
        send_message(client->socket_fd, "ERROR Invalid username or password\n");
        return;
    }

    users[index].failed_logins = 0;
    users[index].locked_until_ms = 0;
    if (users[index].is_logged_in) {
        send_message(client->socket_fd, "ERROR Account already logged in\n");
        return;
    }
    users[index].is_logged_in = 1;
    users[index].client_fd = client->socket_fd;
    client->user_index = index;
    log_event("LOGIN_SUCCESS username=%s fd=%d", username, client->socket_fd);
    send_message(client->socket_fd, "OK Login successful\n");
}

int verify_current_password(int client_index, const char *password) {
    int index = clients[client_index].user_index;
    return index >= 0 && index < user_count &&
           strcmp(users[index].password, password) == 0;
}

void set_new_password(int client_index, const char *password) {
    Client *client = &clients[client_index];
    int index = client->user_index;
    if (index < 0 || index >= user_count || !valid_field(password, PASSWORD_SIZE)) {
        send_message(client->socket_fd, "ERROR Invalid new password\n");
        return;
    }
    char old_password[PASSWORD_SIZE];
    snprintf(old_password, sizeof(old_password), "%s", users[index].password);
    snprintf(users[index].password, sizeof(users[index].password), "%s", password);
    if (save_users() < 0) {
        snprintf(users[index].password, sizeof(users[index].password), "%s", old_password);
        send_message(client->socket_fd, "ERROR Could not save new password\n");
        return;
    }
    memset(old_password, 0, sizeof(old_password));
    log_event("PASSWORD_CHANGED username=%s", users[index].username);
    send_message(client->socket_fd, "OK Password changed\n");
}

void logout_user(int client_index) {
    Client *client = &clients[client_index];
    if (client->user_index < 0) {
        send_message(client->socket_fd, "ERROR Not logged in\n");
        return;
    }
    const char *username = users[client->user_index].username;
    int old_room_id = client->current_room_id;
    remove_client_from_room(client_index);
    log_event("LOGOUT username=%s fd=%d previous_room=%d", username,
              client->socket_fd, old_room_id);
    int index = client->user_index;
    if (index < user_count) {
        users[index].is_logged_in = 0;
        users[index].client_fd = -1;
    }
    client->user_index = -1;
    send_message(client->socket_fd, "OK Logout successful\n");
}