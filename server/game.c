#include "game.h"
#include "storage.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Livello 1: protegge stato partita, timeout e condvar del timer */
pthread_mutex_t game_state_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t timer_cond = PTHREAD_COND_INITIALIZER;

/* Livello 3: protegge la mappa ostacoli, la griglia proprieta' e le posizioni */
pthread_mutex_t map_mutex = PTHREAD_MUTEX_INITIALIZER;

static int state_game_over = 0;
static int state_server_running = 1;
static struct timespec state_end_ts = {0, 0};
static int state_duration_sec = 180;
static int state_broadcast_sec = 5;

static uint8_t map_walls[MAP_ROWS][MAP_COLUMNS];
static uint32_t map_owner_id[MAP_ROWS][MAP_COLUMNS];
static char map_owner_sym[MAP_ROWS][MAP_COLUMNS];

typedef struct {
    char nickname[MAX_LEN_NICKNAME];
    char symbol;
    uint32_t owned_cells;
    int x;
    int y;
} ScoreEntry;

static uint32_t compute_time_left_locked(void) {
    struct timespec now;
    long sec_diff;
    long nsec_diff;

    if (state_game_over) {
        return 0;
    }
    clock_gettime(CLOCK_REALTIME, &now);
    if (now.tv_sec > state_end_ts.tv_sec ||
        (now.tv_sec == state_end_ts.tv_sec && now.tv_nsec >= state_end_ts.tv_nsec)) {
        return 0;
    }
    sec_diff = (long)(state_end_ts.tv_sec - now.tv_sec);
    nsec_diff = state_end_ts.tv_nsec - now.tv_nsec;
    if (nsec_diff > 0) {
        sec_diff += 1; /* Arrotondamento per eccesso ai secondi residui interi */
    }
    return (sec_diff > 0) ? (uint32_t)sec_diff : 0;
}

/* Visita in profondita' (DFS / Flood Fill) su griglia 4-connessa */
static int dfs_flood_fill(int r, int c, uint8_t visited[MAP_ROWS][MAP_COLUMNS]) {
    static const int dr[4] = {-1, 1, 0, 0};
    static const int dc[4] = {0, 0, -1, 1};
    int count = 1;
    int i;

    visited[r][c] = 1;
    for (i = 0; i < 4; i++) {
        int nr = r + dr[i];
        int nc = c + dc[i];
        if (nr >= 0 && nr < MAP_ROWS && nc >= 0 && nc < MAP_COLUMNS) {
            if (!map_walls[nr][nc] && !visited[nr][nc]) {
                count += dfs_flood_fill(nr, nc, visited);
            }
        }
    }
    return count;
}

static void generate_valid_map(void) {
    const int total_cells = MAP_ROWS * MAP_COLUMNS;
    const int min_reachable = (total_cells * 40 + 99) / 100; /* >= 40% */
    int attempts = 0;

    for (;;) {
        uint8_t visited[MAP_ROWS][MAP_COLUMNS];
        int free_cells[MAP_ROWS * MAP_COLUMNS][2];
        int free_count = 0;
        int r, c;
        int start_idx, reachable;

        attempts++;
        memset(visited, 0, sizeof(visited));

        for (r = 0; r < MAP_ROWS; r++) {
            for (c = 0; c < MAP_COLUMNS; c++) {
                map_owner_id[r][c] = 0;
                map_owner_sym[r][c] = CELL_EMPTY;
                if ((rand() % 100) < 20) {
                    map_walls[r][c] = 1;
                } else {
                    map_walls[r][c] = 0;
                    free_cells[free_count][0] = r;
                    free_cells[free_count][1] = c;
                    free_count++;
                }
            }
        }

        if (free_count < min_reachable) {
            continue;
        }

        start_idx = rand() % free_count;
        reachable = dfs_flood_fill(free_cells[start_idx][0],
                                   free_cells[start_idx][1],
                                   visited);

        if (reachable < min_reachable) {
            continue;
        }

        /* Converte in muri tutte le celle libere isolate non raggiunte dal Flood Fill */
        for (r = 0; r < MAP_ROWS; r++) {
            for (c = 0; c < MAP_COLUMNS; c++) {
                if (!map_walls[r][c] && !visited[r][c]) {
                    map_walls[r][c] = 1;
                }
            }
        }

        server_log("Generazione mappa %dx%d completata (tentativi=%d): %d/%d celle raggiungibili (%.1f%%)",
                   MAP_ROWS, MAP_COLUMNS, attempts, reachable, total_cells,
                   (100.0 * (double)reachable) / (double)total_cells);
        break;
    }
}

