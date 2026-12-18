#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "common.h"
#include "item.h"
#include "room.h"
#include "history.h"
#include "logger.h"

#ifndef BID_IDLE_MS
#define BID_IDLE_MS 180000LL
#endif
#ifndef BID_CALL_INTERVAL_MS
#define BID_CALL_INTERVAL_MS 60000LL
#endif
#ifndef AUCTION_STOP_MS
#define AUCTION_STOP_MS 300000LL
#endif

#define STOP_AUCTION_PROMPT "Stop auction? (y/n):\n"

static long long monotonic_ms(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0) {
        return -1;
    }
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

int find_item_by_id(int item_id) {
    for (int i = 0; i < MAX_ITEMS; i++) {
        if (items[i].is_active && items[i].item_id == item_id) {
            return i;
        }
    }

    return -1;
}

const char *item_status_name(ItemStatus status) {
    if (status == ITEM_AUCTIONING) {
        return "AUCTIONING";
    }
    if (status == ITEM_ENDED) {
        return "ENDED";
    }
    return "PENDING";
}

int count_room_items(int room_id) {
    int count = 0;

    for (int i = 0; i < MAX_ITEMS; i++) {
        if (items[i].is_active && items[i].room_id == room_id) {
            count++;
        }
    }

    return count;
}

static int find_next_item(int room_id, int after_id) {
    int best = -1;

    for (int i = 0; i < MAX_ITEMS; i++) {
        if (!items[i].is_active || items[i].room_id != room_id ||
            items[i].item_id <= after_id) {
            continue;
        }
        if (best < 0 || items[i].item_id < items[best].item_id) {
            best = i;
        }
    }

    return best;
}

static int take_next_auction_item(AuctionRoom *room) {
    while (room->next_auction_item < room->auction_item_count) {
        int item_id = room->auction_item_ids[room->next_auction_item++];
        int index = find_item_by_id(item_id);
        if (index >= 0 && items[index].status == ITEM_PENDING) {
            return index;
        }
    }
    return -1;
}

static void describe_item(const AuctionItem *item, char *output, size_t size) {
    snprintf(output, size, "%d %s START %lld BUYNOW %lld",
             item->item_id, item->name, item->start_price,
             item->buy_now_price);
}

static void begin_item(int room_index, int item_index) {
    long long now = monotonic_ms();
    items[item_index].deadline_ms = now < 0 ? 0 : now + AUCTION_STOP_MS;
    items[item_index].status = ITEM_AUCTIONING;
    rooms[room_index].current_item_id = items[item_index].item_id;

    log_event("AUCTION_ITEM_STARTED room_id=%d item_id=%d name=%s",
              rooms[room_index].room_id, items[item_index].item_id,
              items[item_index].name);
}

void add_item(int client_index,
              int room_id,
              const char *name,
              long long start_price,
              long long buy_now_price) {
    Client *client = &clients[client_index];

    if (client->user_index < 0) {
        send_message(client->socket_fd, "ERROR Not logged in\n");
        return;
    }

    int room_index = find_room_by_id(room_id);
    if (room_index < 0) {
        send_message(client->socket_fd, "ERROR Room not found\n");
        return;
    }

    if (!is_room_owner(client->user_index, room_index)) {
        send_message(client->socket_fd, ADD_ITEM_OWNER_ERROR);
        return;
    }

    if (start_price <= 0 || start_price > MAX_PRICE ||
        buy_now_price <= 0 || buy_now_price > MAX_PRICE) {
        send_message(client->socket_fd, "ERROR Invalid price\n");
        return;
    }

    if (buy_now_price <= start_price) {
        send_message(client->socket_fd,
                     "ERROR Buy-now price must be greater than start price\n");
        return;
    }

    if (count_room_items(room_id) >= MAX_ITEMS_PER_ROOM) {
        send_message(client->socket_fd,
                     "ERROR Item limit reached (maximum 20 items per room)\n");
        return;
    }

    int slot = -1;
    for (int i = 0; i < MAX_ITEMS; i++) {
        if (!items[i].is_active) {
            slot = i;
            break;
        }
    }

    if (slot < 0) {
        send_message(client->socket_fd, "ERROR Item database is full\n");
        return;
    }

    AuctionItem *item = &items[slot];
    item->item_id = next_item_id++;
    item->room_id = room_id;
    snprintf(item->name, sizeof(item->name), "%s", name);
    item->start_price = start_price;
    item->buy_now_price = buy_now_price;
    item->current_price = start_price;
    item->highest_bidder = -1;
    item->deadline_ms = 0;
    item->calls_sent = 0;
    item->status = ITEM_PENDING;
    item->is_active = 1;

    log_event("ITEM_ADDED id=%d room_id=%d name=%s owner=%s start=%lld buy_now=%lld",
              item->item_id, room_id, item->name,
              users[client->user_index].username,
              item->start_price, item->buy_now_price);

    char response[128];
    snprintf(response, sizeof(response), "OK ITEM_ADDED ID: %d\n",
             item->item_id);
    send_message(client->socket_fd, response);
}

