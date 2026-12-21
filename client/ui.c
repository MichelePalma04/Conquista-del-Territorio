#include "ui.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

volatile sig_atomic_t ui_interrupted = 0;

static struct termios orig_termios;
static volatile sig_atomic_t raw_mode_active = 0;
static volatile sig_atomic_t stdin_is_tty = 0;
static int atexit_registered = 0;

void restore_terminal(void) {
    if (raw_mode_active && stdin_is_tty) {
        (void)tcsetattr(STDIN_FILENO, TCSAFLUSH, &orig_termios);
        raw_mode_active = 0;
    }
}

static void client_signal_handler(int sig) {
    int saved_errno = errno;
    ui_interrupted = sig;
    if (raw_mode_active && stdin_is_tty) {
        (void)tcsetattr(STDIN_FILENO, TCSAFLUSH, &orig_termios);
        raw_mode_active = 0;
    }
    errno = saved_errno;
}

int ui_setup_signals(void) {
    struct sigaction sa_ign;
    struct sigaction sa_int;

    memset(&sa_ign, 0, sizeof(sa_ign));
    sa_ign.sa_handler = SIG_IGN;
    sigemptyset(&sa_ign.sa_mask);
    if (sigaction(SIGPIPE, &sa_ign, NULL) < 0) {
        return -1;
    }

    memset(&sa_int, 0, sizeof(sa_int));
    sa_int.sa_handler = client_signal_handler;
    sigemptyset(&sa_int.sa_mask);
    sa_int.sa_flags = 0; /* Interrompe select() e read() immediatamente */
    if (sigaction(SIGINT, &sa_int, NULL) < 0) {
        return -1;
    }
    if (sigaction(SIGTERM, &sa_int, NULL) < 0) {
        return -1;
    }

    return 0;
}

int enable_raw_mode(void) {
    struct termios raw;

    stdin_is_tty = isatty(STDIN_FILENO);
    if (!stdin_is_tty) {
        return 0;
    }

    if (tcgetattr(STDIN_FILENO, &orig_termios) < 0) {
        return -1;
    }

    if (!atexit_registered) {
        if (atexit(restore_terminal) == 0) {
            atexit_registered = 1;
        }
    }

    raw = orig_termios;
    raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;

    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) < 0) {
        return -1;
    }

    raw_mode_active = 1;
    return 0;
}

void ui_state_init(ClientUIState *st, const char *nickname, char symbol, uint32_t owned_cells, uint32_t time_left) {
    int r, c;

    memset(st, 0, sizeof(*st));
    snprintf(st->nickname, sizeof(st->nickname), "%s", nickname);
    st->symbol = symbol;
    st->pos_x = -1;
    st->pos_y = -1;
    st->owned_cells = owned_cells;
    st->time_left = time_left;

    for (r = 0; r < LOCAL_SIZE; r++) {
        for (c = 0; c < LOCAL_SIZE; c++) {
            st->local_grid[r][c] = CELL_EMPTY;
        }
        st->local_grid[r][LOCAL_SIZE] = '\0';
    }

    for (r = 0; r < MAP_ROWS; r++) {
        for (c = 0; c < MAP_COLUMNS; c++) {
            st->global_grid[r][c] = CELL_EMPTY;
        }
        st->global_grid[r][MAP_COLUMNS] = '\0';
    }

    snprintf(st->status_note, sizeof(st->status_note), "Connesso in partita.");
}

void ui_update_local_map(ClientUIState *st, uint32_t owned_cells, uint32_t time_left, const char *payload) {
    const char *line_end;
    const char *grid_ptr;
    int r;

    st->owned_cells = owned_cells;
    st->time_left = time_left;

    if (payload == NULL) {
        return;
    }

    line_end = strchr(payload, '\n');
    if (line_end != NULL && strncmp(payload, "POS:", 4) == 0) {
        char header_line[256];
        size_t hlen = (size_t)(line_end - payload);
        char *sym_tag;
        char *note_tag;

        if (hlen >= sizeof(header_line)) {
            hlen = sizeof(header_line) - 1;
        }
        memcpy(header_line, payload, hlen);
        header_line[hlen] = '\0';

        (void)sscanf(header_line, "POS:%d,%d", &st->pos_x, &st->pos_y);

        sym_tag = strstr(header_line, "|SYM:");
        if (sym_tag != NULL && sym_tag[5] != '\0') {
            st->symbol = sym_tag[5];
        }

        note_tag = strstr(header_line, "|NOTE:");
        if (note_tag != NULL) {
            snprintf(st->status_note, sizeof(st->status_note), "%s", note_tag + 6);
        }

        grid_ptr = line_end + 1;
    } else {
        grid_ptr = payload;
    }

    for (r = 0; r < LOCAL_SIZE; r++) {
        int c;
        for (c = 0; c < LOCAL_SIZE; c++) {
            if (*grid_ptr == '\0' || *grid_ptr == '\n') {
                st->local_grid[r][c] = CELL_OUT_OF_BOUNDS;
            } else {
                st->local_grid[r][c] = *grid_ptr++;
            }
        }
        st->local_grid[r][LOCAL_SIZE] = '\0';
        while (*grid_ptr != '\0' && *grid_ptr != '\n') {
            grid_ptr++;
        }
        if (*grid_ptr == '\n') {
            grid_ptr++;
        }
    }

    st->has_local_map = 1;
}