static void reveal_adjacent_walls_locked(ClientNode *client) {
    static const int dx[4] = {0, 0, -1, 1};
    static const int dy[4] = {-1, 1, 0, 0};
    int i;

    for (i = 0; i < 4; i++) {
        int nx = client->x + dx[i];
        int ny = client->y + dy[i];
        if (nx >= 0 && nx < MAP_COLUMNS && ny >= 0 && ny < MAP_ROWS) {
            if (map_walls[ny][nx]) {
                client->discovered_walls[ny][nx] = 1;
            }
        }
    }
}

static void format_local_map_locked(const ClientNode *client, const char *note, char *out_buf, size_t buf_sz) {
    size_t off = 0;
    int dy, dx;
    int n;

    n = snprintf(out_buf, buf_sz, "POS:%d,%d|SYM:%c|NOTE:%s\n", client->x, client->y, client->symbol, (note != NULL) ? note : "");
    if (n > 0 && (size_t)n < buf_sz) {
        off = (size_t)n;
    }

    for (dy = -LOCAL_RADIUS; dy <= LOCAL_RADIUS; dy++) {
        char row_str[LOCAL_SIZE + 2];
        int gy = client->y + dy;
        for (dx = -LOCAL_RADIUS; dx <= LOCAL_RADIUS; dx++) {
            int gx = client->x + dx;
            int col_idx = dx + LOCAL_RADIUS;
            if (gx < 0 || gx >= MAP_COLUMNS || gy < 0 || gy >= MAP_ROWS) {
                row_str[col_idx] = CELL_OUT_OF_BOUNDS;
            } else if (map_walls[gy][gx]) {
                /* Fog-of-War: mostra '~' solo se il giocatore ha realmente scoperto il muro */
                if (client->discovered_walls[gy][gx]) {
                    row_str[col_idx] = CELL_WALL;
                } else {
                    row_str[col_idx] = CELL_EMPTY;
                }
            } else if (map_owner_id[gy][gx] != 0) {
                row_str[col_idx] = map_owner_sym[gy][gx];
            } else {
                row_str[col_idx] = CELL_EMPTY;
            }
        }
        row_str[LOCAL_SIZE] = '\n';
        row_str[LOCAL_SIZE + 1] = '\0';

        if (off + LOCAL_SIZE + 1 < buf_sz) {
            memcpy(out_buf + off, row_str, LOCAL_SIZE + 1);
            off += LOCAL_SIZE + 1;
            out_buf[off] = '\0';
        }
    }
}

void game_init(int duration_sec, int broadcast_interval_sec) {
    srand((unsigned int)(time(NULL) ^ (time_t)getpid()));

    pthread_mutex_lock(&game_state_mutex);
    state_duration_sec = duration_sec;
    state_broadcast_sec = broadcast_interval_sec;
    state_game_over = 0;
    state_server_running = 1;
    clock_gettime(CLOCK_REALTIME, &state_end_ts);
    state_end_ts.tv_sec += (time_t)duration_sec;

    pthread_mutex_lock(&map_mutex);
    generate_valid_map();
    pthread_mutex_unlock(&map_mutex);

    pthread_mutex_unlock(&game_state_mutex);
}

void game_destroy(void) {
    pthread_mutex_destroy(&map_mutex);
    pthread_mutex_destroy(&game_state_mutex);
    pthread_cond_destroy(&timer_cond);
}

int game_get_broadcast_interval(void) {
    int val;
    pthread_mutex_lock(&game_state_mutex);
    val = state_broadcast_sec;
    pthread_mutex_unlock(&game_state_mutex);
    return val;
}

int game_is_running(void) {
    int running;
    pthread_mutex_lock(&game_state_mutex);
    running = state_server_running && !state_game_over;
    pthread_mutex_unlock(&game_state_mutex);
    return running;
}

int game_is_stopped_locked(void) {
    return (!state_server_running || state_game_over);
}

void game_get_end_timespec_locked(struct timespec *out_ts) {
    if (out_ts != NULL) {
        *out_ts = state_end_ts;
    }
}

void game_request_stop(void) {
    pthread_mutex_lock(&game_state_mutex);
    state_server_running = 0;
    pthread_cond_broadcast(&timer_cond);
    pthread_mutex_unlock(&game_state_mutex);
}

