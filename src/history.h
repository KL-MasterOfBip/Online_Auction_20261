#ifndef HISTORY_H
#define HISTORY_H

#include "common.h"

#define HISTORY_DB "auction_history.db"
#define HISTORY_LIMIT 20

int history_record(const char *seller, int room_id, int item_id,
                   const char *item_name, const char *result,
                   const char *winner, long long price);
void send_history(int client_index);

#endif
