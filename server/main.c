#include "client_list.h"
#include "game.h"
#include "protocol.h"
#include "storage.h"
#include "worker.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define DEFAULT_PORT            8080
#define DEFAULT_DURATION_SEC    180
#define DEFAULT_BROADCAST_T_SEC 5

static volatile sig_atomic_t server_running = 1;
static volatile sig_atomic_t last_signal = 0;
static volatile sig_atomic_t listen_fd = -1;

static void termination_signal_handler(int sig) {
    int saved_errno = errno;
    server_running = 0;
    last_signal = sig;
    if (listen_fd >= 0) {
        (void)shutdown((int)listen_fd, SHUT_RDWR);
    }
    errno = saved_errno;
}

static int parse_positive_int(const char *str, int min_val, int max_val, int *out_val) {
    char *endptr = NULL;
    long val;

    if (str == NULL || *str == '\0') {
        return -1;
    }
    errno = 0;
    val = strtol(str, &endptr, 10);
    if (errno != 0 || *endptr != '\0' || val < (long)min_val || val > (long)max_val) {
        return -1;
    }
    *out_val = (int)val;
    return 0;
}

static void silence_stdin_stdout(void) {
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        (void)dup2(devnull, STDIN_FILENO);
        (void)dup2(devnull, STDOUT_FILENO);
        if (devnull > STDERR_FILENO) {
            close(devnull);
        }
    }
}

static int setup_signals(void) {
    struct sigaction sa_ign;
    struct sigaction sa_term;

    memset(&sa_ign, 0, sizeof(sa_ign));
    sa_ign.sa_handler = SIG_IGN;
    sigemptyset(&sa_ign.sa_mask);
    if (sigaction(SIGPIPE, &sa_ign, NULL) < 0) {
        return -1;
    }

    memset(&sa_term, 0, sizeof(sa_term));
    sa_term.sa_handler = termination_signal_handler;
    sigemptyset(&sa_term.sa_mask);
    sa_term.sa_flags = 0; /* Nessun SA_RESTART: accept() deve sbloccarsi subito */
    if (sigaction(SIGINT, &sa_term, NULL) < 0) {
        return -1;
    }
    if (sigaction(SIGTERM, &sa_term, NULL) < 0) {
        return -1;
    }

    return 0;
}

