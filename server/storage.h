#ifndef STORAGE_H
#define STORAGE_H

#include <stddef.h>

#define LOG_FILE_PATH   "data/server.log"
#define USERS_FILE_PATH "data/users.txt"

typedef enum {
    AUTH_OK = 0,
    AUTH_USER_EXISTS = 1,
    AUTH_BAD_CREDENTIALS = 2,
    AUTH_INVALID_FORMAT = 3,
    AUTH_IO_ERROR = 4
} StorageAuthResult;

int storage_init(void);
void server_log(const char *fmt, ...);

int storage_parse_credentials(const char *payload, char *nick_out, size_t nick_sz, char *pass_out, size_t pass_sz);
StorageAuthResult storage_register_user(const char *nick, const char *pass);
StorageAuthResult storage_verify_user(const char *nick, const char *pass);

#endif
