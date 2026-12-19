#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <ctype.h>
#include "common.h"
#include "client_handler.h"
#include "user.h"
#include "room.h"
#include "item.h"
#include "history.h"
#include "logger.h"

static int split_tokens(char *command, char *tokens[], int max_tokens) {
    int count = 0;
    char *p = command;

    while (*p != '\0') {
        while (*p != '\0' && isspace((unsigned char)*p)) {
            p++;
        }

        if (*p == '\0') {
            break;
        }

        if (count >= max_tokens) {
            return max_tokens + 1;
        }

        tokens[count++] = p;
        // Phan con lai sau hai muc gia la mo ta, giu nguyen khoang trang.
        if (count == 5 && strcmp(tokens[0], "ADD_ITEM") == 0) return count;

        while (*p != '\0' && !isspace((unsigned char)*p)) {
            p++;
        }

        if (*p != '\0') {
            *p = '\0';
            p++;
        }
    }

    return count;
}

/* Username va password khong chua khoang trang, giong giao thuc lenh cu. */
static int valid_auth_input(const char *text, size_t limit) {
    size_t length = strlen(text);
    if (length == 0 || length >= limit) {
        return 0;
    }
    for (size_t i = 0; i < length; i++) {
        if (isspace((unsigned char)text[i])) {
            return 0;
        }
    }
    return 1;
}

/* Moi client co buoc nhap rieng; khong cho mot client chan cac client khac. */
static void handle_auth_input(int client_index, const char *input) {
    Client *client = &clients[client_index];
    int socket_fd = client->socket_fd;
    InputState state = client->input_state;
    int registering = state == REGISTER_USERNAME || state == REGISTER_PASSWORD;

    if (state == CHANGE_PASSWORD_CURRENT) {
        if (!valid_auth_input(input, PASSWORD_SIZE)) {
            send_message(socket_fd, "ERROR Invalid password format\n");
            send_message(socket_fd, "Current password:\n");
            return;
        }
        if (!verify_current_password(client_index, input)) {
            client->input_state = INPUT_COMMAND;
            send_message(socket_fd, "ERROR Current password is incorrect\n");
            return;
        }
        client->input_state = CHANGE_PASSWORD_NEW;
        send_message(socket_fd, "New password:\n");
        return;
    }
    if (state == CHANGE_PASSWORD_NEW) {
        if (!valid_auth_input(input, PASSWORD_SIZE)) {
            send_message(socket_fd, "ERROR Password must be 1-63 characters without whitespace\n");
            send_message(socket_fd, "New password:\n");
            return;
        }
        client->input_state = INPUT_COMMAND;
        set_new_password(client_index, input);
        return;
    }

    if (state == REGISTER_USERNAME || state == LOGIN_USERNAME) {
        if (!valid_auth_input(input, USERNAME_SIZE)) {
            send_message(socket_fd, "ERROR Username must be 1-31 characters without whitespace\n");
            send_message(socket_fd, registering ? "New username:\n" : "Username:\n");
            return;
        }
        if (registering && find_user(input) >= 0) {
            send_message(socket_fd, "ERROR Username already exists\n");
            send_message(socket_fd, "New username:\n");
            return;
        }
        snprintf(client->pending_username, sizeof(client->pending_username), "%s", input);
        client->input_state = registering ? REGISTER_PASSWORD : LOGIN_PASSWORD;
        send_message(socket_fd, registering ? "New password:\n" : "Password:\n");
        return;
    }

    if (!valid_auth_input(input, PASSWORD_SIZE)) {
        send_message(socket_fd, "ERROR Password must be 1-63 characters without whitespace\n");
        send_message(socket_fd, registering ? "New password:\n" : "Password:\n");
        return;
    }

    /* Client khac co the vua dang ky ten nay trong luc cho nhap password. */
    if (registering && find_user(client->pending_username) >= 0) {
        client->pending_username[0] = '\0';
        client->input_state = REGISTER_USERNAME;
        send_message(socket_fd, "ERROR Username already exists\n");
        send_message(socket_fd, "New username:\n");
        return;
    }

    client->input_state = INPUT_COMMAND;
    if (registering) {
        register_user(client_index, client->pending_username, input);
    }
    else {
        login_user(client_index, client->pending_username, input);
    }
    memset(client->pending_username, 0, sizeof(client->pending_username));
}

