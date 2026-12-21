#ifndef CLIENT_UI_H
#define CLIENT_UI_H

#include "protocol.h"
#include <signal.h>
#include <stdint.h>

typedef struct {
    char nickname[MAX_LEN_NICKNAME];
    char symbol;
    int pos_x;
    int pos_y;
    uint32_t owned_cells;
    uint32_t time_left;
    char local_grid[LOCAL_SIZE][LOCAL_SIZE + 1];
    int has_local_map;
    char global_grid[MAP_ROWS][MAP_COLUMNS + 1];
    int has_global_map;
    char players_info[1536];
    char user_list_info[1536];
    int show_user_list;
    char status_note[256];
} ClientUIState;

extern volatile sig_atomic_t ui_interrupted;

int ui_setup_signals(void);
int enable_raw_mode(void);
void restore_terminal(void);

void ui_state_init(ClientUIState *st, const char *nickname, char symbol, uint32_t owned_cells, uint32_t time_left);

void ui_update_local_map(ClientUIState *st, uint32_t owned_cells, uint32_t time_left, const char *payload);
void ui_update_global_map(ClientUIState *st, uint32_t owned_cells, uint32_t time_left, const char *payload);
void ui_update_user_list(ClientUIState *st, uint32_t owned_cells, uint32_t time_left, const char *payload);
void ui_update_status(ClientUIState *st, uint32_t owned_cells, uint32_t time_left, const char *msg);

void ui_render(const ClientUIState *st);
void ui_render_gameover(const ClientUIState *st, uint32_t final_owned, const char *payload);

#endif