void list_items(int client_index, int room_id) {
    Client *client = &clients[client_index];

    if (client->user_index < 0) {
        send_message(client->socket_fd, "ERROR Not logged in\n");
        return;
    }

    if (find_room_by_id(room_id) < 0) {
        send_message(client->socket_fd, "ERROR Room not found\n");
        return;
    }

    int item_count = 0;
    int last_id = 0;
    int index;

    send_message(client->socket_fd, "OK ITEM_LIST\n");

    while ((index = find_next_item(room_id, last_id)) >= 0) {
        char response[256];
        snprintf(response, sizeof(response),
                 "ITEM %d %s START %lld CURRENT %lld LEADER %s BUYNOW %lld STATUS %s\n",
                 items[index].item_id,
                 items[index].name,
                 items[index].start_price,
                 items[index].current_price,
                 (items[index].highest_bidder >= 0 &&
                  items[index].highest_bidder < user_count)
                     ? users[items[index].highest_bidder].username : "NONE",
                 items[index].buy_now_price,
                 item_status_name(items[index].status));
        if (send_message(client->socket_fd, response) < 0) {
            return;
        }
        last_id = items[index].item_id;
        item_count++;
    }

    if (item_count == 0) {
        send_message(client->socket_fd, "NO_ITEMS\n");
    }

    send_message(client->socket_fd, "END_ITEM_LIST\n");
}

void send_auction_status(int client_index, int room_id) {
    Client *client = &clients[client_index];
    int room_index = find_room_by_id(room_id);
    if (room_index < 0) {
        send_message(client->socket_fd, "ERROR Room not found\n");
        return;
    }

    int item_id = rooms[room_index].current_item_id;
    int item_index = item_id == 0 ? -1 : find_item_by_id(item_id);
    if (item_index < 0) {
        send_message(client->socket_fd,
                     "AUCTION_STATUS NO_ACTIVE_ITEM\n");
        return;
    }

    AuctionItem *item = &items[item_index];
    const char *leader = (item->highest_bidder >= 0 &&
                          item->highest_bidder < user_count)
                             ? users[item->highest_bidder].username : "NONE";
    long long now = monotonic_ms();
    long long remaining = item->deadline_ms > 0 && now >= 0 &&
                          item->deadline_ms > now
                              ? (item->deadline_ms - now + 999) / 1000 : 0;
    char response[320];
    snprintf(response, sizeof(response),
             "AUCTION_STATUS ITEM %d %s STATUS %s CURRENT %lld LEADER %s CALLS %d REMAINING_SECONDS %lld\n",
             item->item_id, item->name, item_status_name(item->status),
             item->current_price, leader, item->calls_sent, remaining);
    send_message(client->socket_fd, response);
}

int remove_room_items(int room_id) {
    int removed = 0;
    for (int i = 0; i < MAX_ITEMS; i++) {
        if (items[i].is_active && items[i].room_id == room_id) {
            memset(&items[i], 0, sizeof(items[i]));
            removed++;
        }
    }
    return removed;
}