/* ID phong phai la so nguyen duong trong pham vi int. */
static int parse_room_id(const char *input) {
    char *end = NULL;
    errno = 0;
    long room_id = strtol(input, &end, 10);
    if (errno != 0 || input[0] == '\0' || *end != '\0' ||
        room_id <= 0 || room_id > 2147483647L) {
        return -1;
    }
    return (int)room_id;
}

static long long parse_price(const char *input) {
    size_t length = strlen(input);

    if (length == 0 || length > 13) {
        return -1;
    }
    for (size_t i = 0; i < length; i++) {
        if (!isdigit((unsigned char)input[i])) {
            return -1;
        }
    }

    long long price = strtoll(input, NULL, 10);
    if (price <= 0 || price > MAX_PRICE) {
        return -1;
    }
    return price;
}

static int require_login(int client_index) {
    if (clients[client_index].user_index < 0) {
        send_message(clients[client_index].socket_fd, "ERROR Not logged in\n");
        return 0;
    }
    return 1;
}

static int require_joined_room(int client_index) {
    if (!require_login(client_index)) {
        return 0;
    }
    Client *client = &clients[client_index];
    if (client->current_room_id < 0) {
        send_message(client->socket_fd, "ERROR Not in a room. Please use JOIN_ROOM first.\n");
        return 0;
    }
    return 1;
}

static int parse_item_id(const char *input) {
    return parse_room_id(input);
}

/* Giu buoc nhap hien tai neu ten phong hoac ID chua hop le. */
static void handle_room_input(int client_index, const char *input) {
    Client *client = &clients[client_index];
    int socket_fd = client->socket_fd;

    if (client->input_state == CREATE_ROOM_NAME) {
        if (!valid_auth_input(input, ROOM_NAME_SIZE)) {
            send_message(socket_fd, "ERROR Room name must be 1-49 characters without whitespace\n");
            send_message(socket_fd, "Room name:\n");
            return;
        }
        if (find_room_by_name(input) >= 0) {
            send_message(socket_fd, "ERROR Room already exists\n");
            send_message(socket_fd, "Room name:\n");
            return;
        }
        client->input_state = INPUT_COMMAND;
        create_room(client_index, input);
    }
    else {
        int deleting = client->input_state == DELETE_ROOM_ID;
        int room_id = parse_room_id(input);
        if (room_id < 0) {
            send_message(socket_fd, "ERROR Invalid room ID\n");
            send_message(socket_fd, "Room ID:\n");
            return;
        }
        if (find_room_by_id(room_id) < 0) {
            send_message(socket_fd, "ERROR Room not found\n");
            send_message(socket_fd, "Room ID:\n");
            return;
        }
        client->input_state = INPUT_COMMAND;
        if (deleting) {
            delete_room(client_index, room_id);
        }
        else {
            join_room(client_index, room_id);
        }
    }
}

