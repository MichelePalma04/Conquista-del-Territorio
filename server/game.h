#ifndef GAME_H
#define GAME_H

#include "client_list.h"
#include "protocol.h"
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

typedef struct {
    ClientNode *node;
    uint32_t owned_cells;
} BroadcastTarget;

/* Livello 1 della gerarchia dei mutex */
extern pthread_mutex_t game_state_mutex;
extern pthread_cond_t timer_cond;

/* Livello 3 della gerarchia dei mutex */
extern pthread_mutex_t map_mutex;

void game_init(int duration_sec, int broadcast_interval_sec);
void game_destroy(void);

int game_get_broadcast_interval(void);
int game_is_running(void);
int game_is_stopped_locked(void);
void game_get_end_timespec_locked(struct timespec *out_ts);
void game_request_stop(void);
void game_get_client_status(ClientNode *client, uint32_t *out_owned, uint32_t *out_time_left);

int game_login_and_spawn(ClientNode *client, const char *nickname, char *ok_buf, size_t ok_sz, char *local_buf, size_t local_sz, uint32_t *out_owned, uint32_t *out_time_left, char *err_buf, size_t err_sz);

int game_process_move(ClientNode *client, char dir_char, char *local_buf, size_t local_sz, uint32_t *out_owned, uint32_t *out_time_left);

int game_build_user_list(ClientNode *requester, char *out_buf, size_t buf_sz, uint32_t *out_owned, uint32_t *out_time_left);

void game_remove_client(ClientNode *client);

int game_prepare_broadcast_snapshot(int force_check_only_timeout, char *out_payload, size_t payload_sz, char *out_log_summary, size_t log_sz, uint32_t *out_time_left, int *out_is_gameover, BroadcastTarget **out_targets, size_t *out_target_count);

#endif
