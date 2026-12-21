
CC      = gcc
CFLAGS  = -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -O2 -pthread -Icommon
LDFLAGS = -pthread

SERVER_BIN = server_app
CLIENT_BIN = client_app

COMMON_SRC = common/protocol.c
SERVER_SRC = server/main.c server/game.c server/client_list.c server/worker.c server/storage.c
CLIENT_SRC = client/main.c client/ui.c

COMMON_OBJ = $(COMMON_SRC:.c=.o)
SERVER_OBJ = $(SERVER_SRC:.c=.o)
CLIENT_OBJ = $(CLIENT_SRC:.c=.o)

.PHONY: all server client clean

all: server client

server: $(SERVER_BIN)

client: $(CLIENT_BIN)

$(SERVER_BIN): $(COMMON_OBJ) $(SERVER_OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(CLIENT_BIN): $(COMMON_OBJ) $(CLIENT_OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

common/protocol.o: common/protocol.c common/protocol.h
	$(CC) $(CFLAGS) -c $< -o $@

server/main.o: server/main.c common/protocol.h server/game.h server/client_list.h server/worker.h server/storage.h
	$(CC) $(CFLAGS) -c $< -o $@

server/game.o: server/game.c server/game.h server/client_list.h server/storage.h common/protocol.h
	$(CC) $(CFLAGS) -c $< -o $@

server/client_list.o: server/client_list.c server/client_list.h common/protocol.h
	$(CC) $(CFLAGS) -c $< -o $@

server/worker.o: server/worker.c server/worker.h server/game.h server/client_list.h server/storage.h common/protocol.h
	$(CC) $(CFLAGS) -c $< -o $@

server/storage.o: server/storage.c server/storage.h common/protocol.h
	$(CC) $(CFLAGS) -c $< -o $@

client/main.o: client/main.c client/ui.h common/protocol.h
	$(CC) $(CFLAGS) -c $< -o $@

client/ui.o: client/ui.c client/ui.h common/protocol.h
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(SERVER_BIN) $(CLIENT_BIN) $(COMMON_OBJ) $(SERVER_OBJ) $(CLIENT_OBJ)