static void handle_item_input(int client_index, const char *input) {
    Client *client = &clients[client_index];
    int socket_fd = client->socket_fd;

    if (client->user_index < 0) {
        client->input_state = INPUT_COMMAND;
        send_message(socket_fd, "ERROR Not logged in\n");
        return;
    }

    if (client->input_state == ADD_ITEM_NAME) {
        if (!valid_auth_input(input, ITEM_NAME_SIZE)) {
            send_message(socket_fd, "ERROR Item name must be 1-49 characters without whitespace\n");
            send_message(socket_fd, "Item name:\n");
            return;
        }
        snprintf(client->pending_item_name, sizeof(client->pending_item_name),
                 "%s", input);
        client->input_state = ADD_ITEM_START_PRICE;
        send_message(socket_fd, "Start price:\n");
    }
    else if (client->input_state == ADD_ITEM_START_PRICE) {
        long long start_price = parse_price(input);
        if (start_price < 0) {
            send_message(socket_fd, "ERROR Invalid price\n");
            send_message(socket_fd, "Start price:\n");
            return;
        }
        client->pending_start_price = start_price;
        client->input_state = ADD_ITEM_BUY_NOW_PRICE;
        send_message(socket_fd, "Buy now price:\n");
    }
    else if (client->input_state == ADD_ITEM_BUY_NOW_PRICE) {
        long long buy_now_price = parse_price(input);
        if (buy_now_price < 0) {
            send_message(socket_fd, "ERROR Invalid price\n");
            send_message(socket_fd, "Buy now price:\n");
            return;
        }
        if (buy_now_price <= client->pending_start_price) {
            send_message(socket_fd,
                         "ERROR Buy-now price must be greater than start price\n");
            send_message(socket_fd, "Buy now price:\n");
            return;
        }
        client->pending_buy_now_price = buy_now_price;
        client->input_state = ADD_ITEM_DETAIL;
        send_message(socket_fd, "Item detail:\n");
    }
    else {
        if (strlen(input) >= ITEM_DETAIL_SIZE) {
            send_message(socket_fd, "ERROR Item detail too long (maximum 255 bytes)\n");
            send_message(socket_fd, "Item detail:\n");
            return;
        }
        client->input_state = INPUT_COMMAND;
        add_item(client_index, client->current_room_id,
                 client->pending_item_name, client->pending_start_price,
                 client->pending_buy_now_price, input);
        memset(client->pending_item_name, 0, sizeof(client->pending_item_name));
        client->pending_start_price = 0;
    }
}

static void handle_item_id_input(int client_index, const char *input) {
    Client *client = &clients[client_index];
    int socket_fd = client->socket_fd;
    InputState state = client->input_state;

    if (client->user_index < 0) {
        client->input_state = INPUT_COMMAND;
        client->pending_item_id = 0;
        send_message(socket_fd, "ERROR Not logged in\n");
        return;
    }

    if (state == BID_PRICE) {
        long long price = parse_price(input);
        if (price < 0) {
            send_message(socket_fd, "ERROR Invalid price\n");
            send_message(socket_fd, "Price:\n");
            return;
        }
        int item_id = client->pending_item_id;
        client->input_state = INPUT_COMMAND;
        client->pending_item_id = 0;
        place_bid(client_index, item_id, price);
        return;
    }

    int item_id = parse_item_id(input);
    if (item_id < 0) {
        send_message(socket_fd, "ERROR Invalid item ID\n");
        send_message(socket_fd, "Item ID:\n");
        return;
    }
    if (find_item_by_id(item_id) < 0) {
        send_message(socket_fd, "ERROR Item not found\n");
        send_message(socket_fd, "Item ID:\n");
        return;
    }

    if (state == BID_ITEM_ID) {
        client->pending_item_id = item_id;
        client->input_state = BID_PRICE;
        send_message(socket_fd, "Price:\n");
        return;
    }

    client->input_state = INPUT_COMMAND;
    if (state == MORE_INF_ITEM_ID) {
        send_item_detail(client_index, item_id);
    }
    else if (state == REMOVE_ITEM_ID) {
        remove_item(client_index, item_id);
    }
    else {
        buy_now(client_index, item_id);
    }
}

static void handle_auction_selection(int client_index, char *tokens[], int count) {
    int socket_fd = clients[client_index].socket_fd;
    if (count == 0 || count > MAX_ITEMS_PER_ROOM) {
        send_message(socket_fd, "ERROR Invalid auction item list\n");
        return;
    }
    if (strcmp(tokens[0], "f") == 0 || strcmp(tokens[0], "F") == 0) {
        if (count != 1) {
            send_message(socket_fd, "ERROR Invalid command or arguments\n");
            return;
        }
        start_auction(client_index, NULL, 0);
        return;
    }

    int item_ids[MAX_ITEMS_PER_ROOM];
    for (int i = 0; i < count; i++) {
        item_ids[i] = parse_item_id(tokens[i]);
        if (item_ids[i] < 0) {
            send_message(socket_fd, "ERROR Invalid item ID\n");
            return;
        }
    }
    start_auction(client_index, item_ids, count);
}

