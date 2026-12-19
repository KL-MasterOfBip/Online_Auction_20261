#ifndef COMMON_H
#define COMMON_H

#ifndef PORT
#define PORT 8080
#endif

#define MAX_CLIENTS 1024
#define BUFFER_SIZE 1024
#define RESPONSE_SIZE 2048

#ifndef CLIENT_IDLE_TIMEOUT_MS
#define CLIENT_IDLE_TIMEOUT_MS 600000LL
#endif

#define MAX_USERS 100
#define USERNAME_SIZE 32
#define PASSWORD_SIZE 64

#define MAX_ROOMS 100
#define MAX_ROOMS_PER_USER 10
#define ROOM_NAME_SIZE 50

#define MAX_ITEMS 500
#define MAX_ITEMS_PER_ROOM 20
#define ITEM_NAME_SIZE 50
#define ITEM_DETAIL_SIZE 256
#define MAX_PRICE 1000000000000LL
#define MIN_BID_INCREMENT 10000LL

typedef enum {
    INPUT_COMMAND,
    REGISTER_USERNAME,
    REGISTER_PASSWORD,
    LOGIN_USERNAME,
    LOGIN_PASSWORD,
    CREATE_ROOM_NAME,
    JOIN_ROOM_ID,
    DELETE_ROOM_ID,
    MORE_INF_ITEM_ID,
    ADD_ITEM_DETAIL,
    ADD_ITEM_NAME,
    ADD_ITEM_START_PRICE,
    ADD_ITEM_BUY_NOW_PRICE,
    START_AUCTION_ITEMS,
    STOP_AUCTION_CONFIRM,
    CHANGE_PASSWORD_CURRENT,
    CHANGE_PASSWORD_NEW,
    REMOVE_ITEM_ID,
    BID_ITEM_ID,
    BID_PRICE,
    BUY_NOW_ITEM_ID
} InputState;

typedef struct {
    int socket_fd;
    char buffer[BUFFER_SIZE];
    int length;
    int user_index;       /* -1: client chua dang nhap */
    int current_room_id;  /* -1: client chua tham gia phong nao */
    InputState input_state;
    char pending_username[USERNAME_SIZE];
    int pending_stop_item_id;
    long long last_activity_ms;
    int slow_drop_logged;
    long long pending_buy_now_price;
    char pending_item_name[ITEM_NAME_SIZE];
    long long pending_start_price;
    int pending_item_id;
} Client;

typedef struct {
    char username[USERNAME_SIZE];
    char password[PASSWORD_SIZE];
    int is_logged_in;
    int client_fd;
    int failed_logins;
    long long locked_until_ms;
} User;

typedef struct {
    int room_id;
    char room_name[ROOM_NAME_SIZE];
    char owner[USERNAME_SIZE];
    int member_count;
    int current_item_id;  /* 0: phong chua mo phien hoac da dung */
    int auction_item_ids[MAX_ITEMS_PER_ROOM];
    int auction_item_count;
    int next_auction_item;
    int is_active;
} AuctionRoom;

typedef enum {
    ITEM_PENDING,
    ITEM_AUCTIONING,
    ITEM_ENDED
} ItemStatus;

typedef struct {
    int item_id;
    int room_id;
    char name[ITEM_NAME_SIZE];
    char detail[ITEM_DETAIL_SIZE];
    long long start_price;
    long long buy_now_price;
    long long current_price;
    int highest_bidder;   /* Chi so user dan dau hoac da mua, -1: chua co */
    long long deadline_ms;  /* 0: khong co moc xu ly tu dong */
    int calls_sent;
    ItemStatus status;
    int is_active;
} AuctionItem;

/* Dinh nghia that cac bien nay nam trong server.c */
extern Client clients[MAX_CLIENTS];
extern User users[MAX_USERS];
extern AuctionRoom rooms[MAX_ROOMS];
extern AuctionItem items[MAX_ITEMS];
extern int user_count;
extern int next_room_id;
extern int next_item_id;

/* Ham gui du lieu duoc dinh nghia trong server.c */
int send_all(int socket_fd, const char *data, int length);
int parse_port(const char *text);
int send_message(int socket_fd, const char *message);

#endif