void remove_item(int client_index, int item_id) {
    Client *client = &clients[client_index];

    if (client->user_index < 0) {
        send_message(client->socket_fd, "ERROR Not logged in\n");
        return;
    }

    int item_index = find_item_by_id(item_id);
    if (item_index < 0) {
        send_message(client->socket_fd, "ERROR Item not found\n");
        return;
    }

    int room_index = find_room_by_id(items[item_index].room_id);
    if (room_index < 0) {
        send_message(client->socket_fd, "ERROR Room not found\n");
        return;
    }

    if (!is_room_owner(client->user_index, room_index)) {
        send_message(client->socket_fd, "ERROR Not room owner\n");
        return;
    }

    if (items[item_index].status != ITEM_PENDING) {
        send_message(client->socket_fd,
                     "ERROR Item already put up for auction\n");
        return;
    }

    log_event("ITEM_REMOVED id=%d room_id=%d name=%s owner=%s",
              items[item_index].item_id, items[item_index].room_id,
              items[item_index].name, users[client->user_index].username);

    memset(&items[item_index], 0, sizeof(items[item_index]));

    char response[128];
    snprintf(response, sizeof(response), "OK ITEM_REMOVED ID: %d\n", item_id);
    send_message(client->socket_fd, response);
}

// Kiem tra ca danh sach truoc khi mo dau gia mon dau tien.
void start_auction(int client_index, int room_id, const int *item_ids, int count) {
    Client *client = &clients[client_index];

    if (client->user_index < 0) {
        send_message(client->socket_fd, "ERROR Not logged in\n");
        return;
    }

    if (count > 0) {
        int first = find_item_by_id(item_ids[0]);
        if (first < 0) {
            send_message(client->socket_fd, "ERROR Item not found\n");
            return;
        }
        room_id = items[first].room_id;
    }
    else if (room_id == 0) {
        int joined_room = find_room_by_id(client->current_room_id);
        if (joined_room >= 0 && is_room_owner(client->user_index, joined_room)) {
            room_id = rooms[joined_room].room_id;
        }
        else {
            for (int i = 0; i < MAX_ROOMS; i++) {
                if (rooms[i].is_active && is_room_owner(client->user_index, i)) {
                    if (room_id != 0) {
                        send_message(client->socket_fd,
                                     "ERROR Specify room ID: START_AUCTION f <room_id>\n");
                        return;
                    }
                    room_id = rooms[i].room_id;
                }
            }
            if (room_id == 0) {
                send_message(client->socket_fd, "ERROR No owned rooms\n");
                return;
            }
        }
    }

    int room_index = find_room_by_id(room_id);
    if (room_index < 0) {
        send_message(client->socket_fd, "ERROR Room not found\n");
        return;
    }

    if (!is_room_owner(client->user_index, room_index)) {
        send_message(client->socket_fd, "ERROR Not room owner\n");
        return;
    }

    if (rooms[room_index].current_item_id != 0) {
        send_message(client->socket_fd, "ERROR Auction already running\n");
        return;
    }

    int selected_ids[MAX_ITEMS_PER_ROOM];
    int selected_count = 0;
    if (count == 0) {
        int last_id = 0;
        int index;
        while ((index = find_next_item(room_id, last_id)) >= 0) {
            last_id = items[index].item_id;
            if (items[index].status == ITEM_PENDING) {
                selected_ids[selected_count++] = last_id;
            }
        }
        if (selected_count == 0) {
            send_message(client->socket_fd, "ERROR No pending items\n");
            return;
        }
    }
    else {
        for (int i = 0; i < count; i++) {
            int index = find_item_by_id(item_ids[i]);
            if (index < 0) {
                send_message(client->socket_fd, "ERROR Item not found\n");
                return;
            }
            if (items[index].room_id != room_id) {
                send_message(client->socket_fd, "ERROR Items must belong to the same room\n");
                return;
            }
            if (items[index].status != ITEM_PENDING) {
                send_message(client->socket_fd, "ERROR Item is not pending\n");
                return;
            }
            for (int j = 0; j < selected_count; j++) {
                if (selected_ids[j] == item_ids[i]) {
                    send_message(client->socket_fd, "ERROR Duplicate item ID\n");
                    return;
                }
            }
            selected_ids[selected_count++] = item_ids[i];
        }
    }

    AuctionRoom *room = &rooms[room_index];
    memcpy(room->auction_item_ids, selected_ids, (size_t)selected_count * sizeof(selected_ids[0]));
    room->auction_item_count = selected_count;
    room->next_auction_item = 0;
    int item_index = take_next_auction_item(room);
    begin_item(room_index, item_index);

    char info[192];
    char message[256];
    describe_item(&items[item_index], info, sizeof(info));

    snprintf(message, sizeof(message), "OK AUCTION_STARTED %s\n", info);
    send_message(client->socket_fd, message);

    snprintf(message, sizeof(message), "EVENT ITEM_STARTED %s\n", info);
    broadcast_to_room(room_id, message, client_index);
}

