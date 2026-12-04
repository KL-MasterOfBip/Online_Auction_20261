#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include "common.h"
#include "history.h"

#define HISTORY_FIELDS 8
#define HISTORY_LINE_SIZE 320
#define HISTORY_TIME_LENGTH 19

typedef struct {
    char time[HISTORY_TIME_LENGTH + 1];
    int room_id;
    int item_id;
    char item[ITEM_NAME_SIZE];
    char seller[USERNAME_SIZE];
    char result[8];
    char winner[USERNAME_SIZE];
    long long price;
} HistoryRecord;

int history_record(const char *seller, int room_id, int item_id,
                   const char *item_name, const char *result,
                   const char *winner, long long price) {
    FILE *file = fopen(HISTORY_DB, "a");
    if (file == NULL) {
        return -1;
    }

    char stamp[HISTORY_TIME_LENGTH + 1];
    time_t now = time(NULL);
    struct tm info;
    if (localtime_r(&now, &info) == NULL ||
        strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S", &info) == 0) {
        snprintf(stamp, sizeof(stamp), "1970-01-01T00:00:00");
    }

    int failed = fprintf(file, "%s\t%d\t%d\t%s\t%s\t%s\t%s\t%lld\n",
                         stamp, room_id, item_id, item_name, seller, result,
                         winner != NULL ? winner : "-", price) < 0;
    if (fflush(file) != 0) {
        failed = 1;
    }
    if (fclose(file) != 0) {
        failed = 1;
    }
    return failed ? -1 : 0;
}

static int parse_positive_int(const char *text, int *value) {
    char *end = NULL;
    errno = 0;
    long parsed = strtol(text, &end, 10);
    if (errno != 0 || text[0] == '\0' || *end != '\0' || parsed <= 0 || parsed > 2147483647L) {
        return 0;
    }
    *value = (int)parsed;
    return 1;
}

static int parse_price_field(const char *text, long long *value) {
    char *end = NULL;
    errno = 0;
    long long parsed = strtoll(text, &end, 10);
    if (errno != 0 || text[0] == '\0' || *end != '\0' || parsed < 0 || parsed > MAX_PRICE) {
        return 0;
    }
    *value = parsed;
    return 1;
}

static int copy_field(char *destination, size_t capacity, const char *source) {
    size_t length = strlen(source);
    if (length == 0 || length >= capacity) {
        return 0;
    }
    memcpy(destination, source, length + 1);
    return 1;
}

static int parse_record(char *line, HistoryRecord *record) {
    line[strcspn(line, "\r\n")] = '\0';

    char *fields[HISTORY_FIELDS];
    char *cursor = line;
    for (int i = 0; i < HISTORY_FIELDS - 1; i++) {
        fields[i] = cursor;
        char *tab = strchr(cursor, '\t');
        if (tab == NULL) {
            return 0;
        }
        *tab = '\0';
        cursor = tab + 1;
    }
    fields[HISTORY_FIELDS - 1] = cursor;
    if (strchr(cursor, '\t') != NULL) {
        return 0;
    }

    if (strlen(fields[0]) != HISTORY_TIME_LENGTH || fields[0][10] != 'T') {
        return 0;
    }
    memcpy(record->time, fields[0], HISTORY_TIME_LENGTH + 1);

    if (!parse_positive_int(fields[1], &record->room_id) ||
        !parse_positive_int(fields[2], &record->item_id) ||
        !copy_field(record->item, sizeof(record->item), fields[3]) ||
        !copy_field(record->seller, sizeof(record->seller), fields[4]) ||
        !copy_field(record->result, sizeof(record->result), fields[5]) ||
        !copy_field(record->winner, sizeof(record->winner), fields[6]) ||
        !parse_price_field(fields[7], &record->price)) {
        return 0;
    }

    if (strcmp(record->result, "SOLD") == 0) {
        return strcmp(record->winner, "-") != 0 && record->price > 0;
    }
    if (strcmp(record->result, "NO_SALE") == 0) {
        return strcmp(record->winner, "-") == 0;
    }
    return 0;
}

void send_history(int client_index) {
    Client *client = &clients[client_index];
    int socket_fd = client->socket_fd;

    if (client->user_index < 0 || client->user_index >= user_count) {
        send_message(socket_fd, "ERROR Not logged in\n");
        return;
    }
    const char *username = users[client->user_index].username;

    HistoryRecord recent[HISTORY_LIMIT];
    int count = 0;

    FILE *file = fopen(HISTORY_DB, "r");
    if (file == NULL) {
        if (errno != ENOENT) {
            send_message(socket_fd, "ERROR Could not read history\n");
            return;
        }
    }
    else {
        char line[HISTORY_LINE_SIZE];
        while (fgets(line, sizeof(line), file) != NULL) {
            size_t length = strlen(line);
            if (length > 0 && line[length - 1] != '\n' && !feof(file)) {
                int ch;
                while ((ch = fgetc(file)) != EOF && ch != '\n') {
                }
                continue;
            }

            HistoryRecord record;
            if (!parse_record(line, &record)) {
                continue;
            }
            int is_seller = strcmp(record.seller, username) == 0;
            int is_winner = strcmp(record.result, "SOLD") == 0 &&
                            strcmp(record.winner, username) == 0;
            if (!is_seller && !is_winner) {
                continue;
            }

            if (count == HISTORY_LIMIT) {
                memmove(recent, recent + 1, (HISTORY_LIMIT - 1) * sizeof(recent[0]));
                count--;
            }
            recent[count++] = record;
        }
        int read_failed = ferror(file);
        fclose(file);
        if (read_failed) {
            send_message(socket_fd, "ERROR Could not read history\n");
            return;
        }
    }

    if (send_message(socket_fd, "OK HISTORY\n") < 0) {
        return;
    }
    if (count == 0) {
        send_message(socket_fd, "NO_RECORDS\n");
    }
    for (int i = count - 1; i >= 0; i--) {
        char response[512];
        const char *role = strcmp(recent[i].seller, username) == 0 ? "SELLER" : "BUYER";
        snprintf(response, sizeof(response),
                 "RECORD %s ROOM %d ITEM %d %s SELLER %s RESULT %s WINNER %s PRICE %lld ROLE %s\n",
                 recent[i].time, recent[i].room_id, recent[i].item_id, recent[i].item,
                 recent[i].seller, recent[i].result, recent[i].winner, recent[i].price, role);
        if (send_message(socket_fd, response) < 0) {
            return;
        }
    }
    send_message(socket_fd, "END_HISTORY\n");
}
