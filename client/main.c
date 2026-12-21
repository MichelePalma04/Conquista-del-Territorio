#define _POSIX_C_SOURCE 200809L

#include "protocol.h"
#include "ui.h"

#include <ctype.h>
#include <errno.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

static int connect_to_server(const char *host, const char *port_str) {
    struct addrinfo hints;
    struct addrinfo *result = NULL;
    struct addrinfo *rp;
    int sockfd = -1;
    int err;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;     /* Supporta IPv4/IPv6 e risoluzione DNS */
    hints.ai_socktype = SOCK_STREAM; /* Socket TCP */

    err = getaddrinfo(host, port_str, &hints, &result);
    if (err != 0) {
        fprintf(stderr, "Errore getaddrinfo(%s, %s): %s\n", host, port_str, gai_strerror(err));
        return -1;
    }

    for (rp = result; rp != NULL; rp = rp->ai_next) {
        sockfd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (sockfd < 0) {
            continue;
        }
        if (connect(sockfd, rp->ai_addr, rp->ai_addrlen) == 0) {
            break; /* Connessione stabilita */
        }
        close(sockfd);
        sockfd = -1;
    }

    freeaddrinfo(result);
    return sockfd;
}

static int read_trimmed_line(const char *prompt, char *buf, size_t buf_sz) {
    size_t len;

    printf("%s", prompt);
    fflush(stdout);

    if (fgets(buf, (int)buf_sz, stdin) == NULL) {
        return -1;
    }

    /* Se l'input supera buf_sz - 1 caratteri, svuota i byte residui su stdin */
    if (strchr(buf, '\n') == NULL) {
        int ch;
        while ((ch = getchar()) != '\n' && ch != EOF) {
        }
    }

    len = strlen(buf);
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) {
        buf[--len] = '\0';
    }
    return 0;
}

/* Fase 1: Menu testuale in modalita' canonica per Registrazione / Login */
static int authentication_loop(int sockfd, ClientUIState *ui_state) {
    for (;;) {
        char choice_buf[32];
        char nick[MAX_LEN_NICKNAME];
        char pass[MAX_LEN_PASSWORD];
        char creds[MAX_LEN_NICKNAME + MAX_LEN_PASSWORD+ 4];
        PacketHeader hdr;
        char payload[MAX_LEN_PAYLOAD];
        uint32_t msg_type;
        int rc;

        if (ui_interrupted) {
            return -1;
        }

        printf("\n==================================================\n");
        printf("   CONQUISTA DEL TERRITORIO - Menu Autenticazione\n");
        printf("==================================================\n");
        printf("  1) Registrati (nuovo account)\n");
        printf("  2) Login (accedi alla partita)\n");
        printf("  3) Esci\n");
        printf("--------------------------------------------------\n");

        if (read_trimmed_line("Seleziona un'opzione [1-3]: ", choice_buf, sizeof(choice_buf)) < 0) {
            (void)send_packet(sockfd, MSG_LOGOUT, 0, 0, NULL, 0);
            return -1;
        }

        if (strcmp(choice_buf, "3") == 0) {
            (void)send_packet(sockfd, MSG_LOGOUT, 0, 0, NULL, 0);
            printf("Disconnessione completata.\n");
            return -1;
        }

        if (strcmp(choice_buf, "1") != 0 && strcmp(choice_buf, "2") != 0) {
            printf("[!] Scelta non valida. Inserisci 1, 2 oppure 3.\n");
            continue;
        }

        if (read_trimmed_line("Nickname: ", nick, sizeof(nick)) < 0) {
            return -1;
        }
        if (read_trimmed_line("Password: ", pass, sizeof(pass)) < 0) {
            return -1;
        }

        if (nick[0] == '\0' || pass[0] == '\0' || strchr(nick, ':') != NULL || strchr(nick, ' ') != NULL) {
            printf("[!] Nickname e password non possono essere vuoti (nessuno spazio o ':' nel nickname).\n");
            continue;
        }

        snprintf(creds, sizeof(creds), "%s:%s", nick, pass);
        msg_type = (strcmp(choice_buf, "1") == 0) ? MSG_REGISTER : MSG_LOGIN;

        if (send_packet(sockfd, msg_type, 0, 0, creds, (uint32_t)strlen(creds)) < 0) {
            fprintf(stderr, "Errore di rete durante l'invio delle credenziali.\n");
            return -1;
        }

        rc = recv_packet(sockfd, &hdr, payload, sizeof(payload));
        if (rc <= 0) {
            fprintf(stderr, "Connessione chiusa dal server.\n");
            return -1;
        }

        if (msg_type == MSG_REGISTER) {
            if (hdr.type == MSG_OK) {
                printf("[OK] %s\n", payload);
            } else if (hdr.type == MSG_ERR) {
                printf("[ERRORE] %s\n", payload);
            } else if (hdr.type == MSG_GAMEOVER) {
                printf("\n%s\n", payload);
                return -1;
            }
        } else {
            /* MSG_LOGIN */
            if (hdr.type == MSG_OK) {
                char assigned_sym = '?';
                if (strncmp(payload, "OK:", 3) == 0 && payload[3] != '\0') {
                    assigned_sym = payload[3];
                }
                ui_state_init(ui_state, nick, assigned_sym, hdr.owned_cells, hdr.time_left);
                return 0; /* Autenticazione completata: passa alla Fase 2 */
            } else if (hdr.type == MSG_ERR) {
                printf("[ERRORE LOGIN] %s\n", payload);
            } else if (hdr.type == MSG_GAMEOVER) {
                printf("\n%s\n", payload);
                return -1;
            }
        }
    }
}

