#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "common.h"
#include "client_handler.h"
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

static void test_buy_now_rules(void) {
    setup();
    clients[2].socket_fd = 102;
    create_room(0, "buyroom");
    int room_id = rooms[0].room_id;
    join_room(0, room_id);
    join_room(1, room_id);
    add_item(0, room_id, "Laptop", 100000, 500000);
    add_item(0, room_id, "Phone", 200000, 600000);
    add_item(0, room_id, "Tablet", 300000, 900000);
    int laptop = items[0].item_id;
    int phone = items[1].item_id;
    int tablet = items[2].item_id;

    reset_output();
    buy_now(1, laptop);
    CHECK(strstr(output, "ERROR Item is not being auctioned") != NULL,
          "BUY_NOW is rejected before any auction starts");
    CHECK(items[0].status == ITEM_PENDING && items[0].highest_bidder == -1 &&
          items[0].current_price == 100000,
          "rejected BUY_NOW leaves a pending item untouched");

    int selection[2] = {phone, tablet};
    start_auction(0, room_id, selection, 2);
    CHECK(rooms[0].current_item_id == phone && items[1].status == ITEM_AUCTIONING,
          "auction starts with the first selected item");

    reset_output();
    buy_now(1, tablet);
    CHECK(strstr(output, "ERROR Item is not being auctioned") != NULL,
          "BUY_NOW is rejected for a queued item");
    CHECK(items[2].status == ITEM_PENDING && items[2].highest_bidder == -1,
          "queued item stays pending after rejected BUY_NOW");

    reset_output();
    buy_now(1, laptop);
    CHECK(strstr(output, "ERROR Item is not being auctioned") != NULL,
          "BUY_NOW is rejected for an item outside the selection");
    CHECK(items[0].status == ITEM_PENDING, "unselected item stays pending");
    CHECK(rooms[0].current_item_id == phone && items[1].status == ITEM_AUCTIONING,
          "rejected BUY_NOW does not disturb the running item");

    reset_output();
    buy_now(0, phone);
    CHECK(strstr(output, "ERROR Cannot buy own item") != NULL,
          "owner still cannot BUY_NOW own item");

    reset_output();
    buy_now(2, phone);
    CHECK(strstr(output, "ERROR Not logged in") != NULL,
          "guest cannot BUY_NOW");

    reset_output();
    buy_now(1, phone);
    CHECK(strstr(output, "OK BUY_NOW") != NULL && items[1].status == ITEM_ENDED &&
          items[1].current_price == 600000 && items[1].highest_bidder == 1,
          "BUY_NOW succeeds for the item being auctioned");

    reset_output();
    buy_now(1, phone);
    CHECK(strstr(output, "ERROR Item is no longer available") != NULL,
          "BUY_NOW on a sold item reports it is no longer available");

    reset_output();
    buy_now(1, tablet);
    CHECK(strstr(output, "ERROR Item is not being auctioned") != NULL,
          "queued item is still rejected while sold item awaits NEXT_ITEM");

    next_item(0, room_id);
    CHECK(rooms[0].current_item_id == tablet && items[2].status == ITEM_AUCTIONING,
          "NEXT_ITEM moves to the queued item");
    reset_output();
    buy_now(1, tablet);
    CHECK(strstr(output, "OK BUY_NOW") != NULL && items[2].status == ITEM_ENDED &&
          items[2].current_price == 900000,
          "BUY_NOW succeeds once the queued item becomes current");
    CHECK(items[0].status == ITEM_PENDING, "unselected item never changed state");

    setup();
    create_room(0, "stoproom");
    room_id = rooms[0].room_id;
    join_room(0, room_id);
    join_room(1, room_id);
    add_item(0, room_id, "Camera", 100000, 400000);
    int camera = items[0].item_id;
    start_auction(0, room_id, &camera, 1);
    request_stop_auction(0, room_id);
    confirm_stop_auction(0, "y");
    CHECK(rooms[0].current_item_id == 0 && items[0].status == ITEM_PENDING,
          "stopped auction requeues the item as pending");
    reset_output();
    buy_now(1, camera);
    CHECK(strstr(output, "ERROR Item is not being auctioned") != NULL &&
          items[0].status == ITEM_PENDING,
          "BUY_NOW is rejected after the auction was stopped");

    start_auction(0, room_id, &camera, 1);
    reset_output();
    buy_now(1, 999);
    CHECK(strstr(output, "ERROR Item not found") != NULL,
          "BUY_NOW on an unknown item reports not found");
}

static void run_command(int client_index, const char *line) {
    char buffer[BUFFER_SIZE];
    snprintf(buffer, sizeof(buffer), "%s", line);
    handle_command(client_index, buffer);
}

static void run_number(int client_index, long long value) {
    char line[32];
    snprintf(line, sizeof(line), "%lld", value);
    run_command(client_index, line);
}

