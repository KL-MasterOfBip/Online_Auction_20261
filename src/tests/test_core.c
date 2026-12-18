#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include "common.h"
#include "client_handler.h"
#include "user.h"
#include "room.h"
#include "item.h"
#include "history.h"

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

static int count_text(const char *text, const char *needle) {
    int total = 0;
    for (const char *cursor = strstr(text, needle); cursor != NULL;
         cursor = strstr(cursor + strlen(needle), needle)) {
        total++;
    }
    return total;
}

static int count_file_lines(const char *path) {
    FILE *file = fopen(path, "r");
    if (file == NULL) {
        return -1;
    }
    int lines = 0;
    int ch;
    while ((ch = fgetc(file)) != EOF) {
        if (ch == '\n') {
            lines++;
        }
    }
    fclose(file);
    return lines;
}

static void drain_item_timers(int item_index) {
    struct timespec delay = {0, 100000000L};
    for (int i = 0; i < 20 && items[item_index].status != ITEM_ENDED; i++) {
        nanosleep(&delay, NULL);
        process_auction_timers();
    }
}

static void test_history(void) {
    unlink(HISTORY_DB);
    setup();
    clients[2].socket_fd = 102;
    clients[2].user_index = 2;
    snprintf(users[2].username, sizeof(users[2].username), "carol");
    users[2].is_logged_in = 1;
    user_count = 3;

    create_room(0, "histroom");
    int room_id = rooms[0].room_id;
    join_room(0, room_id);
    join_room(1, room_id);
    add_item(0, room_id, "Laptop", 100000, 500000);
    add_item(0, room_id, "Phone", 200000, 600000);
    add_item(0, room_id, "Tablet", 300000, 900000);
    add_item(0, room_id, "Camera", 400000, 1000000);
    int selection[4] = {items[0].item_id, items[1].item_id, items[2].item_id, items[3].item_id};
    start_auction(0, room_id, selection, 4);
    CHECK(count_file_lines(HISTORY_DB) == -1, "no history file exists before an item ends");

    buy_now(1, selection[0]);
    CHECK(count_file_lines(HISTORY_DB) == 1, "BUY_NOW writes one history record");

    next_item(0, room_id);
    CHECK(count_file_lines(HISTORY_DB) == 1, "NEXT_ITEM after a sale does not duplicate the record");

    place_bid(1, selection[1], 210000);
    drain_item_timers(1);
    CHECK(items[1].status == ITEM_ENDED && count_file_lines(HISTORY_DB) == 2,
          "sale by the third going-call writes a history record");

    next_item(0, room_id);
    next_item(0, room_id);
    CHECK(items[2].status == ITEM_ENDED && items[2].highest_bidder < 0 &&
          count_file_lines(HISTORY_DB) == 3,
          "NEXT_ITEM on an item without bids writes a NO_SALE record");

    reset_output();
    place_bid(1, selection[3], 1000000);
    CHECK(items[3].status == ITEM_ENDED && items[3].current_price == 1000000 &&
          count_file_lines(HISTORY_DB) == 4,
          "bid reaching the buy-now price writes a SOLD record");

    request_stop_auction(0, room_id);
    confirm_stop_auction(0, "y");
    add_item(0, room_id, "Mouse", 50000, 90000);
    int mouse = items[4].item_id;
    start_auction(0, room_id, &mouse, 1);
    request_stop_auction(0, room_id);
    confirm_stop_auction(0, "y");
    CHECK(items[4].status == ITEM_PENDING && count_file_lines(HISTORY_DB) == 4,
          "stopping an auction does not write a history record");

    FILE *file = fopen(HISTORY_DB, "r");
    char first[256] = "";
    if (file != NULL) {
        if (fgets(first, sizeof(first), file) == NULL) first[0] = '\0';
        fclose(file);
    }
    CHECK(count_text(first, "\t") == 7 && strstr(first, "\tLaptop\talice\tSOLD\tbob\t500000") != NULL,
          "history line is tab separated with item, seller, result, winner and price");

    reset_output();
    send_history(1);
    CHECK(strstr(output, "OK HISTORY") != NULL && strstr(output, "END_HISTORY") != NULL &&
          count_text(output, "RECORD ") == 3 && count_text(output, "ROLE BUYER") == 3,
          "buyer sees only the three items won");
    CHECK(strstr(output, "Phone") < strstr(output, "Laptop") && strstr(output, "Camera") < strstr(output, "Phone"),
          "records are listed newest first");
    CHECK(strstr(output, "Tablet") == NULL && strstr(output, "Mouse") == NULL,
          "buyer does not see unsold or stopped items");
    CHECK(strstr(output, "Camera SELLER alice RESULT SOLD WINNER bob PRICE 1000000") != NULL,
          "record shows item, seller, result, winner and price");

    reset_output();
    send_history(0);
    CHECK(count_text(output, "RECORD ") == 4 && count_text(output, "ROLE SELLER") == 4 &&
          strstr(output, "Tablet SELLER alice RESULT NO_SALE WINNER - PRICE 0") != NULL,
          "seller sees every ended item including NO_SALE");

    reset_output();
    send_history(2);
    CHECK(strstr(output, "OK HISTORY") != NULL && strstr(output, "NO_RECORDS") != NULL &&
          count_text(output, "RECORD ") == 0,
          "user without records gets NO_RECORDS");

    memset(rooms, 0, sizeof(rooms));
    memset(items, 0, sizeof(items));
    reset_output();
    send_history(1);
    CHECK(count_text(output, "RECORD ") == 3,
          "history survives loss of in-memory rooms and items");

    reset_output();
    run_command(1, "HISTORY");
    CHECK(strstr(output, "OK HISTORY") != NULL && count_text(output, "RECORD ") == 3,
          "HISTORY command lists records without prompting");
    CHECK(clients[1].input_state == INPUT_COMMAND, "HISTORY does not enter a prompt state");
    reset_output();
    run_command(1, "HISTORY now");
    CHECK(strstr(output, "ERROR Invalid command or arguments") != NULL,
          "HISTORY with arguments is rejected");
    clients[2].user_index = -1;
    reset_output();
    run_command(2, "HISTORY");
    CHECK(strstr(output, "ERROR Not logged in") != NULL, "guest cannot use HISTORY");
    reset_output();
    run_command(1, "HELP");
    CHECK(strstr(output, "HISTORY") != NULL, "HELP lists HISTORY");

    unlink(HISTORY_DB);
    reset_output();
    send_history(1);
    CHECK(strstr(output, "OK HISTORY") != NULL && strstr(output, "NO_RECORDS") != NULL,
          "missing history file is treated as empty");

    for (int i = 1; i <= 25; i++) {
        char name[16];
        snprintf(name, sizeof(name), "Item%d", i);
        history_record("alice", 1, i, name, "SOLD", "bob", 1000L * i);
    }
    reset_output();
    send_history(1);
    CHECK(count_text(output, "RECORD ") == HISTORY_LIMIT && strstr(output, "Item25 ") != NULL &&
          strstr(output, "Item6 ") != NULL && strstr(output, "Item5 ") == NULL,
          "history is limited to the newest 20 records");
    CHECK(strstr(output, "Item25 ") < strstr(output, "Item24 "), "limited list is newest first");
    unlink(HISTORY_DB);

    file = fopen(HISTORY_DB, "w");
    if (file != NULL) {
        fprintf(file, "garbage line\n");
        fprintf(file, "\n");
        fprintf(file, "2026-01-01T10:00:00\t1\t1\tGood1\talice\tSOLD\tbob\t1000\n");
        fprintf(file, "2026-01-01T10:00:00\t1\t2\tBadResult\talice\tLOST\tbob\t1000\n");
        fprintf(file, "2026-01-01T10:00:00\t1\t3\tBadPrice\talice\tSOLD\tbob\tabc\n");
        fprintf(file, "2026-01-01T10:00:00\t1\t4\tNegPrice\talice\tSOLD\tbob\t-5\n");
        fprintf(file, "2026-01-01T10:00:00\t0\t5\tBadRoom\talice\tSOLD\tbob\t1000\n");
        fprintf(file, "2026-01-01T10:00:00\t1\t6\tNoWinner\talice\tSOLD\t-\t1000\n");
        fprintf(file, "2026-01-01T10:00:00\t1\t7\tSaleWithWinner\talice\tNO_SALE\tbob\t0\n");
        fprintf(file, "bad-time\t1\t8\tBadTime\talice\tSOLD\tbob\t1000\n");
        fprintf(file, "2026-01-01T10:00:00\t1\t9\tTooMany\talice\tSOLD\tbob\t1000\textra\n");
        fprintf(file, "2026-01-01T10:00:00\t1\t10\tTooFew\talice\tSOLD\tbob\n");
        fprintf(file, "2026-01-01T10:00:00\t1\t11\t");
        for (int i = 0; i < 400; i++) fputc('x', file);
        fprintf(file, "\talice\tSOLD\tbob\t1000\n");
        fprintf(file, "2026-01-01T10:00:00\t1\t12\tGood2\talice\tNO_SALE\t-\t0\n");
        fprintf(file, "2026-01-01T10:00:00\t1\t13\tGood3\tcarol\tSOLD\tbob\t2000");
        fclose(file);
    }
    clients[2].user_index = 2;
    reset_output();
    send_history(1);
    CHECK(count_text(output, "RECORD ") == 2 && strstr(output, "Good1") != NULL &&
          strstr(output, "Good3") != NULL && strstr(output, "Good2") == NULL,
          "corrupt, oversized and inconsistent lines are skipped, last line without newline is kept");
    reset_output();
    send_history(0);
    CHECK(count_text(output, "RECORD ") == 2 && strstr(output, "Good1") != NULL &&
          strstr(output, "Good2") != NULL && strstr(output, "NO_SALE") != NULL,
          "seller view keeps valid SOLD and NO_SALE records only");
    unlink(HISTORY_DB);

    snprintf(users[2].username, sizeof(users[2].username), "-");
    history_record("alice", 1, 1, "Unsold", "NO_SALE", NULL, 0);
    reset_output();
    send_history(2);
    CHECK(count_text(output, "RECORD ") == 0,
          "a user named dash does not match NO_SALE placeholders");
    unlink(HISTORY_DB);

    mkdir(HISTORY_DB, 0700);
    CHECK(history_record("alice", 1, 1, "Laptop", "SOLD", "bob", 1000) == -1,
          "history_record reports failure when the file cannot be opened");
    reset_output();
    send_history(1);
    CHECK(strstr(output, "ERROR Could not read history") != NULL,
          "unreadable history file is reported as an error");
    rmdir(HISTORY_DB);
}