// Xu ly cau tra loi dang cho truoc khi phan tich lenh moi.
void handle_command(int client_index, char *command) {
    int socket_fd = clients[client_index].socket_fd;
    char *tokens[MAX_ITEMS_PER_ROOM + 1];
    char response[RESPONSE_SIZE];

    command[strcspn(command, "\r\n")] = '\0';

    if (clients[client_index].input_state == START_AUCTION_ITEMS) {
        clients[client_index].input_state = INPUT_COMMAND;
        int count = split_tokens(command, tokens, MAX_ITEMS_PER_ROOM);
        handle_auction_selection(client_index, tokens, count);
        return;
    }
    if (clients[client_index].input_state == STOP_AUCTION_CONFIRM) {
        int count = split_tokens(command, tokens, 5);
        confirm_stop_auction(client_index, count == 1 ? tokens[0] : "");
        return;
    }
    if (clients[client_index].input_state == CREATE_ROOM_NAME ||
        clients[client_index].input_state == JOIN_ROOM_ID ||
        clients[client_index].input_state == DELETE_ROOM_ID) {
        handle_room_input(client_index, command);
        return;
    }
    if (clients[client_index].input_state == ADD_ITEM_DETAIL ||
        clients[client_index].input_state == ADD_ITEM_NAME ||
        clients[client_index].input_state == ADD_ITEM_START_PRICE ||
        clients[client_index].input_state == ADD_ITEM_BUY_NOW_PRICE) {
        handle_item_input(client_index, command);
        return;
    }
    if (clients[client_index].input_state == MORE_INF_ITEM_ID ||
        clients[client_index].input_state == REMOVE_ITEM_ID ||
        clients[client_index].input_state == BID_ITEM_ID ||
        clients[client_index].input_state == BID_PRICE ||
        clients[client_index].input_state == BUY_NOW_ITEM_ID) {
        handle_item_id_input(client_index, command);
        return;
    }
    if (clients[client_index].input_state != INPUT_COMMAND) {
        handle_auth_input(client_index, command);
        return;
    }

    int count = split_tokens(command, tokens, MAX_ITEMS_PER_ROOM + 1);

    if (count == 0) {
        send_message(socket_fd, "ERROR Empty command\n");
        return;
    }

    /* Chi ghi ten lenh, khong ghi username/password trong luong hoi dap. */
    log_event("COMMAND_RECEIVED fd=%d command=%s", socket_fd, tokens[0]);

    if ((strcmp(tokens[0], "REGISTER") == 0 ||
         strcmp(tokens[0], "LOGIN") == 0) && count == 1) {
        int registering = strcmp(tokens[0], "REGISTER") == 0;
        if (clients[client_index].user_index >= 0) {
            send_message(socket_fd, registering
                         ? "ERROR Cannot register while logged in\n"
                         : "ERROR Already logged in\n");
            return;
        }
        if (registering && user_count >= MAX_USERS) {
            send_message(socket_fd, "ERROR User database is full\n");
            return;
        }
        clients[client_index].input_state = registering ? REGISTER_USERNAME : LOGIN_USERNAME;
        send_message(socket_fd, registering ? "New username:\n" : "Username:\n");
    }
    else if (strcmp(tokens[0], "PING") == 0 && count == 1) {
        send_message(socket_fd, "OK PONG\n");
    }
    else if (strcmp(tokens[0], "HELP") == 0 && count == 1) {
        send_message(socket_fd,
            "OK Commands: HELP, PING, REGISTER, LOGIN, LOGOUT, "
            "CREATE_ROOM, LIST_ROOMS, JOIN_ROOM, LEAVE_ROOM, DELETE_ROOM, CHANGE_PASSWORD, AUCTION_STATUS, "
            "ADD_ITEM, LIST_ITEMS, MORE_INF_ITEM, REMOVE_ITEM, START_AUCTION, NEXT_ITEM, STOP_AUCTION, BID, BUY_NOW, HISTORY, QUIT\n");
    }
    else if (strcmp(tokens[0], "HISTORY") == 0 && count == 1) {
        if (!require_login(client_index)) {
            return;
        }
        send_history(client_index);
    }
    else if (strcmp(tokens[0], "REGISTER") == 0 && count == 3) {
        size_t username_length = strlen(tokens[1]);
        size_t password_length = strlen(tokens[2]);

        if (username_length == 0 || username_length >= USERNAME_SIZE ||
            password_length == 0 || password_length >= PASSWORD_SIZE) {
            send_message(socket_fd,
                         "ERROR Username or password is too long or too short\n");
            return;
        }

        register_user(client_index, tokens[1], tokens[2]);
    }
    else if (strcmp(tokens[0], "LOGIN") == 0 && count == 3) {
        size_t username_length = strlen(tokens[1]);
        size_t password_length = strlen(tokens[2]);

        if (username_length == 0 || username_length >= USERNAME_SIZE ||
            password_length == 0 || password_length >= PASSWORD_SIZE) {
            send_message(socket_fd,
                         "ERROR Username or password is too long or too short\n");
            return;
        }

        login_user(client_index, tokens[1], tokens[2]);
    }
    else if (strcmp(tokens[0], "LOGOUT") == 0 && count == 1) {
        logout_user(client_index);
    }
    else if (strcmp(tokens[0], "CHANGE_PASSWORD") == 0 && count == 1) {
        if (!require_login(client_index)) {
            return;
        }
        clients[client_index].input_state = CHANGE_PASSWORD_CURRENT;
        send_message(socket_fd, "Current password:\n");
    }
    else if ((strcmp(tokens[0], "CREATE_ROOM") == 0 ||
              strcmp(tokens[0], "JOIN_ROOM") == 0 ||
              strcmp(tokens[0], "DELETE_ROOM") == 0) && count == 1) {
        Client *client = &clients[client_index];
        int creating = strcmp(tokens[0], "CREATE_ROOM") == 0;
        int deleting = strcmp(tokens[0], "DELETE_ROOM") == 0;
        if (client->user_index < 0) {
            send_message(socket_fd, "ERROR Not logged in\n");
            return;
        }
        if (creating && count_owned_rooms(client->user_index) >= MAX_ROOMS_PER_USER) {
            send_message(socket_fd, "ERROR Room creation limit reached (maximum 10 rooms)\n");
            return;
        }
        if (!creating && !deleting && client->current_room_id >= 0) {
            send_message(socket_fd, "ERROR Already in a room\n");
            return;
        }
        if (creating) {
            client->input_state = CREATE_ROOM_NAME;
        }
        else {
            client->input_state = deleting ? DELETE_ROOM_ID : JOIN_ROOM_ID;
        }
        send_message(socket_fd, creating ? "Room name:\n" : "Room ID:\n");
    }
    else if (strcmp(tokens[0], "CREATE_ROOM") == 0 && count == 2) {
        if (strlen(tokens[1]) >= ROOM_NAME_SIZE) {
            send_message(socket_fd, "ERROR Room name is too long\n");
            return;
        }
        create_room(client_index, tokens[1]);
    }
    else if (strcmp(tokens[0], "LIST_ROOMS") == 0 && count == 1) {
        list_rooms(client_index);
    }
    else if (strcmp(tokens[0], "JOIN_ROOM") == 0 && count == 2) {
        int room_id = parse_room_id(tokens[1]);
        if (room_id < 0) {
            send_message(socket_fd, "ERROR Invalid room ID\n");
            return;
        }

        join_room(client_index, (int)room_id);
    }
    else if (strcmp(tokens[0], "DELETE_ROOM") == 0 && count == 2) {
        int room_id = parse_room_id(tokens[1]);
        if (room_id < 0) {
            send_message(socket_fd, "ERROR Invalid room ID\n");
            return;
        }
        delete_room(client_index, room_id);
    }
    else if (strcmp(tokens[0], "LEAVE_ROOM") == 0 && count == 1) {
        leave_room(client_index);
    }
    else if (strcmp(tokens[0], "ADD_ITEM") == 0 && (count == 1 || count == 4 || count == 5)) {
        if (!require_joined_room(client_index)) {
            return;
        }
        Client *client = &clients[client_index];
        int room_id = client->current_room_id;
        int room_index = find_room_by_id(room_id);
        if (room_index < 0) {
            send_message(socket_fd, "ERROR Room not found\n");
            return;
        }
        if (!is_room_owner(client->user_index, room_index)) {
            send_message(socket_fd, ADD_ITEM_OWNER_ERROR);
            return;
        }
        if (count == 1) {
            if (count_room_items(room_id) >= MAX_ITEMS_PER_ROOM) {
                send_message(socket_fd, "ERROR Item limit reached (maximum 20 items per room)\n");
                return;
            }
            client->input_state = ADD_ITEM_NAME;
            send_message(socket_fd, "Item name:\n");
            return;
        }
        if (strlen(tokens[1]) >= ITEM_NAME_SIZE) {
            send_message(socket_fd, "ERROR Item name is too long\n");
            return;
        }
        long long start_price = parse_price(tokens[2]);
        long long buy_now_price = parse_price(tokens[3]);
        if (start_price < 0 || buy_now_price < 0) {
            send_message(socket_fd, "ERROR Invalid price\n");
            return;
        }
        const char *detail = "";
        if (count == 5) {
            char *quoted = tokens[4];
            char *end = quoted + strlen(quoted);
            while (end > quoted && isspace((unsigned char)end[-1])) end--;
            if (end - quoted < 2 || quoted[0] != '"' || end[-1] != '"' ||
                memchr(quoted + 1, '"', (size_t)(end - quoted - 2)) != NULL) {
                send_message(socket_fd, "ERROR Enclose item detail in double quotes\n");
                return;
            }
            end[-1] = '\0';
            detail = quoted + 1;
        }
        add_item(client_index, room_id, tokens[1], start_price, buy_now_price, detail);
    }
    else if (strcmp(tokens[0], "LIST_ITEMS") == 0 && count == 1) {
        if (!require_joined_room(client_index)) {
            return;
        }
        list_items(client_index, clients[client_index].current_room_id);
    }
    else if (strcmp(tokens[0], "LIST_ITEMS") == 0 && count == 2) {
        if (!require_login(client_index)) {
            return;
        }
        int room_id = parse_room_id(tokens[1]);
        if (room_id < 0) {
            send_message(socket_fd, "ERROR Invalid room ID\n");
            return;
        }
        list_items(client_index, room_id);
    }
    else if (strcmp(tokens[0], "AUCTION_STATUS") == 0 && count == 1) {
        if (!require_joined_room(client_index)) {
            return;
        }
        send_auction_status(client_index, clients[client_index].current_room_id);
    }
    else if (strcmp(tokens[0], "AUCTION_STATUS") == 0 && count == 2) {
        if (!require_login(client_index)) {
            return;
        }
        int room_id = parse_room_id(tokens[1]);
        if (room_id < 0) {
            send_message(socket_fd, "ERROR Invalid room ID\n");
            return;
        }
        send_auction_status(client_index, room_id);
    }
    else if ((strcmp(tokens[0], "MORE_INF_ITEM") == 0 ||
              strcmp(tokens[0], "REMOVE_ITEM") == 0 ||
              strcmp(tokens[0], "BID") == 0 ||
              strcmp(tokens[0], "BUY_NOW") == 0) && count == 1) {
        if (!require_login(client_index)) {
            return;
        }
        if (strcmp(tokens[0], "MORE_INF_ITEM") == 0) {
            clients[client_index].input_state = MORE_INF_ITEM_ID;
        }
        else if (strcmp(tokens[0], "REMOVE_ITEM") == 0) {
            clients[client_index].input_state = REMOVE_ITEM_ID;
        }
        else if (strcmp(tokens[0], "BID") == 0) {
            clients[client_index].input_state = BID_ITEM_ID;
        }
        else {
            clients[client_index].input_state = BUY_NOW_ITEM_ID;
        }
        send_message(socket_fd, "Item ID:\n");
    }
    else if ((strcmp(tokens[0], "REMOVE_ITEM") == 0 ||
              strcmp(tokens[0], "MORE_INF_ITEM") == 0) && count == 2) {
        if (!require_login(client_index)) {
            return;
        }
        int item_id = parse_item_id(tokens[1]);
        if (item_id < 0) {
            send_message(socket_fd, "ERROR Invalid item ID\n");
            return;
        }
        if (strcmp(tokens[0], "MORE_INF_ITEM") == 0) send_item_detail(client_index, item_id);
        else remove_item(client_index, item_id);
    }
    else if (strcmp(tokens[0], "START_AUCTION") == 0) {
        if (!require_joined_room(client_index)) {
            return;
        }
        if (count == 1) {
            clients[client_index].input_state = START_AUCTION_ITEMS;
            send_message(socket_fd, "Item IDs (f for all pending items):\n");
        }
        else {
            handle_auction_selection(client_index, tokens + 1, count - 1);
        }
    }
    else if (strcmp(tokens[0], "NEXT_ITEM") == 0 && count == 1) {
        if (!require_joined_room(client_index)) {
            return;
        }
        next_item(client_index, clients[client_index].current_room_id);
    }
    else if (strcmp(tokens[0], "STOP_AUCTION") == 0 && count == 1) {
        if (!require_joined_room(client_index)) {
            return;
        }
        request_stop_auction(client_index);
    }
    else if (strcmp(tokens[0], "BID") == 0 && count == 3) {
        if (!require_login(client_index)) {
            return;
        }
        int item_id = parse_item_id(tokens[1]);
        if (item_id < 0) {
            send_message(socket_fd, "ERROR Invalid item ID\n");
            return;
        }
        long long price = parse_price(tokens[2]);
        if (price < 0) {
            send_message(socket_fd, "ERROR Invalid price\n");
            return;
        }
        place_bid(client_index, item_id, price);
    }
    else if (strcmp(tokens[0], "BUY_NOW") == 0 && count == 2) {
        if (!require_login(client_index)) {
            return;
        }
        int item_id = parse_item_id(tokens[1]);
        if (item_id < 0) {
            send_message(socket_fd, "ERROR Invalid item ID\n");
            return;
        }
        buy_now(client_index, item_id);
    }
    else if (strcmp(tokens[0], "QUIT") == 0 && count == 1) {
        send_message(socket_fd, "OK Goodbye\n");
    }
    else if (strcmp(tokens[0], "PING") == 0 ||
             strcmp(tokens[0], "HELP") == 0 ||
             strcmp(tokens[0], "REGISTER") == 0 ||
             strcmp(tokens[0], "LOGIN") == 0 ||
             strcmp(tokens[0], "LOGOUT") == 0 ||
             strcmp(tokens[0], "CREATE_ROOM") == 0 ||
             strcmp(tokens[0], "LIST_ROOMS") == 0 ||
             strcmp(tokens[0], "JOIN_ROOM") == 0 ||
             strcmp(tokens[0], "DELETE_ROOM") == 0 ||
             strcmp(tokens[0], "LEAVE_ROOM") == 0 ||
             strcmp(tokens[0], "ADD_ITEM") == 0 ||
             strcmp(tokens[0], "MORE_INF_ITEM") == 0 ||
             strcmp(tokens[0], "LIST_ITEMS") == 0 ||
             strcmp(tokens[0], "REMOVE_ITEM") == 0 ||
             strcmp(tokens[0], "NEXT_ITEM") == 0 ||
             strcmp(tokens[0], "STOP_AUCTION") == 0 ||
             strcmp(tokens[0], "BID") == 0 ||
             strcmp(tokens[0], "BUY_NOW") == 0 ||
             strcmp(tokens[0], "HISTORY") == 0 ||
             strcmp(tokens[0], "QUIT") == 0) {
        send_message(socket_fd, "ERROR Invalid command or arguments\n");
    }
    else {
        log_event("UNKNOWN_COMMAND fd=%d command=%s", socket_fd, tokens[0]);
        snprintf(response, sizeof(response),
                 "ERROR Unknown command: %s\n", tokens[0]);
        send_message(socket_fd, response);
    }
}