static void test_interactive_prompts(void) {
    setup();
    clients[2].socket_fd = 102;
    create_room(0, "promptroom");
    int room_id = rooms[0].room_id;
    join_room(0, room_id);
    join_room(1, room_id);
    add_item(0, room_id, "Laptop", 100000, 500000);
    add_item(0, room_id, "Phone", 200000, 600000);
    add_item(0, room_id, "Tablet", 300000, 900000);
    int laptop = items[0].item_id;
    int phone = items[1].item_id;
    int tablet = items[2].item_id;

    reset_output();
    run_command(0, "REMOVE_ITEM");
    CHECK(strstr(output, "Item ID:") != NULL && clients[0].input_state == REMOVE_ITEM_ID,
          "bare REMOVE_ITEM prompts for the item ID");
    reset_output();
    run_command(0, "abc");
    CHECK(strstr(output, "ERROR Invalid item ID") != NULL && strstr(output, "Item ID:") != NULL &&
          clients[0].input_state == REMOVE_ITEM_ID,
          "REMOVE_ITEM prompt rejects a non-numeric ID and asks again");
    reset_output();
    run_command(0, "");
    CHECK(strstr(output, "ERROR Invalid item ID") != NULL && clients[0].input_state == REMOVE_ITEM_ID,
          "REMOVE_ITEM prompt rejects empty input and asks again");
    reset_output();
    run_number(0, 999);
    CHECK(strstr(output, "ERROR Item not found") != NULL && strstr(output, "Item ID:") != NULL &&
          clients[0].input_state == REMOVE_ITEM_ID,
          "REMOVE_ITEM prompt rejects an unknown ID and asks again");
    reset_output();
    run_number(0, laptop);
    CHECK(strstr(output, "OK ITEM_REMOVED") != NULL && !items[0].is_active &&
          clients[0].input_state == INPUT_COMMAND,
          "REMOVE_ITEM prompt removes the item and returns to command mode");

    reset_output();
    run_command(1, "REMOVE_ITEM");
    run_number(1, phone);
    CHECK(strstr(output, "ERROR Not room owner") != NULL && items[1].is_active &&
          clients[1].input_state == INPUT_COMMAND,
          "REMOVE_ITEM prompt by a non-owner is rejected and ends the prompt");

    reset_output();
    run_command(0, "REMOVE_ITEM 2");
    CHECK(strstr(output, "OK ITEM_REMOVED") != NULL && !items[1].is_active,
          "one-line REMOVE_ITEM still works");

    reset_output();
    run_command(2, "REMOVE_ITEM");
    run_command(2, "BID");
    run_command(2, "BUY_NOW");
    CHECK(strstr(output, "Item ID:") == NULL && clients[2].input_state == INPUT_COMMAND,
          "guest is not prompted for REMOVE_ITEM, BID or BUY_NOW");
    CHECK(strstr(output, "ERROR Not logged in") != NULL, "guest receives Not logged in");

    start_auction(0, room_id, &tablet, 1);

    reset_output();
    run_command(1, "BID");
    CHECK(strstr(output, "Item ID:") != NULL && clients[1].input_state == BID_ITEM_ID,
          "bare BID prompts for the item ID");
    reset_output();
    run_command(1, "x");
    CHECK(strstr(output, "ERROR Invalid item ID") != NULL && clients[1].input_state == BID_ITEM_ID,
          "BID prompt rejects a non-numeric ID and asks again");
    reset_output();
    run_number(1, 999);
    CHECK(strstr(output, "ERROR Item not found") != NULL && clients[1].input_state == BID_ITEM_ID,
          "BID prompt rejects an unknown ID and asks again");
    reset_output();
    run_number(1, tablet);
    CHECK(strstr(output, "Price:") != NULL && clients[1].input_state == BID_PRICE &&
          clients[1].pending_item_id == tablet,
          "BID prompt asks for the price after a valid item ID");
    reset_output();
    run_command(1, "abc");
    CHECK(strstr(output, "ERROR Invalid price") != NULL && strstr(output, "Price:") != NULL &&
          clients[1].input_state == BID_PRICE,
          "BID prompt rejects an invalid price and asks again");
    reset_output();
    run_number(1, 310000);
    CHECK(strstr(output, "OK BID_ACCEPTED") != NULL && items[2].current_price == 310000 &&
          items[2].highest_bidder == 1 && clients[1].input_state == INPUT_COMMAND &&
          clients[1].pending_item_id == 0,
          "BID prompt places the bid and returns to command mode");

    reset_output();
    run_command(1, "BID");
    run_number(1, tablet);
    run_number(1, 100);
    CHECK(strstr(output, "ERROR Bid must be at least") != NULL && items[2].current_price == 310000 &&
          clients[1].input_state == INPUT_COMMAND,
          "BID prompt reports a too-low price and ends the prompt");

    reset_output();
    run_command(1, "BID 3 330000");
    CHECK(strstr(output, "OK BID_ACCEPTED") != NULL && items[2].current_price == 330000,
          "one-line BID still works");

    reset_output();
    run_command(1, "BUY_NOW");
    CHECK(strstr(output, "Item ID:") != NULL && clients[1].input_state == BUY_NOW_ITEM_ID,
          "bare BUY_NOW prompts for the item ID");
    reset_output();
    run_command(1, "abc");
    CHECK(strstr(output, "ERROR Invalid item ID") != NULL && clients[1].input_state == BUY_NOW_ITEM_ID,
          "BUY_NOW prompt rejects a non-numeric ID and asks again");
    reset_output();
    run_number(1, 999);
    CHECK(strstr(output, "ERROR Item not found") != NULL && clients[1].input_state == BUY_NOW_ITEM_ID,
          "BUY_NOW prompt rejects an unknown ID and asks again");
    reset_output();
    run_number(1, tablet);
    CHECK(strstr(output, "OK BUY_NOW") != NULL && items[2].status == ITEM_ENDED &&
          items[2].highest_bidder == 1 && clients[1].input_state == INPUT_COMMAND,
          "BUY_NOW prompt buys the item and returns to command mode");

    reset_output();
    run_command(0, "BID");
    CHECK(clients[0].input_state == BID_ITEM_ID && clients[1].input_state == INPUT_COMMAND,
          "prompt state is tracked per client");
    clients[0].input_state = INPUT_COMMAND;
}

int main(void) {
    test_user_persistence();
    test_room_and_auction();
    test_buy_now_rules();
    test_interactive_prompts();
    printf("\nAssertions: %d, Failures: %d\n", assertions, failures);
    return failures == 0 ? 0 : 1;
}
