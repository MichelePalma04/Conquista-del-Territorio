#define _POSIX_C_SOURCE 200809L

#include "client_list.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* Livello 2: protegge la lista concatenata dinamica dei ClientNode */
pthread_mutex_t list_mutex = PTHREAD_MUTEX_INITIALIZER;

static pthread_cond_t workers_done_cond = PTHREAD_COND_INITIALIZER;
static ClientNode *client_head = NULL;
static uint32_t next_player_id = 0;
static size_t active_workers = 0;

void client_list_init(void) {
    pthread_mutex_lock(&list_mutex);
    client_head = NULL;
    next_player_id = 0;
    active_workers = 0;
    pthread_mutex_unlock(&list_mutex);
}

void client_list_destroy(void) {
    pthread_mutex_destroy(&list_mutex);
    pthread_cond_destroy(&workers_done_cond);
}

ClientNode *client_list_get_head_locked(void) {
    return client_head;
}

ClientNode *client_list_add(int sockfd, const char *peer_addr) {
    ClientNode *node = (ClientNode *)calloc(1, sizeof(ClientNode));
    if (node == NULL) {
        return NULL;
    }

    node->sockfd = sockfd;
    node->symbol = '?';
    node->x = -1;
    node->y = -1;
    node->authenticated = 0;
    node->broadcast_ready = 0;
    node->owned_cells = 0;
    node->refcount = 1;
    if (peer_addr != NULL) {
        snprintf(node->peer_addr, sizeof(node->peer_addr), "%s", peer_addr);
    } else {
        snprintf(node->peer_addr, sizeof(node->peer_addr), "unknown");
    }

    if (pthread_mutex_init(&node->socket_mutex, NULL) != 0) {
        free(node);
        return NULL;
    }

    pthread_mutex_lock(&list_mutex);
    node->next = client_head;
    client_head = node;
    active_workers++;
    pthread_mutex_unlock(&list_mutex);

    return node;
}

void client_list_unlink_locked(ClientNode *target) {
    ClientNode **curr = &client_head;
    while (*curr != NULL) {
        if (*curr == target) {
            *curr = target->next;
            target->next = NULL;
            return;
        }
        curr = &((*curr)->next);
    }
}

int client_list_is_nick_online_locked(const char *nickname) {
    ClientNode *curr = client_head;
    while (curr != NULL) {
        if (curr->authenticated && strcmp(curr->nickname, nickname) == 0) {
            return 1;
        }
        curr = curr->next;
    }
    return 0;
}

char client_list_assign_symbol_locked(uint32_t *out_player_id) {
    static const char palette[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    const size_t palette_len = sizeof(palette) - 1;
    uint32_t id = ++next_player_id;
    size_t i;

    if (out_player_id != NULL) {
        *out_player_id = id;
    }

    /* Cerca il primo simbolo non attualmente in uso; se tutti occupati (>62 utenti), cicla */
    for (i = 0; i < palette_len; i++) {
        char candidate = palette[i];
        int used = 0;
        ClientNode *curr = client_head;
        while (curr != NULL) {
            if (curr->authenticated && curr->symbol == candidate) {
                used = 1;
                break;
            }
            curr = curr->next;
        }
        if (!used) {
            return candidate;
        }
    }

    return palette[(id - 1) % palette_len];
}

ClientNode *client_list_find_by_id_locked(uint32_t player_id) {
    ClientNode *curr = client_head;
    if (player_id == 0) {
        return NULL;
    }
    while (curr != NULL) {
        if (curr->authenticated && curr->player_id == player_id) {
            return curr;
        }
        curr = curr->next;
    }
    return NULL;
}

void client_list_set_broadcast_ready(ClientNode *node, int ready) {
    if (node == NULL) {
        return;
    }
    pthread_mutex_lock(&list_mutex);
    node->broadcast_ready = ready;
    pthread_mutex_unlock(&list_mutex);
}

void client_node_ref_locked(ClientNode *node) {
    if (node != NULL) {
        node->refcount++;
    }
}

void client_node_unref(ClientNode *node) {
    int destroy = 0;
    if (node == NULL) {
        return;
    }

    pthread_mutex_lock(&list_mutex);
    node->refcount--;
    if (node->refcount <= 0) {
        destroy = 1;
    }
    pthread_mutex_unlock(&list_mutex);

    if (destroy) {
        pthread_mutex_destroy(&node->socket_mutex);
        free(node);
    }
}

void client_list_close_socket(ClientNode *node) {
    if (node == NULL) {
        return;
    }
    pthread_mutex_lock(&node->socket_mutex);
    if (node->sockfd >= 0) {
        close(node->sockfd);
        node->sockfd = -1;
    }
    pthread_mutex_unlock(&node->socket_mutex);
}

void client_list_shutdown_all_sockets(void) {
    ClientNode **snapshot = NULL;
    size_t count = 0;
    size_t idx = 0;
    ClientNode *curr;

    pthread_mutex_lock(&list_mutex);
    for (curr = client_head; curr != NULL; curr = curr->next) {
        count++;
    }
    if (count > 0) {
        snapshot = (ClientNode **)malloc(count * sizeof(ClientNode *));
        if (snapshot != NULL) {
            for (curr = client_head; curr != NULL; curr = curr->next) {
                client_node_ref_locked(curr);
                snapshot[idx++] = curr;
            }
        }
    }
    pthread_mutex_unlock(&list_mutex);

    if (snapshot != NULL) {
        size_t i;
        for (i = 0; i < idx; i++) {
            pthread_mutex_lock(&snapshot[i]->socket_mutex);
            if (snapshot[i]->sockfd >= 0) {
                (void)shutdown(snapshot[i]->sockfd, SHUT_RDWR);
            }
            pthread_mutex_unlock(&snapshot[i]->socket_mutex);
            client_node_unref(snapshot[i]);
        }
        free(snapshot);
    }
}

void client_list_worker_done(void) {
    pthread_mutex_lock(&list_mutex);
    if (active_workers > 0) {
        active_workers--;
    }
    if (active_workers == 0) {
        pthread_cond_broadcast(&workers_done_cond);
    }
    pthread_mutex_unlock(&list_mutex);
}

void client_list_wait_all_workers(void) {
    pthread_mutex_lock(&list_mutex);
    while (active_workers > 0) {
        pthread_cond_wait(&workers_done_cond, &list_mutex);
    }
    pthread_mutex_unlock(&list_mutex);
}