void game_get_client_status(ClientNode *client, uint32_t *out_owned, uint32_t *out_time_left) {
    pthread_mutex_lock(&game_state_mutex);
    if (out_time_left != NULL) {
        *out_time_left = compute_time_left_locked();
    }
    if (out_owned != NULL) {
        if (client != NULL) {
            pthread_mutex_lock(&map_mutex);
            *out_owned = client->owned_cells;
            pthread_mutex_unlock(&map_mutex);
        } else {
            *out_owned = 0;
        }
    }
    pthread_mutex_unlock(&game_state_mutex);
}

int game_login_and_spawn(ClientNode *client, const char *nickname,
                         char *ok_buf, size_t ok_sz,
                         char *local_buf, size_t local_sz,
                         uint32_t *out_owned, uint32_t *out_time_left,
                         char *err_buf, size_t err_sz) {
    int unowned_cells[MAP_ROWS * MAP_COLUMNS][2];
    int all_free_cells[MAP_ROWS * MAP_COLUMNS][2];
    int unowned_cnt = 0;
    int all_free_cnt = 0;
    int spawn_r, spawn_c;
    int r, c;
    uint32_t prev_id;

    /* Rispetto rigoroso della gerarchia: L1 -> L2 -> L3 */
    pthread_mutex_lock(&game_state_mutex);
    if (!state_server_running || state_game_over || compute_time_left_locked() == 0) {
        if (out_time_left != NULL) {
            *out_time_left = 0;
        }
        pthread_mutex_unlock(&game_state_mutex);
        snprintf(err_buf, err_sz, "La partita e' terminata");
        return -1;
    }

    pthread_mutex_lock(&list_mutex);
    if (client_list_is_nick_online_locked(nickname)) {
        uint32_t tl = compute_time_left_locked();
        pthread_mutex_unlock(&list_mutex);
        pthread_mutex_unlock(&game_state_mutex);
        if (out_time_left != NULL) {
            *out_time_left = tl;
        }
        snprintf(err_buf, err_sz, "Utente '%s' gia' connesso in partita", nickname);
        return -1;
    }

    pthread_mutex_lock(&map_mutex);

    for (r = 0; r < MAP_ROWS; r++) {
        for (c = 0; c < MAP_COLUMNS; c++) {
            if (!map_walls[r][c]) {
                all_free_cells[all_free_cnt][0] = r;
                all_free_cells[all_free_cnt][1] = c;
                all_free_cnt++;
                if (map_owner_id[r][c] == 0) {
                    unowned_cells[unowned_cnt][0] = r;
                    unowned_cells[unowned_cnt][1] = c;
                    unowned_cnt++;
                }
            }
        }
    }

    if (all_free_cnt == 0) {
        pthread_mutex_unlock(&map_mutex);
        pthread_mutex_unlock(&list_mutex);
        pthread_mutex_unlock(&game_state_mutex);
        snprintf(err_buf, err_sz, "Nessuna cella libera disponibile sulla mappa");
        return -1;
    }

    if (unowned_cnt > 0) {
        int pick = rand() % unowned_cnt;
        spawn_r = unowned_cells[pick][0];
        spawn_c = unowned_cells[pick][1];
    } else {
        int pick = rand() % all_free_cnt;
        spawn_r = all_free_cells[pick][0];
        spawn_c = all_free_cells[pick][1];
    }

    client->symbol = client_list_assign_symbol_locked(&client->player_id);
    snprintf(client->nickname, sizeof(client->nickname), "%s", nickname);
    memset(client->discovered_walls, 0, sizeof(client->discovered_walls));
    client->x = spawn_c;
    client->y = spawn_r;
    client->owned_cells = 1;
    client->authenticated = 1;
    client->broadcast_ready = 0;

    prev_id = map_owner_id[spawn_r][spawn_c];
    if (prev_id != 0 && prev_id != client->player_id) {
        ClientNode *prev_owner = client_list_find_by_id_locked(prev_id);
        if (prev_owner != NULL && prev_owner->owned_cells > 0) {
            prev_owner->owned_cells--;
        }
    }
    map_owner_id[spawn_r][spawn_c] = client->player_id;
    map_owner_sym[spawn_r][spawn_c] = client->symbol;

    reveal_adjacent_walls_locked(client);

    snprintf(ok_buf, ok_sz, "OK:%c", client->symbol);
    format_local_map_locked(client, "Ingresso in partita! Esplora e conquista.",
                            local_buf, local_sz);

    if (out_owned != NULL) {
        *out_owned = client->owned_cells;
    }
    if (out_time_left != NULL) {
        *out_time_left = compute_time_left_locked();
    }

    pthread_mutex_unlock(&map_mutex);
    pthread_mutex_unlock(&list_mutex);
    pthread_mutex_unlock(&game_state_mutex);

    return 0;
}

