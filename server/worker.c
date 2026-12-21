#include "worker.h"
#include "client_list.h"
#include "game.h"
#include "protocol.h"
#include "storage.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static void resolve_peer_addr(int sockfd, char *buf, size_t buf_sz) {
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);

    if (getpeername(sockfd, (struct sockaddr *)&addr, &len) == 0) {
        char ip[INET_ADDRSTRLEN];
        if (inet_ntop(AF_INET, &addr.sin_addr, ip, sizeof(ip)) != NULL) {
            snprintf(buf, buf_sz, "%s:%u", ip, (unsigned int)ntohs(addr.sin_port));
            return;
        }
    }
    snprintf(buf, buf_sz, "fd=%d", sockfd);
}

static int send_to_client_safe(ClientNode *client, uint32_t type, uint32_t owned_cells, uint32_t time_left, const char *payload) {
    uint32_t len = (payload != NULL) ? (uint32_t)strlen(payload) : 0;
    int rc = -1;

    /* Livello 4: lock esclusivo sul socket TCP di questo singolo client */
    pthread_mutex_lock(&client->socket_mutex);
    if (client->sockfd >= 0) {
        rc = send_packet(client->sockfd, type, owned_cells, time_left, payload, len);
    }
    pthread_mutex_unlock(&client->socket_mutex);

    return rc;
}

