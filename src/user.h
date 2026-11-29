#ifndef USER_H
#define USER_H

int find_user(const char *username);
int load_users(void);
int save_users(void);
int verify_current_password(int client_index, const char *password);
void set_new_password(int client_index, const char *password);
void register_user(int client_index, const char *username, const char *password);
void login_user(int client_index, const char *username, const char *password);
void logout_user(int client_index);

#endif