static void record_result(const AuctionItem *item, const char *result,
                          const char *winner, long long price) {
    int room_index = find_room_by_id(item->room_id);
    if (room_index < 0) {
        log_event("HISTORY_SKIPPED room_id=%d item_id=%d result=%s",
                  item->room_id, item->item_id, result);
        return;
    }
    if (history_record(rooms[room_index].owner, item->room_id, item->item_id,
                       item->name, result, winner, price) < 0) {
        log_event("HISTORY_WRITE_FAILED room_id=%d item_id=%d result=%s",
                  item->room_id, item->item_id, result);
    }
}

// Chuyen sang mon tiep theo trong danh sach chu phong da chon.
void next_item(int client_index, int room_id) {
    Client *client = &clients[client_index];

    if (client->user_index < 0) {
        send_message(client->socket_fd, "ERROR Not logged in\n");
        return;
    }

    int room_index = find_room_by_id(room_id);
    if (room_index < 0) {
        send_message(client->socket_fd, "ERROR Room not found\n");
        return;
    }

    if (!is_room_owner(client->user_index, room_index)) {
        send_message(client->socket_fd, "ERROR Not room owner\n");
        return;
    }

    int current_index = -1;
    if (rooms[room_index].current_item_id != 0) {
        current_index = find_item_by_id(rooms[room_index].current_item_id);
    }

    if (current_index < 0) {
        rooms[room_index].current_item_id = 0;
        rooms[room_index].auction_item_count = 0;
        send_message(client->socket_fd, "ERROR No item is being auctioned\n");
        return;
    }

    AuctionItem *current = &items[current_index];
    if (current->status == ITEM_AUCTIONING && current->highest_bidder >= 0) {
        send_message(client->socket_fd, "ERROR Cannot skip item with bids\n");
        return;
    }

    char message[256];
    current->deadline_ms = 0;
    rooms[room_index].current_item_id = 0;
    snprintf(message, sizeof(message), "OK ITEM_ENDED %d %s\n",
             current->item_id, current->name);
    send_message(client->socket_fd, message);

    /* Vat pham da ban da duoc cong bo, khong phat lai ket qua. */
    if (current->status != ITEM_ENDED) {
        current->status = ITEM_ENDED;
        log_event("AUCTION_ITEM_ENDED room_id=%d item_id=%d name=%s result=NO_SALE",
                  room_id, current->item_id, current->name);
        record_result(current, "NO_SALE", NULL, 0);
        snprintf(message, sizeof(message), "EVENT ITEM_ENDED %d %s NO_SALE\n",
                 current->item_id, current->name);
        broadcast_to_room(room_id, message, client_index);
    }

    int next_index = take_next_auction_item(&rooms[room_index]);
    if (next_index < 0) {
        rooms[room_index].auction_item_count = 0;
        log_event("AUCTION_FINISHED room_id=%d", room_id);
        send_message(client->socket_fd, "OK AUCTION_FINISHED\n");
        broadcast_to_room(room_id, "EVENT AUCTION_FINISHED\n", client_index);
        return;
    }

    begin_item(room_index, next_index);

    char info[192];
    describe_item(&items[next_index], info, sizeof(info));

    snprintf(message, sizeof(message), "OK ITEM_STARTED %s\n", info);
    send_message(client->socket_fd, message);

    snprintf(message, sizeof(message), "EVENT ITEM_STARTED %s\n", info);
    broadcast_to_room(room_id, message, client_index);
}