void ui_update_global_map(ClientUIState *st, uint32_t owned_cells, uint32_t time_left, const char *payload) {
    const char *ptr = payload;
    int r;

    st->owned_cells = owned_cells;
    st->time_left = time_left;

    if (payload == NULL) {
        return;
    }

    for (r = 0; r < MAP_ROWS; r++) {
        int c;
        for (c = 0; c < MAP_COLUMNS; c++) {
            if (*ptr == '\0' || *ptr == '\n') {
                st->global_grid[r][c] = CELL_EMPTY;
            } else {
                st->global_grid[r][c] = *ptr++;
            }
        }
        st->global_grid[r][MAP_COLUMNS] = '\0';
        while (*ptr != '\0' && *ptr != '\n') {
            ptr++;
        }
        if (*ptr == '\n') {
            ptr++;
        }
    }

    if (strncmp(ptr, "PLAYERS\n", 8) == 0) {
        ptr += 8;
    }
    snprintf(st->players_info, sizeof(st->players_info), "%s", ptr);
    st->has_global_map = 1;
}

void ui_update_user_list(ClientUIState *st, uint32_t owned_cells, uint32_t time_left, const char *payload) {
    st->owned_cells = owned_cells;
    st->time_left = time_left;
    snprintf(st->user_list_info, sizeof(st->user_list_info), "%s",
             (payload != NULL) ? payload : "");
    st->show_user_list = 1;
    snprintf(st->status_note, sizeof(st->status_note),
             "Elenco utenti connessi aggiornato.");
}

void ui_update_status(ClientUIState *st, uint32_t owned_cells, uint32_t time_left, const char *msg) {
    st->owned_cells = owned_cells;
    st->time_left = time_left;
    if (msg != NULL) {
        snprintf(st->status_note, sizeof(st->status_note), "%s", msg);
    }
}

static void print_colored_cell(char ch, char self_sym, int is_center) {
    if (is_center) {
        /* Evidenzia la posizione corrente del giocatore */
        printf("\033[1;30;42m%c\033[0m", ch);
    } else if (ch == CELL_WALL) {
        printf("\033[1;31m#\033[0m");
    } else if (ch == self_sym && self_sym != '\0') {
        printf("\033[1;32m%c\033[0m", ch);
    } else if (ch != CELL_EMPTY && ch != CELL_OUT_OF_BOUNDS) {
        printf("\033[1;33m%c\033[0m", ch);
    } else {
        putchar(ch);
    }
}

