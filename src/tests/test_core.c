#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "common.h"
#include "user.h"
#include "room.h"
#include "item.h"

Client clients[MAX_CLIENTS];
User users[MAX_USERS];
AuctionRoom rooms[MAX_ROOMS];
AuctionItem items[MAX_ITEMS];
int user_count = 0;
int next_room_id = 1;
int next_item_id = 1;

static char output[32768];
static int assertions = 0;
static int failures = 0;

int send_all(int socket_fd, const char *data, int length) {
    (void)socket_fd;
    (void)data;
    return length;
}

int send_message(int socket_fd, const char *message) {
    (void)socket_fd;
    size_t used = strlen(output);
    size_t remaining = sizeof(output) - used;
    if (remaining > 1) strncat(output, message, remaining - 1);
    return (int)strlen(message);
}

void log_event(const char *format, ...) {
    (void)format;
}

#define CHECK(condition, description) do { \
    assertions++; \
    if (condition) printf("[PASS] %s\n", description); \
    else { printf("[FAIL] %s\n", description); failures++; } \
} while (0)

static void reset_output(void) { output[0] = '\0'; }

static void setup(void) {
    memset(clients, 0, sizeof(clients));
    memset(users, 0, sizeof(users));
    memset(rooms, 0, sizeof(rooms));
    memset(items, 0, sizeof(items));
    user_count = 0;
    next_room_id = 1;
    next_item_id = 1;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        clients[i].socket_fd = -1;
        clients[i].user_index = -1;
        clients[i].current_room_id = -1;
        clients[i].input_state = INPUT_COMMAND;
    }
    clients[0].socket_fd = 100;
    clients[1].socket_fd = 101;
    clients[0].user_index = 0;
    clients[1].user_index = 1;
    users[0].client_fd = 100;
    users[1].client_fd = 101;
    snprintf(users[0].username, sizeof(users[0].username), "alice");
    snprintf(users[0].password, sizeof(users[0].password), "oldpass");
    snprintf(users[1].username, sizeof(users[1].username), "bob");
    snprintf(users[1].password, sizeof(users[1].password), "bobpass");
    users[0].is_logged_in = 1;
    users[1].is_logged_in = 1;
    user_count = 2;
    reset_output();
}

static void test_user_persistence(void) {
    setup();
    user_count = 0;
    clients[0].user_index = -1;
    register_user(0, "persist_user", "persist_pass");
    CHECK(user_count == 1, "register_user adds an account");
    CHECK(strstr(output, "OK Account registered") != NULL, "registration response sent");
    FILE *db = fopen("users.db", "r");
    CHECK(db != NULL, "users.db created");
    if (db) fclose(db);
    memset(users, 0, sizeof(users));
    user_count = 0;
    CHECK(load_users() == 0 && user_count == 1, "load_users restores saved account");
    CHECK(strcmp(users[0].username, "persist_user") == 0, "loaded username matches");
    CHECK(strcmp(users[0].password, "persist_pass") == 0, "loaded plaintext password matches");
    clients[0].user_index = 0;
    clients[0].socket_fd = 100;
    CHECK(verify_current_password(0, "persist_pass"), "current password verification succeeds");
    set_new_password(0, "changed_pass");
    CHECK(strcmp(users[0].password, "changed_pass") == 0, "new password updates in memory");
    memset(users, 0, sizeof(users));
    user_count = 0;
    CHECK(load_users() == 0 && strcmp(users[0].password, "changed_pass") == 0,
          "password change persists to users.db");
    unlink("users.db");
}

static void test_room_and_auction(void) {
    setup();
    create_room(0, "testroom");
    int room_id = rooms[0].room_id;
    CHECK(room_id > 0 && rooms[0].is_active, "create_room creates active room");

    join_room(0, room_id);
    CHECK(clients[0].current_room_id == room_id, "room owner can join room");
    join_room(1, room_id);
    CHECK(clients[1].current_room_id == room_id && rooms[0].member_count == 2,
          "second member joins and count increments");
    CHECK(strstr(output, "EVENT MEMBER_JOINED bob") != NULL,
          "existing member receives MEMBER_JOINED");

    add_item(0, room_id, "Laptop", 100000, 500000);
    CHECK(items[0].is_active && items[0].current_price == 100000,
          "add_item initializes current price");
    reset_output();
    list_items(1, room_id);
    CHECK(strstr(output, "CURRENT 100000 LEADER NONE") != NULL,
          "LIST_ITEMS includes CURRENT and LEADER");

    int item_id = items[0].item_id;
    start_auction(0, room_id, &item_id, 1);
    CHECK(items[0].status == ITEM_AUCTIONING && rooms[0].current_item_id == item_id,
          "start_auction activates selected item");
    reset_output();
    send_auction_status(1, room_id);
    CHECK(strstr(output, "AUCTION_STATUS ITEM") != NULL,
          "AUCTION_STATUS returns active auction state");

    place_bid(1, item_id, 150000);
    CHECK(items[0].current_price == 150000 && items[0].highest_bidder == 1,
          "valid bid updates current price and leader");
    reset_output();
    place_bid(1, item_id, 150001);
    CHECK(strstr(output, "ERROR Bid must be at least") != NULL,
          "bid below minimum increment is rejected");

    struct timespec delay = {0, 120000000L};
    nanosleep(&delay, NULL);
    process_auction_timers();
    CHECK(items[0].calls_sent >= 1, "auction timer emits first call after idle deadline");

    buy_now(1, item_id);
    CHECK(items[0].status == ITEM_ENDED && items[0].current_price == 500000,
          "BUY_NOW ends auction at buy-now price");

    reset_output();
    leave_room(1);
    CHECK(clients[1].current_room_id == -1 && rooms[0].member_count == 1,
          "leave_room clears membership and decrements count");
    CHECK(strstr(output, "EVENT MEMBER_LEFT bob") != NULL,
          "remaining member receives MEMBER_LEFT");
}

int main(void) {
    test_user_persistence();
    test_room_and_auction();
    printf("\nAssertions: %d, Failures: %d\n", assertions, failures);
    return failures == 0 ? 0 : 1;
}