/* Consuma eventuali sequenze di escape ANSI (es. frecce direzionali) senza bloccare */
static char read_and_translate_key(void) {
    char ch = '\0';
    ssize_t n = read(STDIN_FILENO, &ch, 1);

    if (n <= 0) {
        return '\0';
    }

    if (ch == '\033') {
        fd_set esc_set;
        struct timeval tv;
        FD_ZERO(&esc_set);
        FD_SET(STDIN_FILENO, &esc_set);
        tv.tv_sec = 0;
        tv.tv_usec = 10000;

        if (select(STDIN_FILENO + 1, &esc_set, NULL, NULL, &tv) > 0) {
            char seq1 = '\0';
            if (read(STDIN_FILENO, &seq1, 1) == 1 && seq1 == '[') {
                FD_ZERO(&esc_set);
                FD_SET(STDIN_FILENO, &esc_set);
                tv.tv_sec = 0;
                tv.tv_usec = 10000;
                if (select(STDIN_FILENO + 1, &esc_set, NULL, NULL, &tv) > 0) {
                    char seq2 = '\0';
                    if (read(STDIN_FILENO, &seq2, 1) == 1) {
                        if (seq2 == 'A') return 'W';
                        if (seq2 == 'B') return 'S';
                        if (seq2 == 'C') return 'D';
                        if (seq2 == 'D') return 'A';
                    }
                }
            }
        }
        return '\x1b'; /* Escape isolato o sequenza non mappata: ignora */
    }

    return ch;
}