/* Dua vat pham chua ban ve hang cho de co the mo lai. */
static void stop_auction(int room_index, AuctionItem *item, int requester,
                         const char *reason) {
    AuctionRoom *room = &rooms[room_index];
    if (item->status == ITEM_AUCTIONING) {
        item->status = ITEM_PENDING;
        item->highest_bidder = -1;
        item->current_price = item->start_price;
        log_event("AUCTION_ITEM_REQUEUED room_id=%d item_id=%d name=%s reason=%s",
                  room->room_id, item->item_id, item->name, reason);
    }
    item->deadline_ms = 0;
    item->calls_sent = 0;
    room->current_item_id = 0;
    room->auction_item_count = 0;
    log_event("AUCTION_STOPPED room_id=%d item_id=%d reason=%s",
              room->room_id, item->item_id, reason);

    char message[128];
    if (requester >= 0) {
        snprintf(message, sizeof(message), "OK AUCTION_STOPPED %d\n", room->room_id);
        send_message(clients[requester].socket_fd, message);
    }
    snprintf(message, sizeof(message), "EVENT AUCTION_STOPPED %d REASON %s\n",
             room->room_id, reason);
    broadcast_to_room(room->room_id, message, requester);

    /* Chu phong co the dieu hanh phien ma khong tham gia phong. */
    if (requester < 0) {
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (clients[i].socket_fd >= 0 && clients[i].user_index >= 0 &&
                clients[i].current_room_id != room->room_id &&
                is_room_owner(clients[i].user_index, room_index)) {
                send_message(clients[i].socket_fd, message);
                break;
            }
        }
    }
}

void request_stop_auction(int client_index, int room_id) {
    Client *client = &clients[client_index];
    int room_index = -1;
    if (room_id == 0) {
        for (int i = 0; i < MAX_ROOMS; i++) {
            if (rooms[i].is_active && rooms[i].current_item_id != 0 &&
                is_room_owner(client->user_index, i)) {
                if (room_index >= 0) {
                    send_message(client->socket_fd, "ERROR Specify room ID: STOP_AUCTION <room_id>\n");
                    return;
                }
                room_index = i;
            }
        }
    }
    else {
        room_index = find_room_by_id(room_id);
        if (room_index < 0) {
            send_message(client->socket_fd, "ERROR Room not found\n");
            return;
        }
        if (!is_room_owner(client->user_index, room_index)) {
            send_message(client->socket_fd, "ERROR Not room owner\n");
            return;
        }
    }
    if (room_index < 0 || rooms[room_index].current_item_id == 0) {
        send_message(client->socket_fd, "ERROR No auction is running\n");
        return;
    }

    client->pending_stop_item_id = rooms[room_index].current_item_id;
    client->input_state = STOP_AUCTION_CONFIRM;
    send_message(client->socket_fd, STOP_AUCTION_PROMPT);
}

void confirm_stop_auction(int client_index, const char *answer) {
    Client *client = &clients[client_index];
    int yes = strcmp(answer, "y") == 0 || strcmp(answer, "Y") == 0;
    int no = strcmp(answer, "n") == 0 || strcmp(answer, "N") == 0;
    if (!yes && !no) {
        send_message(client->socket_fd, "ERROR Enter y or n\n");
        send_message(client->socket_fd, STOP_AUCTION_PROMPT);
        return;
    }

    int item_id = client->pending_stop_item_id;
    client->pending_stop_item_id = 0;
    client->input_state = INPUT_COMMAND;
    if (no) {
        send_message(client->socket_fd, "OK STOP_AUCTION_CANCELLED\n");
        return;
    }
    int item_index = find_item_by_id(item_id);
    int room_index = item_index < 0 ? -1 : find_room_by_id(items[item_index].room_id);
    if (room_index < 0 || rooms[room_index].current_item_id != item_id) {
        send_message(client->socket_fd, "ERROR Auction is no longer running\n");
        return;
    }
    stop_auction(room_index, &items[item_index], client_index, "SELLER_STOPPED");
}

/* Ca dat gia va mua ngay deu yeu cau nguoi mua o trong phong cua vat pham. */
static AuctionItem *find_item_for_buyer(int client_index, int item_id,
                                       const char *owner_error, int *room_index_out) {
    Client *client = &clients[client_index];
    int socket_fd = client->socket_fd;
    int item_index = find_item_by_id(item_id);
    if (item_index < 0) {
        send_message(socket_fd, "ERROR Item not found\n");
        return NULL;
    }
    AuctionItem *item = &items[item_index];
    int room_index = find_room_by_id(item->room_id);
    if (room_index < 0) {
        send_message(socket_fd, "ERROR Room not found\n");
        return NULL;
    }
    if (client->current_room_id != item->room_id) {
        send_message(socket_fd, "ERROR Not in item room\n");
        return NULL;
    }
    if (is_room_owner(client->user_index, room_index)) {
        send_message(socket_fd, owner_error);
        return NULL;
    }
    if (room_index_out != NULL) {
        *room_index_out = room_index;
    }
    return item;
}