void *client_worker_thread(void *arg) {
    int *pfd = (int *)arg;
    int sockfd = *pfd;
    char peer_addr[64];
    ClientNode *client;
    PacketHeader hdr;
    char payload[MAX_LEN_PAYLOAD];

    /* Libera subito il puntatore allocato dal main thread nell'accept loop */
    free(pfd);

    resolve_peer_addr(sockfd, peer_addr, sizeof(peer_addr));

    client = client_list_add(sockfd, peer_addr);
    if (client == NULL) {
        close(sockfd);
        server_log("Errore allocazione ClientNode per %s", peer_addr);
        return NULL;
    }

    server_log("Nuova connessione TCP accettata da %s (fd=%d)", peer_addr, sockfd);

    /* =====================================================================
     * FASE 1: Loop di Autenticazione (MSG_REGISTER / MSG_LOGIN / MSG_LOGOUT)
     * ===================================================================== */
    while (!client->authenticated && game_is_running()) {
        int rc = recv_packet(sockfd, &hdr, payload, sizeof(payload));
        uint32_t owned = 0, tl = 0;

        if (rc == 0) {
            if (game_is_running()) {
                server_log("Disconnessione EOF durante autenticazione da %s (fd=%d)", peer_addr, sockfd);
            } else {
                server_log("Chiusura connessione pre-login da %s (fd=%d) a fine partita", peer_addr, sockfd);
            }
            goto cleanup;
        }
        if (rc < 0) {
            if (game_is_running()) {
                server_log("Disconnessione/errore rete in autenticazione da %s (fd=%d)", peer_addr, sockfd);
            } else {
                server_log("Chiusura connessione pre-login da %s (fd=%d) a fine partita", peer_addr, sockfd);
            }
            goto cleanup;
        }

        if (hdr.type == MSG_LOGOUT) {
            server_log("Chiusura volontaria pre-login da %s (fd=%d)", peer_addr, sockfd);
            goto cleanup;
        } else if (hdr.type == MSG_REGISTER) {
            char nick[MAX_LEN_NICKNAME];
            char pass[MAX_LEN_PASSWORD];
            StorageAuthResult res;

            game_get_client_status(NULL, &owned, &tl);
            if (storage_parse_credentials(payload, nick, sizeof(nick), pass, sizeof(pass)) < 0) {
                (void)send_to_client_safe(client, MSG_ERR, 0, tl, "Formato non valido (usa nickname:password senza spazi)");
                continue;
            }

            res = storage_register_user(nick, pass);
            if (res == AUTH_OK) {
                server_log("Nuovo utente registrato: '%s' da %s", nick, peer_addr);
                (void)send_to_client_safe(client, MSG_OK, 0, tl, "Registrazione completata! Ora effettua il login.");
            } else if (res == AUTH_USER_EXISTS) {
                server_log("Registrazione rifiutata (nickname esistente '%s') da %s", nick, peer_addr);
                (void)send_to_client_safe(client, MSG_ERR, 0, tl, "Nickname gia' registrato");
            } else {
                (void)send_to_client_safe(client, MSG_ERR, 0, tl, "Errore interno durante la registrazione");
            }
        } else if (hdr.type == MSG_LOGIN) {
            char nick[MAX_LEN_NICKNAME];
            char pass[MAX_LEN_PASSWORD];
            char ok_buf[64];
            char local_buf[512];
            char err_buf[128];
            StorageAuthResult res;

            game_get_client_status(NULL, &owned, &tl);
            if (storage_parse_credentials(payload, nick, sizeof(nick), pass, sizeof(pass)) < 0) {
                (void)send_to_client_safe(client, MSG_ERR, 0, tl, "Formato credenziali non valido");
                continue;
            }

            res = storage_verify_user(nick, pass);
            if (res != AUTH_OK) {
                server_log("Login fallito per '%s' da %s: credenziali errate", nick, peer_addr);
                (void)send_to_client_safe(client, MSG_ERR, 0, tl, "Nickname o password errati");
                continue;
            }

            if (game_login_and_spawn(client, nick, ok_buf, sizeof(ok_buf), local_buf, sizeof(local_buf), &owned, &tl, err_buf, sizeof(err_buf)) < 0) {
                server_log("Login rifiutato per '%s' da %s: %s", nick, peer_addr, err_buf);
                (void)send_to_client_safe(client, MSG_ERR, 0, tl, err_buf);
                continue;
            }

            server_log("Login riuscito: '%s' [simbolo=%c, spawn=(%d,%d)] da %s", client->nickname, client->symbol, client->x, client->y, peer_addr);

            /* Invio atomico di MSG_OK seguito da MSG_LOCAL_MAP sotto socket_mutex */
            pthread_mutex_lock(&client->socket_mutex);
            if (client->sockfd >= 0) {
                if (send_packet(client->sockfd, MSG_OK, owned, tl, ok_buf, (uint32_t)strlen(ok_buf)) < 0 || send_packet(client->sockfd, MSG_LOCAL_MAP, owned, tl, local_buf, (uint32_t)strlen(local_buf)) < 0) {
                    pthread_mutex_unlock(&client->socket_mutex);
                    server_log("Errore invio pacchetti post-login a '%s'", client->nickname);
                    goto cleanup;
                }
            }
            pthread_mutex_unlock(&client->socket_mutex);

            /* Abilita la ricezione dei broadcast periodici solo dopo MSG_OK + MSG_LOCAL_MAP */
            client_list_set_broadcast_ready(client, 1);
        } else {
            game_get_client_status(NULL, &owned, &tl);
            (void)send_to_client_safe(client, MSG_ERR, 0, tl, "Autenticazione richiesta prima di giocare");
        }
    }

    /* =====================================================================
     * FASE 2: Loop di Gioco (MSG_MOVE / MSG_LIST_USERS / MSG_LOGOUT)
     * ===================================================================== */
    while (game_is_running()) {
        int rc = recv_packet(sockfd, &hdr, payload, sizeof(payload));

        if (rc == 0) {
            if (game_is_running()) {
                server_log("Disconnessione improvvisa (EOF) di '%s' (%s)", client->nickname, peer_addr);
            } else {
                server_log("Chiusura sessione di '%s' (%s) a fine partita", client->nickname, peer_addr);
            }
            break;
        }
        if (rc < 0) {
            if (game_is_running()) {
                server_log("Disconnessione su chiusura/errore socket di '%s' (%s)", client->nickname, peer_addr);
            } else {
                server_log("Chiusura sessione di '%s' (%s) a fine partita", client->nickname, peer_addr);
            }
            break;
        }

        if (hdr.type == MSG_MOVE) {
            char local_buf[512];
            uint32_t owned = 0, tl = 0;
            int mrc;

            if (hdr.payload_len < 1) {
                game_get_client_status(client, &owned, &tl);
                (void)send_to_client_safe(client, MSG_ERR, owned, tl, "Comando mossa vuoto");
                continue;
            }

            mrc = game_process_move(client, payload[0], local_buf, sizeof(local_buf), &owned, &tl);
            if (mrc == -1) {
                break;
            } else if (mrc == -2) {
                game_get_client_status(client, &owned, &tl);
                (void)send_to_client_safe(client, MSG_ERR, owned, tl, "Direzione non valida (usa W/A/S/D)");
                continue;
            }

            if (send_to_client_safe(client, MSG_LOCAL_MAP, owned, tl, local_buf) < 0) {
                server_log("Errore invio MSG_LOCAL_MAP a '%s'", client->nickname);
                break;
            }
        } else if (hdr.type == MSG_LIST_USERS) {
            char list_buf[MAX_LEN_PAYLOAD];
            uint32_t owned = 0, tl = 0;

            game_build_user_list(client, list_buf, sizeof(list_buf), &owned, &tl);
            if (send_to_client_safe(client, MSG_USER_LIST, owned, tl, list_buf) < 0) {
                server_log("Errore invio MSG_USER_LIST a '%s'", client->nickname);
                break;
            }
        } else if (hdr.type == MSG_LOGOUT) {
            server_log("Logout volontario di '%s' (%s)", client->nickname, peer_addr);
            break;
        } else {
            uint32_t owned = 0, tl = 0;
            game_get_client_status(client, &owned, &tl);
            (void)send_to_client_safe(client, MSG_ERR, owned, tl, "Comando non valido durante la partita");
        }
    }

cleanup:
    game_remove_client(client);
    client_list_close_socket(client);
    client_node_unref(client);
    client_list_worker_done();
    return NULL;
}