int main(int argc, char *argv[]) {
    int port = DEFAULT_PORT;
    int duration_sec = DEFAULT_DURATION_SEC;
    int broadcast_sec = DEFAULT_BROADCAST_T_SEC;
    struct sockaddr_in serv_addr;
    int opt = 1;
    pthread_t timer_tid;
    int *timer_lfd_arg;

    if (argc > 4) {
        fprintf(stderr, "Uso: %s [porta] [durata_partita_sec] [intervallo_broadcast_T_sec]\n",
                argv[0]);
        return EXIT_FAILURE;
    }
    if (argc >= 2 && parse_positive_int(argv[1], 1, 65535, &port) < 0) {
        fprintf(stderr, "Errore fatale: porta non valida '%s' (atteso 1..65535)\n", argv[1]);
        return EXIT_FAILURE;
    }
    if (argc >= 3 && parse_positive_int(argv[2], 1, 86400, &duration_sec) < 0) {
        fprintf(stderr, "Errore fatale: durata partita non valida '%s' (atteso 1..86400 sec)\n",
                argv[2]);
        return EXIT_FAILURE;
    }
    if (argc >= 4 && parse_positive_int(argv[3], 1, 3600, &broadcast_sec) < 0) {
        fprintf(stderr, "Errore fatale: intervallo broadcast T non valido '%s' (atteso 1..3600 sec)\n",
                argv[3]);
        return EXIT_FAILURE;
    }

    if (storage_init() < 0) {
        fprintf(stderr, "Errore fatale: impossibile inizializzare la directory data/ e i file di log\n");
        return EXIT_FAILURE;
    }

    if (setup_signals() < 0) {
        fprintf(stderr, "Errore fatale: configurazione segnali fallita (%s)\n", strerror(errno));
        return EXIT_FAILURE;
    }

    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        fprintf(stderr, "Errore fatale: socket() fallita (%s)\n", strerror(errno));
        return EXIT_FAILURE;
    }

    if (setsockopt((int)listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        fprintf(stderr, "Errore fatale: setsockopt(SO_REUSEADDR) fallita (%s)\n", strerror(errno));
        close((int)listen_fd);
        return EXIT_FAILURE;
    }

    memset(&serv_addr, 0, sizeof(serv_addr));
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    serv_addr.sin_port = htons((uint16_t)port);

    if (bind((int)listen_fd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0) {
        fprintf(stderr, "Errore fatale: bind() sulla porta %d fallita (%s)\n",
                port, strerror(errno));
        close((int)listen_fd);
        return EXIT_FAILURE;
    }

    if (listen((int)listen_fd, SOMAXCONN) < 0) {
        fprintf(stderr, "Errore fatale: listen() fallita (%s)\n", strerror(errno));
        close((int)listen_fd);
        return EXIT_FAILURE;
    }

    /* Vincolo rigoroso: nessun input da stdin e nessun output su stdout durante l'esecuzione */
    silence_stdin_stdout();

    client_list_init();
    server_log("=== Avvio Server Traccia B (porta=%d, durata=%ds, intervallo_T=%ds) ===",
               port, duration_sec, broadcast_sec);
    game_init(duration_sec, broadcast_sec);

    timer_lfd_arg = (int *)malloc(sizeof(int));
    if (timer_lfd_arg == NULL) {
        close((int)listen_fd);
        fprintf(stderr, "Errore fatale: memoria insufficiente all'avvio\n");
        return EXIT_FAILURE;
    }
    *timer_lfd_arg = (int)listen_fd;

    if (pthread_create(&timer_tid, NULL, timer_broadcaster_thread, timer_lfd_arg) != 0) {
        free(timer_lfd_arg);
        close((int)listen_fd);
        fprintf(stderr, "Errore fatale: avvio thread Timer/Broadcaster fallito\n");
        return EXIT_FAILURE;
    }

    /* Accept Loop principale */
    while (server_running && game_is_running()) {
        struct sockaddr_in cli_addr;
        socklen_t cli_len = sizeof(cli_addr);
        int client_fd = accept((int)listen_fd, (struct sockaddr *)&cli_addr, &cli_len);

        if (client_fd < 0) {
            if (!server_running || !game_is_running()) {
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            /* listening socket chiuso da shutdown() per fine partita o segnale */
            break;
        }

        if (!server_running || !game_is_running()) {
            close(client_fd);
            break;
        }

        {
            pthread_t worker_tid;
            int *pfd = (int *)malloc(sizeof(int));
            if (pfd == NULL) {
                server_log("Errore malloc(pfd): connessione rifiutata (fd=%d)", client_fd);
                close(client_fd);
                continue;
            }
            *pfd = client_fd;

            if (pthread_create(&worker_tid, NULL, client_worker_thread, pfd) != 0) {
                server_log("Errore pthread_create worker: chiusura fd=%d", client_fd);
                free(pfd);
                close(client_fd);
                continue;
            }
            (void)pthread_detach(worker_tid);
        }
    }

    if (last_signal != 0) {
        server_log("Ricevuto segnale di terminazione (%d): avvio chiusura ordinata...",
                   (int)last_signal);
    }

    /* Sveglia istantaneamente il thread Timer/Broadcaster tramite pthread_cond_broadcast() */
    game_request_stop();
    (void)pthread_join(timer_tid, NULL);

    if (listen_fd >= 0) {
        close((int)listen_fd);
        listen_fd = -1;
    }

    /* Sblocca eventuali worker thread in attesa su recv() e attende la loro uscita pulita */
    client_list_shutdown_all_sockets();
    client_list_wait_all_workers();

    server_log("=== Server terminato ordinatamente ===");

    game_destroy();
    client_list_destroy();

    return EXIT_SUCCESS;
}
