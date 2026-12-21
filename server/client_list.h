#ifndef CLIENT_LIST_H
#define CLIENT_LIST_H

#include "protocol.h"
#include <pthread.h>
#include <stdint.h>

typedef struct ClientNode {
    int sockfd;
    uint32_t player_id;
    char nickname[MAX_LEN_NICKNAME];
    char symbol;
    int x;
    int y;
    int authenticated;
    int broadcast_ready;
    uint8_t discovered_walls[MAP_ROWS][MAP_COLUMNS];
    uint32_t owned_cells;
    int refcount;
    char peer_addr[64];
    pthread_mutex_t socket_mutex; /* Livello 4: scrittura atomica sul socket del singolo client */
    struct ClientNode *next;
} ClientNode;

/* Livello 2 della gerarchia dei mutex */
extern pthread_mutex_t list_mutex;

void client_list_init(void);
void client_list_destroy(void);

ClientNode *client_list_get_head_locked(void);
ClientNode *client_list_add(int sockfd, const char *peer_addr);
void client_list_unlink_locked(ClientNode *target);

int client_list_is_nick_online_locked(const char *nickname);
char client_list_assign_symbol_locked(uint32_t *out_player_id);
ClientNode *client_list_find_by_id_locked(uint32_t player_id);
void client_list_set_broadcast_ready(ClientNode *node, int ready);

void client_node_ref_locked(ClientNode *node);
void client_node_unref(ClientNode *node);

void client_list_close_socket(ClientNode *node);
void client_list_shutdown_all_sockets(void);
void client_list_worker_done(void);
void client_list_wait_all_workers(void);

#endif