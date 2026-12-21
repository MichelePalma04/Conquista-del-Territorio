#define _POSIX_C_SOURCE 200809L

#include "storage.h"
#include "protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* Foglia A: protegge esclusivamente la scrittura su data/server.log */
static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;

/* Foglia B: protegge esclusivamente lettura/scrittura su data/users.txt */
static pthread_mutex_t users_file_mutex = PTHREAD_MUTEX_INITIALIZER;

static int write_all_fd(int fd, const char *buf, size_t len) {
    size_t written = 0;
    while (written < len) {
        ssize_t n = write(fd, buf + written, len - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        written += (size_t)n;
    }
    return 0;
}

int storage_init(void) {
    int fd;

    if (mkdir("data", 0755) < 0 && errno != EEXIST) {
        return -1;
    }

    fd = open(LOG_FILE_PATH, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) {
        return -1;
    }
    close(fd);

    fd = open(USERS_FILE_PATH, O_RDWR | O_CREAT | O_APPEND, 0644);
    if (fd < 0) {
        return -1;
    }
    close(fd);

    return 0;
}

void server_log(const char *fmt, ...) {
    char msg_buf[768];
    char line_buf[1024];
    time_t now;
    struct tm tm_info;
    va_list args;
    int len;
    int fd;

    now = time(NULL);
    localtime_r(&now, &tm_info);

    va_start(args, fmt);
    vsnprintf(msg_buf, sizeof(msg_buf), fmt, args);
    va_end(args);

    len = snprintf(line_buf, sizeof(line_buf),
                   "[%04d-%02d-%02d %02d:%02d:%02d] %s\n",
                   tm_info.tm_year + 1900,
                   tm_info.tm_mon + 1,
                   tm_info.tm_mday,
                   tm_info.tm_hour,
                   tm_info.tm_min,
                   tm_info.tm_sec,
                   msg_buf);
    if (len < 0) {
        return;
    }
    if ((size_t)len >= sizeof(line_buf)) {
        len = (int)(sizeof(line_buf) - 1);
        line_buf[len - 1] = '\n';
    }

    pthread_mutex_lock(&log_mutex);
    fd = open(LOG_FILE_PATH, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) {
        (void)write_all_fd(fd, line_buf, (size_t)len);
        close(fd);
    }
    pthread_mutex_unlock(&log_mutex);
}

int storage_parse_credentials(const char *payload,
                              char *nick_out, size_t nick_sz,
                              char *pass_out, size_t pass_sz) {
    const char *colon;
    size_t nick_len;
    size_t pass_len;
    size_t i;

    if (payload == NULL || nick_out == NULL || pass_out == NULL) {
        return -1;
    }

    colon = strchr(payload, ':');
    if (colon == NULL) {
        return -1;
    }

    nick_len = (size_t)(colon - payload);
    pass_len = strlen(colon + 1);

    if (nick_len == 0 || nick_len >= MAX_LEN_NICKNAME || nick_len >= nick_sz) {
        return -1;
    }
    if (pass_len == 0 || pass_len >= MAX_LEN_PASSWORD || pass_len >= pass_sz) {
        return -1;
    }

    /* Nickname: solo caratteri ASCII stampabili senza spazi, ':' o '|' */
    for (i = 0; i < nick_len; i++) {
        unsigned char c = (unsigned char)payload[i];
        if (c <= 32 || c >= 127 || c == ':' || c == '|') {
            return -1;
        }
    }

    /* Password: caratteri stampabili (nessun '\n' o '\r' per integrita' file) */
    for (i = 0; i < pass_len; i++) {
        unsigned char c = (unsigned char)colon[1 + i];
        if (c < 32 || c >= 127) {
            return -1;
        }
    }

    memcpy(nick_out, payload, nick_len);
    nick_out[nick_len] = '\0';

    memcpy(pass_out, colon + 1, pass_len);
    pass_out[pass_len] = '\0';

    return 0;
}

/* Ricerca un utente nel file aperto fd usando esclusivamente read() POSIX.
 * Ritorna: 1 se nickname trovato (e scrive la password in found_pass), 0 se non trovato, -1 su errore. */
static int find_user_in_fd(int fd, const char *nick, char *found_pass, size_t pass_sz) {
    char chunk[512];
    char line[128];
    size_t line_len = 0;

    if (lseek(fd, 0, SEEK_SET) < 0) {
        return -1;
    }

    for (;;) {
        ssize_t n = read(fd, chunk, sizeof(chunk));
        size_t i;

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            break;
        }

        for (i = 0; i < (size_t)n; i++) {
            char c = chunk[i];
            if (c == '\n') {
                char *sep;
                line[line_len] = '\0';
                if (line_len > 0 && line[line_len - 1] == '\r') {
                    line[line_len - 1] = '\0';
                }
                sep = strchr(line, ':');
                if (sep != NULL) {
                    *sep = '\0';
                    if (strcmp(line, nick) == 0) {
                        if (found_pass != NULL && pass_sz > 0) {
                            snprintf(found_pass, pass_sz, "%s", sep + 1);
                        }
                        return 1;
                    }
                }
                line_len = 0;
            } else if (line_len + 1 < sizeof(line)) {
                line[line_len++] = c;
            }
        }
    }

    if (line_len > 0) {
        char *sep;
        line[line_len] = '\0';
        sep = strchr(line, ':');
        if (sep != NULL) {
            *sep = '\0';
            if (strcmp(line, nick) == 0) {
                if (found_pass != NULL && pass_sz > 0) {
                    snprintf(found_pass, pass_sz, "%s", sep + 1);
                }
                return 1;
            }
        }
    }

    return 0;
}