int game_process_move(ClientNode *client, char dir_char, char *local_buf, size_t local_sz, uint32_t *out_owned, uint32_t *out_time_left) {
    int dx = 0, dy = 0;
    int nx, ny;
    const char *note = "Mossa eseguita";
    char c = (char)toupper((unsigned char)dir_char);

    if (c == 'W') {
        dy = -1;
    } else if (c == 'S') {
        dy = 1;
    } else if (c == 'A') {
        dx = -1;
    } else if (c == 'D') {
        dx = 1;
    } else {
        return -2; /* Direzione non valida */
    }

    /* Gerarchia mutex: L1 -> L2 -> L3 */
    pthread_mutex_lock(&game_state_mutex);
    if (!state_server_running || state_game_over || compute_time_left_locked() == 0) {
        if (out_time_left != NULL) {
            *out_time_left = 0;
        }
        pthread_mutex_unlock(&game_state_mutex);
        return -1; /* Partita terminata */
    }

    pthread_mutex_lock(&list_mutex);
    pthread_mutex_lock(&map_mutex);

    nx = client->x + dx;
    ny = client->y + dy;

    if (nx < 0 || nx >= MAP_COLUMNS || ny < 0 || ny >= MAP_ROWS) {
        note = "Movimento bloccato: limite mappa";
    } else if (map_walls[ny][nx]) {
        client->discovered_walls[ny][nx] = 1;
        note = "Movimento bloccato: muro scoperto (~)";
    } else {
        uint32_t prev_id = map_owner_id[ny][nx];
        client->x = nx;
        client->y = ny;

        if (prev_id == 0) {
            map_owner_id[ny][nx] = client->player_id;
            map_owner_sym[ny][nx] = client->symbol;
            client->owned_cells++;
            note = "Cella libera conquistata!";
        } else if (prev_id != client->player_id) {
            ClientNode *prev_owner = client_list_find_by_id_locked(prev_id);
            if (prev_owner != NULL && prev_owner->owned_cells > 0) {
                prev_owner->owned_cells--;
            }
            map_owner_id[ny][nx] = client->player_id;
            map_owner_sym[ny][nx] = client->symbol;
            client->owned_cells++;
            note = "Conquista ribaltata! Cella sottratta.";
        } else {
            note = "Spostamento su cella gia' tua";
        }

        reveal_adjacent_walls_locked(client);
    }

    format_local_map_locked(client, note, local_buf, local_sz);

    if (out_owned != NULL) {
        *out_owned = client->owned_cells;
    }
    if (out_time_left != NULL) {
        *out_time_left = compute_time_left_locked();
    }

    pthread_mutex_unlock(&map_mutex);
    pthread_mutex_unlock(&list_mutex);
    pthread_mutex_unlock(&game_state_mutex);

    return 0;
}

int game_build_user_list(ClientNode *requester, char *out_buf, size_t buf_sz, uint32_t *out_owned, uint32_t *out_time_left) {
    size_t off = 0;
    int count = 0;
    ClientNode *curr;

    /* Gerarchia mutex: L1 -> L2 -> L3 */
    pthread_mutex_lock(&game_state_mutex);
    if (out_time_left != NULL) {
        *out_time_left = compute_time_left_locked();
    }

    pthread_mutex_lock(&list_mutex);
    pthread_mutex_lock(&map_mutex);

    if (out_owned != NULL) {
        *out_owned = (requester != NULL) ? requester->owned_cells : 0;
    }

    out_buf[0] = '\0';
    for (curr = client_list_get_head_locked(); curr != NULL; curr = curr->next) {
        if (curr->authenticated) {
            int n = snprintf(out_buf + off, buf_sz - off, "%s [%c] - celle: %u - pos: (%d,%d)\n", curr->nickname, curr->symbol, curr->owned_cells, curr->x, curr->y);
            count++;
            if (n < 0 || (size_t)n >= buf_sz - off) {
                off = buf_sz - 1;
                out_buf[off] = '\0';
                break;
            }
            off += (size_t)n;
        }
    }

    if (count == 0) {
        snprintf(out_buf, buf_sz, "Nessun giocatore attivo.\n");
    }

    pthread_mutex_unlock(&map_mutex);
    pthread_mutex_unlock(&list_mutex);
    pthread_mutex_unlock(&game_state_mutex);

    return 0;
}