static void complete_buy_now(int client_index, AuctionItem *item) {
    Client *client = &clients[client_index];
    int socket_fd = client->socket_fd;
    /* Chot giao dich truoc khi gui phan hoi va huy cac lan goi gia con lai. */
    item->current_price = item->buy_now_price;
    item->highest_bidder = client->user_index;
    long long now = monotonic_ms();
    item->deadline_ms = item->status == ITEM_AUCTIONING && now >= 0
                        ? now + AUCTION_STOP_MS : 0;
    item->status = ITEM_ENDED;
    item->calls_sent = 0;
    const char *buyer = users[client->user_index].username;
    log_event("AUCTION_ITEM_ENDED room_id=%d item_id=%d name=%s result=SOLD buyer=%s price=%lld method=BUY_NOW",
              item->room_id, item->item_id, item->name, buyer, item->buy_now_price);
    record_result(item, "SOLD", buyer, item->buy_now_price);

    char message[256];
    snprintf(message, sizeof(message), "OK BUY_NOW %d PRICE %lld\n",
             item->item_id, item->buy_now_price);
    send_message(socket_fd, message);
    snprintf(message, sizeof(message), "EVENT ITEM_SOLD %d %s bought it now for %lld VND.\n",
             item->item_id, buyer, item->buy_now_price);
    broadcast_to_room(item->room_id, message, client_index);
}

// Kiem tra buoc gia, cap nhat nguoi dan dau va bao cho ca phong.
void place_bid(int client_index, int item_id, long long price) {
    Client *client = &clients[client_index];
    int socket_fd = client->socket_fd;

    if (client->user_index < 0) {
        send_message(socket_fd, "ERROR Not logged in\n");
        return;
    }
    if (price <= 0 || price > MAX_PRICE) {
        log_event("BID_REJECTED username=%s item_id=%d price=%lld reason=INVALID_PRICE",
                  users[client->user_index].username, item_id, price);
        send_message(socket_fd, "ERROR Invalid price\n");
        return;
    }
    int room_index;
    AuctionItem *item = find_item_for_buyer(client_index, item_id,
                                           "ERROR Cannot bid on own item\n", &room_index);
    if (item == NULL) {
        log_event("BID_REJECTED username=%s item_id=%d price=%lld reason=ITEM_UNAVAILABLE_OR_OWN_ITEM",
                  users[client->user_index].username, item_id, price);
        return;
    }
    if (item->status != ITEM_AUCTIONING ||
        rooms[room_index].current_item_id != item_id) {
        log_event("BID_REJECTED username=%s item_id=%d price=%lld reason=NOT_AUCTIONING",
                  users[client->user_index].username, item_id, price);
        send_message(socket_fd, "ERROR Item is not being auctioned\n");
        return;
    }

    /* Dat toi gia mua ngay thi chot theo gia niem yet. */
    if (price >= item->buy_now_price) {
        complete_buy_now(client_index, item);
        return;
    }

    /* Gia duoc gioi han boi MAX_PRICE nen phep cong khong tran long long. */
    long long minimum = item->current_price + MIN_BID_INCREMENT;
    if (price < minimum) {
        log_event("BID_REJECTED username=%s item_id=%d price=%lld minimum=%lld reason=BELOW_MINIMUM",
                  users[client->user_index].username, item_id, price, minimum);
        char response[128];
        snprintf(response, sizeof(response), "ERROR Bid must be at least %lld\n", minimum);
        send_message(socket_fd, response);
        return;
    }

    long long now = monotonic_ms();
    if (now < 0) {
        send_message(socket_fd, "ERROR Auction clock unavailable\n");
        return;
    }

    item->deadline_ms = now + BID_IDLE_MS;
    item->calls_sent = 0;
    item->current_price = price;
    item->highest_bidder = client->user_index;
    log_event("BID_ACCEPTED item_id=%d room_id=%d username=%s price=%lld",
              item_id, item->room_id, users[client->user_index].username, price);

    char response[128];
    snprintf(response, sizeof(response), "OK BID_ACCEPTED %d PRICE %lld\n", item_id, price);
    send_message(socket_fd, response);

    /* Gia da duoc cap nhat; cac thanh vien khac nhan cung mot su kien. */
    char event[192];
    snprintf(event, sizeof(event), "EVENT BID_PLACED %d BIDDER %s PRICE %lld\n",
             item_id, users[client->user_index].username, item->current_price);
    broadcast_to_room(item->room_id, event, client_index);
}