static void login_attempt(int client_index, const char *username, const char *password) {
    char line[BUFFER_SIZE];
    snprintf(line, sizeof(line), "LOGIN %s %s", username, password);
    run_command(client_index, line);
}

static void test_login_lockout(void) {
    setup();
    clients[2].socket_fd = 102;
    clients[3].socket_fd = 103;
    snprintf(users[2].username, sizeof(users[2].username), "carol");
    snprintf(users[2].password, sizeof(users[2].password), "carolpass");
    snprintf(users[3].username, sizeof(users[3].username), "dave");
    snprintf(users[3].password, sizeof(users[3].password), "davepass");
    users[2].client_fd = -1;
    users[3].client_fd = -1;
    user_count = 4;
    const char *locked_text = "ERROR Account temporarily locked. Try again in";

    reset_output();
    login_attempt(0, "carol", "wrong");
    CHECK(strstr(output, "ERROR Already logged in") != NULL && users[2].failed_logins == 0,
          "login attempt by an already logged-in client is not counted");

    for (int i = 0; i < 4; i++) {
        reset_output();
        login_attempt(2, "carol", "wrong");
    }
    CHECK(strstr(output, "ERROR Invalid username or password") != NULL &&
          strstr(output, "locked") == NULL && users[2].failed_logins == 4 &&
          clients[2].user_index == -1,
          "four wrong passwords are rejected without locking");
    reset_output();
    login_attempt(2, "carol", "carolpass");
    CHECK(strstr(output, "OK Login successful") != NULL && users[2].failed_logins == 0,
          "correct password after four failures logs in and resets the counter");
    logout_user(2);

    for (int i = 0; i < 4; i++) {
        login_attempt(2, "carol", "wrong");
    }
    reset_output();
    login_attempt(2, "carol", "wrong");
    CHECK(strstr(output, "ERROR Account temporarily locked. Try again in 60 seconds") != NULL &&
          users[2].locked_until_ms > 0 && users[2].failed_logins == 0,
          "fifth consecutive wrong password locks the account for 60 seconds");

    long long locked_until = users[2].locked_until_ms;
    reset_output();
    login_attempt(2, "carol", "carolpass");
    CHECK(strstr(output, locked_text) != NULL && clients[2].user_index == -1 &&
          !users[2].is_logged_in,
          "correct password is rejected while the account is locked");
    reset_output();
    login_attempt(2, "carol", "wrong");
    CHECK(strstr(output, locked_text) != NULL && users[2].locked_until_ms == locked_until &&
          users[2].failed_logins == 0,
          "attempts during the lock neither extend it nor count as failures");
    reset_output();
    login_attempt(3, "carol", "carolpass");
    CHECK(strstr(output, locked_text) != NULL && clients[3].user_index == -1,
          "the lock applies to every client");
    reset_output();
    login_attempt(3, "dave", "davepass");
    CHECK(strstr(output, "OK Login successful") != NULL && clients[3].user_index == 3,
          "other accounts are not affected by the lock");
    logout_user(3);

    reset_output();
    run_command(2, "LOGIN");
    run_command(2, "carol");
    run_command(2, "carolpass");
    CHECK(strstr(output, locked_text) != NULL && clients[2].input_state == INPUT_COMMAND &&
          clients[2].pending_username[0] == '\0' && clients[2].user_index == -1,
          "interactive LOGIN honors the lock and clears the prompt state");

    users[2].locked_until_ms = 1;
    reset_output();
    login_attempt(2, "carol", "carolpass");
    CHECK(strstr(output, "OK Login successful") != NULL && users[2].locked_until_ms == 0 &&
          clients[2].user_index == 2,
          "login works again once the lock has expired");
    logout_user(2);

    for (int i = 0; i < 5; i++) {
        login_attempt(2, "carol", "wrong");
    }
    users[2].locked_until_ms = 1;
    reset_output();
    login_attempt(2, "carol", "wrong");
    CHECK(strstr(output, "ERROR Invalid username or password") != NULL &&
          strstr(output, "locked") == NULL && users[2].failed_logins == 1,
          "failure counter restarts from zero after the lock expires");

    for (int i = 0; i < 5; i++) {
        reset_output();
        run_command(3, "LOGIN");
        run_command(3, "dave");
        run_command(3, "nope");
    }
    CHECK(strstr(output, locked_text) != NULL && users[3].locked_until_ms > 0 &&
          clients[3].input_state == INPUT_COMMAND,
          "failures from the interactive LOGIN flow also lock the account");

    for (int i = 0; i < 12; i++) {
        reset_output();
        login_attempt(2, "ghost", "wrong");
    }
    CHECK(strstr(output, "ERROR Invalid username or password") != NULL &&
          strstr(output, "locked") == NULL,
          "unknown usernames are never reported as locked");

    reset_output();
    login_attempt(2, "bob", "wrong");
    login_attempt(2, "bob", "wrong");
    CHECK(users[1].failed_logins == 2, "wrong passwords for another account are counted separately");
    reset_output();
    login_attempt(2, "bob", "bobpass");
    CHECK(strstr(output, "ERROR Account already logged in") != NULL && users[1].failed_logins == 0 &&
          clients[2].user_index == -1,
          "correct password resets the counter even if the account is already in use");
}