void game_remove_client(ClientNode *client) {
    int r, c;
    if (client == NULL) {
        return;
    }

    /* Gerarchia mutex: L2 -> L3 */
    pthread_mutex_lock(&list_mutex);
    pthread_mutex_lock(&map_mutex);

    if (client->authenticated && client->player_id != 0) {
        for (r = 0; r < MAP_ROWS; r++) {
            for (c = 0; c < MAP_COLUMNS; c++) {
                if (map_owner_id[r][c] == client->player_id) {
                    map_owner_id[r][c] = 0;
                    map_owner_sym[r][c] = CELL_EMPTY;
                }
            }
        }
        client->owned_cells = 0;
        client->authenticated = 0;
        client->broadcast_ready = 0;
    }

    client_list_unlink_locked(client);

    pthread_mutex_unlock(&map_mutex);
    pthread_mutex_unlock(&list_mutex);
}

static int compare_scores_desc(const void *a, const void *b) {
    const ScoreEntry *sa = (const ScoreEntry *)a;
    const ScoreEntry *sb = (const ScoreEntry *)b;
    if (sb->owned_cells > sa->owned_cells) {
        return 1;
    }
    if (sb->owned_cells < sa->owned_cells) {
        return -1;
    }
    return strcmp(sa->nickname, sb->nickname);
}