/* Fase 2: Ciclo event-driven in tempo reale con select() e terminale in modalita' RAW */
static void realtime_game_loop(int sockfd, ClientUIState *ui_state) {
    if (enable_raw_mode() < 0) {
        fprintf(stderr, "Avviso: impossibile attivare la modalita' RAW sul terminale.\n");
    }

    while (!ui_interrupted) {
        fd_set rset;
        int maxfd;
        int ready;

        /* Reinizializzazione obbligatoria di fd_set ad ogni iterazione di select() */
        FD_ZERO(&rset);
        FD_SET(STDIN_FILENO, &rset);
        FD_SET(sockfd, &rset);
        maxfd = (sockfd > STDIN_FILENO) ? sockfd : STDIN_FILENO;

        ready = select(maxfd + 1, &rset, NULL, NULL, NULL);
        if (ready < 0) {
            if (errno == EINTR) {
                if (ui_interrupted) {
                    break;
                }
                continue;
            }
            restore_terminal();
            fprintf(stderr, "Errore select(): %s\n", strerror(errno));
            break;
        }

        /* Input istantaneo da tastiera */
        if (FD_ISSET(STDIN_FILENO, &rset)) {
            char key = read_and_translate_key();
            char upper_key;

            if (key == '\0' || key == '\x03' || key == '\x04') {
                /* EOF o Ctrl+C / Ctrl+D */
                (void)send_packet(sockfd, MSG_LOGOUT, 0, 0, NULL, 0);
                restore_terminal();
                printf("\nDisconnessione dal server.\n");
                return;
            }

            upper_key = (char)toupper((unsigned char)key);
            if (upper_key == 'W' || upper_key == 'A' || upper_key == 'S' || upper_key == 'D') {
                if (send_packet(sockfd, MSG_MOVE, 0, 0, &upper_key, 1) < 0) {
                    restore_terminal();
                    fprintf(stderr, "\nErrore invio comando di movimento al server.\n");
                    return;
                }
            } else if (upper_key == 'U') {
                if (send_packet(sockfd, MSG_LIST_USERS, 0, 0, NULL, 0) < 0) {
                    restore_terminal();
                    fprintf(stderr, "\nErrore richiesta lista utenti.\n");
                    return;
                }
            } else if (upper_key == 'Q') {
                (void)send_packet(sockfd, MSG_LOGOUT, 0, 0, NULL, 0);
                restore_terminal();
                printf("\nLogout effettuato. Arrivederci!\n");
                return;
            }
        }

        /* Pacchetti asincroni o risposte dal server */
        if (FD_ISSET(sockfd, &rset)) {
            PacketHeader hdr;
            char payload[MAX_LEN_PAYLOAD];
            int rc = recv_packet(sockfd, &hdr, payload, sizeof(payload));

            if (rc == 0) {
                restore_terminal();
                printf("\nIl server ha chiuso la connessione.\n");
                return;
            }
            if (rc < 0) {
                restore_terminal();
                fprintf(stderr, "\nErrore di comunicazione con il server.\n");
                return;
            }

            if (hdr.type == MSG_LOCAL_MAP) {
                ui_update_local_map(ui_state, hdr.owned_cells, hdr.time_left, payload);
                ui_render(ui_state);
            } else if (hdr.type == MSG_GLOBAL_MAP) {
                ui_update_global_map(ui_state, hdr.owned_cells, hdr.time_left, payload);
                ui_render(ui_state);
            } else if (hdr.type == MSG_USER_LIST) {
                ui_update_user_list(ui_state, hdr.owned_cells, hdr.time_left, payload);
                ui_render(ui_state);
            } else if (hdr.type == MSG_ERR) {
                ui_update_status(ui_state, hdr.owned_cells, hdr.time_left, payload);
                ui_render(ui_state);
            } else if (hdr.type == MSG_GAMEOVER) {
                ui_render_gameover(ui_state, hdr.owned_cells, payload);
                return;
            }
        }
    }

    if (ui_interrupted) {
        (void)send_packet(sockfd, MSG_LOGOUT, 0, 0, NULL, 0);
        restore_terminal();
        printf("\nInterruzione su segnale: terminale ripristinato e connessione chiusa.\n");
    }
}

int main(int argc, char *argv[]) {
    const char *host;
    const char *port_str;
    char *endptr = NULL;
    long port_num;
    int sockfd;
    ClientUIState ui_state;

    if (argc != 3) {
        fprintf(stderr, "Uso: %s <host_o_IP> <porta>\n", argv[0]);
        fprintf(stderr, "Esempio: %s 127.0.0.1 8080\n", argv[0]);
        return EXIT_FAILURE;
    }

    host = argv[1];
    port_str = argv[2];
    errno = 0;
    port_num = strtol(port_str, &endptr, 10);
    if (errno != 0 || *endptr != '\0' || port_num < 1 || port_num > 65535) {
        fprintf(stderr, "Errore: porta '%s' non valida (atteso valore tra 1 e 65535).\n", port_str);
        return EXIT_FAILURE;
    }

    if (ui_setup_signals() < 0) {
        perror("Errore configurazione segnali");
        return EXIT_FAILURE;
    }

    printf("Connessione a %s:%s in corso...\n", host, port_str);
    sockfd = connect_to_server(host, port_str);
    if (sockfd < 0) {
        fprintf(stderr, "Impossibile collegarsi al server %s:%s.\n", host, port_str);
        return EXIT_FAILURE;
    }
    printf("Connesso al server %s:%s!\n", host, port_str);

    if (authentication_loop(sockfd, &ui_state) == 0) {
        realtime_game_loop(sockfd, &ui_state);
    }

    restore_terminal();
    close(sockfd);
    return EXIT_SUCCESS;
}