static int count_active_items(void) {
    int total = 0;
    for (int i = 0; i < MAX_ITEMS; i++) {
        if (items[i].is_active) {
            total++;
        }
    }
    return total;
}

static void test_delete_room(void) {
    unlink(HISTORY_DB);
    setup();
    clients[2].socket_fd = 102;
    const char *busy_text = "ERROR Auction in progress. Use STOP_AUCTION first";

    create_room(0, "delroom");
    int room_id = rooms[0].room_id;
    join_room(0, room_id);
    join_room(1, room_id);
    add_item(0, room_id, "Laptop", 100000, 500000);
    add_item(0, room_id, "Phone", 200000, 600000);
    int laptop = items[0].item_id;
    int phone = items[1].item_id;

    create_room(0, "keeproom");
    int keep_id = rooms[1].room_id;
    add_item(0, keep_id, "Camera", 100000, 400000);
    int camera = items[2].item_id;

    reset_output();
    delete_room(2, room_id);
    CHECK(strstr(output, "ERROR Not logged in") != NULL && rooms[0].is_active,
          "guest cannot delete a room");
    reset_output();
    delete_room(1, room_id);
    CHECK(strstr(output, "ERROR Not room owner") != NULL && rooms[0].is_active &&
          clients[1].current_room_id == room_id && count_room_items(room_id) == 2,
          "non-owner cannot delete a room and stays in it");
    reset_output();
    delete_room(0, 999);
    CHECK(strstr(output, "ERROR Room not found") != NULL, "unknown room cannot be deleted");

    start_auction(0, room_id, &laptop, 1);
    reset_output();
    delete_room(0, room_id);
    CHECK(strstr(output, busy_text) != NULL && rooms[0].is_active &&
          rooms[0].member_count == 2 && items[0].status == ITEM_AUCTIONING,
          "room with a running auction cannot be deleted");
    buy_now(1, laptop);
    reset_output();
    delete_room(0, room_id);
    CHECK(strstr(output, busy_text) != NULL && rooms[0].is_active,
          "room waiting for NEXT_ITEM cannot be deleted");
    request_stop_auction(0, room_id);
    confirm_stop_auction(0, "y");
    CHECK(rooms[0].current_item_id == 0, "stopping the auction makes the room deletable");

    reset_output();
    delete_room(0, room_id);
    CHECK(strstr(output, "OK ROOM_DELETED ID:") != NULL && !rooms[0].is_active,
          "owner deletes an idle room");
    CHECK(strstr(output, "EVENT ROOM_DELETED") != NULL && strstr(output, "delroom") != NULL,
          "members are notified that the room was deleted");
    CHECK(clients[0].current_room_id == -1 && clients[1].current_room_id == -1,
          "all members are removed from the deleted room");
    CHECK(count_room_items(room_id) == 0 && find_item_by_id(laptop) < 0 &&
          find_item_by_id(phone) < 0,
          "all items of the room are freed, including sold ones");
    CHECK(rooms[1].is_active && count_room_items(keep_id) == 1 &&
          find_item_by_id(camera) >= 0,
          "other rooms and their items are untouched");

    reset_output();
    leave_room(1);
    CHECK(strstr(output, "ERROR Not in a room") != NULL, "former member is no longer in a room");
    reset_output();
    list_rooms(0);
    CHECK(strstr(output, "delroom") == NULL && strstr(output, "keeproom") != NULL,
          "deleted room disappears from LIST_ROOMS");
    reset_output();
    buy_now(1, laptop);
    CHECK(strstr(output, "ERROR Item not found") != NULL, "items of a deleted room cannot be used");

    reset_output();
    send_history(1);
    CHECK(strstr(output, "Laptop") != NULL && strstr(output, "ROLE BUYER") != NULL,
          "history of a sold item survives room deletion");
    unlink(HISTORY_DB);

    memset(rooms, 0, sizeof(rooms));
    memset(items, 0, sizeof(items));
    next_room_id = 1;
    next_item_id = 1;
    int previous_ids[MAX_ROOMS_PER_USER];
    for (int i = 0; i < MAX_ROOMS_PER_USER; i++) {
        char name[16];
        snprintf(name, sizeof(name), "limit%d", i);
        create_room(0, name);
        previous_ids[i] = rooms[i].room_id;
    }
    reset_output();
    create_room(0, "limitx");
    CHECK(strstr(output, "Room creation limit reached") != NULL,
          "owner cannot exceed the room limit");
    reset_output();
    delete_room(0, previous_ids[0]);
    create_room(0, "limitx");
    CHECK(strstr(output, "OK ROOM_CREATED") != NULL && count_owned_rooms(0) == MAX_ROOMS_PER_USER,
          "deleting a room frees a slot under the room limit");
    CHECK(rooms[0].room_id > previous_ids[MAX_ROOMS_PER_USER - 1],
          "room IDs are never reused");

    delete_room(0, rooms[find_room_by_name("limit1")].room_id);
    reset_output();
    create_room(0, "limit1");
    CHECK(strstr(output, "OK ROOM_CREATED") != NULL && find_room_by_name("limit1") >= 0,
          "the name of a deleted room can be used again");
    int full_room = rooms[find_room_by_name("limitx")].room_id;
    for (int i = 0; i < MAX_ITEMS_PER_ROOM; i++) {
        char name[16];
        snprintf(name, sizeof(name), "Item%d", i);
        add_item(0, full_room, name, 1000, 5000);
    }
    reset_output();
    add_item(0, full_room, "Extra", 1000, 5000);
    CHECK(count_room_items(full_room) == MAX_ITEMS_PER_ROOM && count_active_items() == MAX_ITEMS_PER_ROOM &&
          strstr(output, "Item limit reached") != NULL,
          "room is full at 20 items");
    delete_room(0, full_room);
    CHECK(count_active_items() == 0, "deleting a full room frees every item slot");

    setup();
    clients[2].socket_fd = 102;
    create_room(0, "promptroom");
    room_id = rooms[0].room_id;
    join_room(1, room_id);
    reset_output();
    run_command(0, "DELETE_ROOM");
    CHECK(strstr(output, "Room ID:") != NULL && clients[0].input_state == DELETE_ROOM_ID,
          "bare DELETE_ROOM prompts for the room ID");
    reset_output();
    run_command(0, "abc");
    CHECK(strstr(output, "ERROR Invalid room ID") != NULL && strstr(output, "Room ID:") != NULL &&
          clients[0].input_state == DELETE_ROOM_ID,
          "DELETE_ROOM prompt rejects a non-numeric ID and asks again");
    reset_output();
    run_number(0, 999);
    CHECK(strstr(output, "ERROR Room not found") != NULL && strstr(output, "Room ID:") != NULL &&
          clients[0].input_state == DELETE_ROOM_ID,
          "DELETE_ROOM prompt rejects an unknown ID and asks again");
    reset_output();
    run_number(0, room_id);
    CHECK(strstr(output, "OK ROOM_DELETED") != NULL && !rooms[0].is_active &&
          clients[0].input_state == INPUT_COMMAND && clients[1].current_room_id == -1,
          "DELETE_ROOM prompt deletes the room and returns to command mode");

    create_room(0, "oneline");
    room_id = rooms[0].room_id;
    reset_output();
    run_command(1, "DELETE_ROOM");
    run_number(1, room_id);
    CHECK(strstr(output, "ERROR Not room owner") != NULL && rooms[0].is_active &&
          clients[1].input_state == INPUT_COMMAND,
          "non-owner via the prompt is rejected and the prompt ends");
    reset_output();
    run_command(2, "DELETE_ROOM");
    CHECK(strstr(output, "ERROR Not logged in") != NULL && clients[2].input_state == INPUT_COMMAND,
          "guest is not prompted for DELETE_ROOM");
    reset_output();
    run_command(0, "DELETE_ROOM x");
    CHECK(strstr(output, "ERROR Invalid room ID") != NULL && rooms[0].is_active,
          "one-line DELETE_ROOM rejects a non-numeric ID");
    reset_output();
    run_command(0, "DELETE_ROOM 1 2");
    CHECK(strstr(output, "ERROR Invalid command or arguments") != NULL && rooms[0].is_active,
          "DELETE_ROOM with too many arguments is rejected");
    char line[32];
    snprintf(line, sizeof(line), "DELETE_ROOM %d", room_id);
    reset_output();
    run_command(0, line);
    CHECK(strstr(output, "OK ROOM_DELETED") != NULL && !rooms[0].is_active,
          "one-line DELETE_ROOM deletes the room");
    reset_output();
    run_command(0, "HELP");
    CHECK(strstr(output, "DELETE_ROOM") != NULL, "HELP lists DELETE_ROOM");
}

int main(void) {
    test_user_persistence();
    test_room_and_auction();
    test_buy_now_rules();
    test_interactive_prompts();
    test_history();
    test_login_lockout();
    test_delete_room();
    printf("\nAssertions: %d, Failures: %d\n", assertions, failures);
    return failures == 0 ? 0 : 1;
}