int game_prepare_broadcast_snapshot(int force_check_only_timeout, char *out_payload, size_t payload_sz, char *out_log_summary, size_t log_sz, uint32_t *out_time_left, int *out_is_gameover, BroadcastTarget **out_targets, size_t *out_target_count) {
    uint32_t tl;
    int is_over = 0;
    ClientNode *curr;
    size_t auth_count = 0;
    BroadcastTarget *targets = NULL;
    ScoreEntry *scores = NULL;

    *out_targets = NULL;
    *out_target_count = 0;
    if (out_log_summary != NULL && log_sz > 0) {
        out_log_summary[0] = '\0';
    }

    /* Gerarchia mutex: L1 -> L2 -> L3 */
    pthread_mutex_lock(&game_state_mutex);
    if (!state_server_running || state_game_over) {
        pthread_mutex_unlock(&game_state_mutex);
        return -1;
    }

    tl = compute_time_left_locked();
    if (tl == 0) {
        state_game_over = 1;
        is_over = 1;
    } else if (force_check_only_timeout) {
        /* Non ancora scaduto e non e' ancora il tick di broadcast */
        pthread_mutex_unlock(&game_state_mutex);
        return 1;
    }

    *out_time_left = tl;
    *out_is_gameover = is_over;

    pthread_mutex_lock(&list_mutex);
    pthread_mutex_lock(&map_mutex);

    for (curr = client_list_get_head_locked(); curr != NULL; curr = curr->next) {
        if (curr->authenticated && curr->broadcast_ready) {
            auth_count++;
        }
    }

    if (auth_count > 0) {
        targets = (BroadcastTarget *)malloc(auth_count * sizeof(BroadcastTarget));
        scores = (ScoreEntry *)malloc(auth_count * sizeof(ScoreEntry));
        if (targets != NULL && scores != NULL) {
            size_t idx = 0;
            for (curr = client_list_get_head_locked(); curr != NULL; curr = curr->next) {
                if (curr->authenticated && curr->broadcast_ready) {
                    client_node_ref_locked(curr);
                    targets[idx].node = curr;
                    targets[idx].owned_cells = curr->owned_cells;

                    snprintf(scores[idx].nickname, sizeof(scores[idx].nickname), "%s", curr->nickname);
                    scores[idx].symbol = curr->symbol;
                    scores[idx].owned_cells = curr->owned_cells;
                    scores[idx].x = curr->x;
                    scores[idx].y = curr->y;
                    idx++;
                }
            }
            *out_targets = targets;
            *out_target_count = idx;
        } else {
            free(targets);
            free(scores);
            targets = NULL;
            scores = NULL;
            auth_count = 0;
        }
    }

    if (is_over) {
        /* Costruzione classifica finale MSG_GAMEOVER */
        size_t off = 0;
        int n;

        if (auth_count == 0 || scores == NULL) {
            snprintf(out_payload, payload_sz, "=== PARTITA TERMINATA ===\nNessun giocatore attivo al termine della partita.\n");
            if (out_log_summary != NULL && log_sz > 0) {
                snprintf(out_log_summary, log_sz, "Fine partita per timeout: nessun giocatore attivo");
            }
        } else {
            uint32_t top_score;
            size_t winners_cnt = 0;
            size_t i;

            qsort(scores, auth_count, sizeof(ScoreEntry), compare_scores_desc);
            top_score = scores[0].owned_cells;
            for (i = 0; i < auth_count; i++) {
                if (scores[i].owned_cells == top_score) {
                    winners_cnt++;
                }
            }

            if (winners_cnt == 1) {
                n = snprintf(out_payload + off, payload_sz - off, "VINCITORE: %s (%c) con %u celle conquistate!\n\n" "CLASSIFICA FINALE:\n", scores[0].nickname, scores[0].symbol, top_score);
                if (out_log_summary != NULL && log_sz > 0) {
                    snprintf(out_log_summary, log_sz, "Fine partita per timeout — Vincitore: %s (%c) con %u celle", scores[0].nickname, scores[0].symbol, top_score);
                }
            } else {
                size_t w;
                n = snprintf(out_payload + off, payload_sz - off, "PAREGGIO (%u celle) tra: ", top_score);
                if (n > 0 && (size_t)n < payload_sz - off) {
                    off += (size_t)n;
                }
                for (w = 0; w < winners_cnt; w++) {
                    n = snprintf(out_payload + off, payload_sz - off, "%s%s (%c)", (w > 0) ? ", " : "", scores[w].nickname, scores[w].symbol);
                    if (n > 0 && (size_t)n < payload_sz - off) {
                        off += (size_t)n;
                    }
                }
                n = snprintf(out_payload + off, payload_sz - off, "\n\nCLASSIFICA FINALE:\n");
                if (out_log_summary != NULL && log_sz > 0) {
                    snprintf(out_log_summary, log_sz, "Fine partita per timeout — Pareggio a %u celle tra %zu giocatori", top_score, winners_cnt);
                }
            }
            if (n > 0 && (size_t)n < payload_sz - off) {
                off += (size_t)n;
            }

            for (i = 0; i < auth_count; i++) {
                n = snprintf(out_payload + off, payload_sz - off, "  %zu) %s [%c] — %u celle\n", i + 1, scores[i].nickname, scores[i].symbol, scores[i].owned_cells);
                if (n < 0 || (size_t)n >= payload_sz - off) {
                    break;
                }
                off += (size_t)n;
            }
        }
    } else {
        /* Costruzione MSG_GLOBAL_MAP: griglia 20x20 SENZA muri + posizioni correnti */
        size_t off = 0;
        int r, c, n;
        size_t i;

        for (r = 0; r < MAP_ROWS; r++) {
            if (off + MAP_COLUMNS + 1 >= payload_sz) {
                break;
            }
            for (c = 0; c < MAP_COLUMNS; c++) {
                if (map_owner_id[r][c] != 0) {
                    out_payload[off++] = map_owner_sym[r][c];
                } else {
                    /* Muri nascosti nella mappa globale! */
                    out_payload[off++] = CELL_EMPTY;
                }
            }
            out_payload[off++] = '\n';
        }
        out_payload[off] = '\0';

        n = snprintf(out_payload + off, payload_sz - off, "PLAYERS\n");
        if (n > 0 && (size_t)n < payload_sz - off) {
            off += (size_t)n;
        }

        if (scores != NULL && auth_count > 0) {
            qsort(scores, auth_count, sizeof(ScoreEntry), compare_scores_desc);
            for (i = 0; i < auth_count; i++) {
                n = snprintf(out_payload + off, payload_sz - off, "%s(%c):%d,%d [%u celle]\n", scores[i].nickname, scores[i].symbol, scores[i].x, scores[i].y, scores[i].owned_cells);
                if (n < 0 || (size_t)n >= payload_sz - off) {
                    break;
                }
                off += (size_t)n;
            }
        }
    }

    free(scores);

    pthread_mutex_unlock(&map_mutex);
    pthread_mutex_unlock(&list_mutex);
    pthread_mutex_unlock(&game_state_mutex);

    return 0;
}