void ui_render(const ClientUIState *st) {
    uint32_t mins = st->time_left / 60;
    uint32_t secs = st->time_left % 60;
    int row;

    /* Pulizia schermo ANSI */
    printf("\033[2J\033[H");

    printf("================================================================================\n");
    printf(" CONQUISTA DEL TERRITORIO | Utente: %-12s [%c] | Pos: (%2d,%2d)\n",
           st->nickname, st->symbol, st->pos_x, st->pos_y);
    printf(" Celle possedute: %-7u | Tempo residuo: %02u:%02u (%3us)\n",
           st->owned_cells, mins, secs, st->time_left);
    printf("================================================================================\n");

    printf(" MAPPA LOCALE (5x5 Fog-of-War)      | MAPPA GLOBALE (%dx%d Proprieta' Pubblica)\n",
           MAP_ROWS, MAP_COLUMNS);
    printf("------------------------------------+-------------------------------------------\n");

    for (row = 0; row < MAP_ROWS; row++) {
        /* Colonna sinistra: Mappa locale 5x5 + Legenda + Evento */
        if (row == 0) {
            printf("       +-----------+                | ");
        } else if (row >= 1 && row <= LOCAL_SIZE) {
            int lr = row - 1;
            int lc;
            printf("       | ");
            for (lc = 0; lc < LOCAL_SIZE; lc++) {
                int is_center = (lr == LOCAL_RADIUS && lc == LOCAL_RADIUS);
                print_colored_cell(st->local_grid[lr][lc], st->symbol, is_center);
                putchar(' ');
            }
            printf("|                | ");
        } else if (row == LOCAL_SIZE + 1) {
            printf("       +-----------+                | ");
        } else if (row == 8) {
            printf(" Legenda Mappa Locale:              | ");
        } else if (row == 9) {
            printf("   [%c] Tua posizione corrente       | ", st->symbol);
        } else if (row == 10) {
            printf("   %c   Tua cella conquistata        | ", st->symbol);
        } else if (row == 11) {
            printf("   A-Z Cella di altro giocatore     | ");
        } else if (row == 12) {
            printf("   ~   Muro scoperto (privato)      | ");
        } else if (row == 13) {
            printf("   ' '   Cella libera / inesplorata   | ");
        } else if (row == 14) {
            printf("   @ Fuori dai bordi mappa        | ");
        } else if (row == 16) {
            printf(" Ultimo evento:                     | ");
        } else if (row == 17) {
            printf("  %-33.33s | ", st->status_note);
        } else if (row == 18 && strlen(st->status_note) > 33) {
            printf("  %-33.33s | ", st->status_note + 33);
        } else {
            printf("                                    | ");
        }

        /* Colonna destra: Mappa globale 20x20 */
        if (!st->has_global_map) {
            if (row == 9) {
                printf("  (In attesa del broadcast periodico dal server...)");
            }
        } else {
            int gc;
            putchar(' ');
            for (gc = 0; gc < MAP_COLUMNS; gc++) {
                char gch = st->global_grid[row][gc];
                int is_self_pos = (row == st->pos_y && gc == st->pos_x);
                print_colored_cell(gch, st->symbol, is_self_pos);
                putchar(' ');
            }
        }
        putchar('\n');
    }

    printf("------------------------------------+-------------------------------------------\n");

    if (st->has_global_map && st->players_info[0] != '\0') {
        const char *p = st->players_info;
        int shown = 0;
        printf(" Posizioni giocatori (ultimo broadcast globale):\n");
        while (*p != '\0' && shown < 5) {
            const char *nl = strchr(p, '\n');
            size_t len = (nl != NULL) ? (size_t)(nl - p) : strlen(p);
            if (len > 0) {
                printf("   * %.*s\n", (int)len, p);
                shown++;
            }
            if (nl == NULL) {
                break;
            }
            p = nl + 1;
        }
    }

    if (st->show_user_list && st->user_list_info[0] != '\0') {
        const char *p = st->user_list_info;
        int shown = 0;
        printf("--------------------------------------------------------------------------------\n");
        printf(" Utenti attivi connessi (richiesta [U]):\n");
        while (*p != '\0' && shown < 8) {
            const char *nl = strchr(p, '\n');
            size_t len = (nl != NULL) ? (size_t)(nl - p) : strlen(p);
            if (len > 0) {
                printf("   - %.*s\n", (int)len, p);
                shown++;
            }
            if (nl == NULL) {
                break;
            }
            p = nl + 1;
        }
    }

    printf("================================================================================\n");
    printf(" COMANDI: [W/A/S/D] Muovi  |  [U] Lista utenti connessi  |  [Q] Disconnetti\n");
    printf("================================================================================\n");
    fflush(stdout);
}

void ui_render_gameover(const ClientUIState *st, uint32_t final_owned, const char *payload) {
    restore_terminal();
    printf("\033[2J\033[H");
    printf("================================================================================\n");
    printf("                    CONQUISTA DEL TERRITORIO - FINE PARTITA                     \n");
    printf("================================================================================\n");
    printf(" Giocatore: %s [%c]  |  Tue celle finali: %u\n",
           st->nickname, st->symbol, final_owned);
    printf("--------------------------------------------------------------------------------\n\n");
    if (payload != NULL && payload[0] != '\0') {
        printf("%s\n", payload);
    }
    printf("================================================================================\n");
    fflush(stdout);
}