void *timer_broadcaster_thread(void *arg) {
    int listen_fd = *(int *)arg;
    const int interval_sec = game_get_broadcast_interval();

    free(arg);

    for (;;) {
        struct timespec deadline;
        char payload[MAX_LEN_PAYLOAD];
        char log_summary[256];
        uint32_t time_left = 0;
        int is_gameover = 0;
        BroadcastTarget *targets = NULL;
        size_t target_count = 0;
        int wait_rc = 0;
        int prep_rc;

        /* Calcolo deadline assoluta: min(now + T, end_ts) e attesa con while su condvar */
        pthread_mutex_lock(&game_state_mutex);
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += interval_sec;
        {
            struct timespec end_ts;
            game_get_end_timespec_locked(&end_ts);
            if (end_ts.tv_sec < deadline.tv_sec || (end_ts.tv_sec == deadline.tv_sec && end_ts.tv_nsec < deadline.tv_nsec)) {
                deadline = end_ts;
            }
        }

        while (!game_is_stopped_locked() && wait_rc == 0) {
            wait_rc = pthread_cond_timedwait(&timer_cond, &game_state_mutex, &deadline);
        }

        if (game_is_stopped_locked()) {
            pthread_mutex_unlock(&game_state_mutex);
            break;
        }
        pthread_mutex_unlock(&game_state_mutex);

        prep_rc = game_prepare_broadcast_snapshot(0, payload, sizeof(payload), log_summary, sizeof(log_summary), &time_left, &is_gameover, &targets, &target_count);
        if (prep_rc != 0) {
            break;
        }

        /* Broadcast senza alcun lock di stato trattenuto durante I/O di rete */
        if (targets != NULL) {
            uint32_t msg_type = is_gameover ? MSG_GAMEOVER : MSG_GLOBAL_MAP;
            uint32_t plen = (uint32_t)strlen(payload);
            size_t i;

            for (i = 0; i < target_count; i++) {
                ClientNode *c = targets[i].node;
                pthread_mutex_lock(&c->socket_mutex);
                if (c->sockfd >= 0) {
                    (void)send_packet(c->sockfd, msg_type, targets[i].owned_cells, time_left, payload, plen);
                }
                pthread_mutex_unlock(&c->socket_mutex);
                client_node_unref(c);
            }
            free(targets);
        }

        if (is_gameover) {
            if (log_summary[0] != '\0') {
                server_log("%s", log_summary);
            }
            game_request_stop();
            if (listen_fd >= 0) {
                (void)shutdown(listen_fd, SHUT_RDWR);
            }
            break;
        }
    }

    return NULL;
}