StorageAuthResult storage_register_user(const char *nick, const char *pass) {
    int fd;
    int found;
    char entry[MAX_LEN_NICKNAME + MAX_LEN_PASSWORD + 4];
    int entry_len;

    if (nick == NULL || pass == NULL) {
        return AUTH_INVALID_FORMAT;
    }

    pthread_mutex_lock(&users_file_mutex);

    fd = open(USERS_FILE_PATH, O_RDWR | O_CREAT | O_APPEND, 0644);
    if (fd < 0) {
        pthread_mutex_unlock(&users_file_mutex);
        return AUTH_IO_ERROR;
    }

    found = find_user_in_fd(fd, nick, NULL, 0);
    if (found < 0) {
        close(fd);
        pthread_mutex_unlock(&users_file_mutex);
        return AUTH_IO_ERROR;
    }
    if (found == 1) {
        close(fd);
        pthread_mutex_unlock(&users_file_mutex);
        return AUTH_USER_EXISTS;
    }

    entry_len = snprintf(entry, sizeof(entry), "%s:%s\n", nick, pass);
    if (entry_len < 0 || (size_t)entry_len >= sizeof(entry) ||
        write_all_fd(fd, entry, (size_t)entry_len) < 0) {
        close(fd);
        pthread_mutex_unlock(&users_file_mutex);
        return AUTH_IO_ERROR;
    }

    close(fd);
    pthread_mutex_unlock(&users_file_mutex);
    return AUTH_OK;
}

StorageAuthResult storage_verify_user(const char *nick, const char *pass) {
    int fd;
    int found;
    char stored_pass[MAX_LEN_PASSWORD];

    if (nick == NULL || pass == NULL) {
        return AUTH_INVALID_FORMAT;
    }

    pthread_mutex_lock(&users_file_mutex);

    fd = open(USERS_FILE_PATH, O_RDWR | O_CREAT | O_APPEND, 0644);
    if (fd < 0) {
        pthread_mutex_unlock(&users_file_mutex);
        return AUTH_IO_ERROR;
    }

    found = find_user_in_fd(fd, nick, stored_pass, sizeof(stored_pass));
    close(fd);
    pthread_mutex_unlock(&users_file_mutex);

    if (found < 0) {
        return AUTH_IO_ERROR;
    }
    if (found == 1 && strcmp(stored_pass, pass) == 0) {
        return AUTH_OK;
    }
    return AUTH_BAD_CREDENTIALS;
}