void buy_now(int client_index, int item_id) {
    Client *client = &clients[client_index];
    int socket_fd = client->socket_fd;
    if (client->user_index < 0) {
        send_message(socket_fd, "ERROR Not logged in\n");
        return;
    }
    int room_index;
    AuctionItem *item = find_item_for_buyer(client_index, item_id,
                                           "ERROR Cannot buy own item\n", &room_index);
    if (item == NULL) {
        return;
    }
    if (item->status == ITEM_ENDED) {
        send_message(socket_fd, "ERROR Item is no longer available\n");
        return;
    }
    if (item->status != ITEM_AUCTIONING ||
        rooms[room_index].current_item_id != item_id) {
        log_event("BUY_NOW_REJECTED username=%s item_id=%d reason=NOT_AUCTIONING",
                  users[client->user_index].username, item_id);
        send_message(socket_fd, "ERROR Item is not being auctioned\n");
        return;
    }

    complete_buy_now(client_index, item);
}

// Goi gia, chot ban hoac dung phien va tinh thoi gian cho cua poll.
long long process_auction_timers(void) {
    static const char *const calls[] = {"Going once", "Going twice", "Going three times"};
    long long now = monotonic_ms();
    if (now < 0) {
        return 1000;
    }
    long long next_deadline = -1;

    for (int i = 0; i < MAX_ITEMS; i++) {
        AuctionItem *item = &items[i];
        if (item->deadline_ms == 0) {
            continue;
        }
        if (item->deadline_ms <= now) {
            if (item->status == ITEM_ENDED || item->highest_bidder < 0) {
                int room_index = find_room_by_id(item->room_id);
                if (room_index >= 0 && rooms[room_index].current_item_id == item->item_id) {
                    stop_auction(room_index, item, -1,
                                 item->status == ITEM_ENDED ? "NEXT_ITEM_TIMEOUT" : "NO_BIDS");
                }
                item->deadline_ms = 0;
                continue;
            }
            char message[256];
            int call = item->calls_sent++;
            snprintf(message, sizeof(message), "EVENT AUCTION_CALL %d %lld VND, %s (%d/3).\n",
                     item->item_id, item->current_price, calls[call], call + 1);
            log_event("AUCTION_CALL room_id=%d item_id=%d call=%d price=%lld",
                      item->room_id, item->item_id, call + 1, item->current_price);
            if (item->calls_sent == 3) {
                /* Giu current_item_id de cho chu phong dung NEXT_ITEM. */
                item->status = ITEM_ENDED;
                item->deadline_ms = now + AUCTION_STOP_MS;
                broadcast_to_room(item->room_id, message, -1);

                const char *winner = users[item->highest_bidder].username;
                snprintf(message, sizeof(message),
                         "EVENT ITEM_SOLD %d %s won the auction for %lld VND.\n",
                         item->item_id, winner, item->current_price);
                broadcast_to_room(item->room_id, message, -1);
                log_event("AUCTION_ITEM_ENDED room_id=%d item_id=%d name=%s result=SOLD winner=%s price=%lld",
                          item->room_id, item->item_id, item->name, winner, item->current_price);
                record_result(item, "SOLD", winner, item->current_price);
            }
            else {
                broadcast_to_room(item->room_id, message, -1);
                long long sent_at = monotonic_ms();
                item->deadline_ms = (sent_at < 0 ? now : sent_at) + BID_CALL_INTERVAL_MS;
            }
        }
        if (next_deadline < 0 || item->deadline_ms < next_deadline) {
            next_deadline = item->deadline_ms;
        }
    }
    if (next_deadline < 0) {
        return -1;
    }
    long long current_ms = monotonic_ms();
    if (current_ms < 0) {
        current_ms = now;
    }
    return next_deadline > current_ms ? next_deadline - current_ms : 0;
}
