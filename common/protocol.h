#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>

#define MAP_ROWS 20
#define MAP_COLUMNS 20
#define LOCAL_RADIUS 2
#define LOCAL_SIZE (2 * LOCAL_RADIUS + 1)

#define MAX_LEN_NICKNAME 32
#define MAX_LEN_PASSWORD 32
#define MAX_LEN_PAYLOAD 4096

#define CELL_WALL '~'
#define CELL_EMPTY ' '
#define CELL_OUT_OF_BOUNDS '@'

//Tipi di messaggi (1 byte)
typedef enum {
    //Client -> Server
    MSG_REGISTER = 1,  
    MSG_LOGIN = 2,  
    MSG_MOVE = 3,
    MSG_LIST_USERS = 4,  
    MSG_LOGOUT = 5,

    //Server -> Client
    MSG_OK = 10, 
    MSG_ERR = 11, 
    MSG_LOCAL_MAP = 12,
    MSG_GLOBAL_MAP = 13, 
    MSG_USER_LIST = 14, 
    MSG_GAMEOVER = 15
} MsgType;

typedef enum {
    DIR_UP = 'W',
    DIR_DOWN = 'S',
    DIR_LEFT = 'A',
    DIR_RIGHT = 'D'
} MoveDir;

typedef struct {
    uint32_t type;
    uint32_t payload_len;
    uint32_t owned_cells;
    uint32_t time_left;
} PacketHeader;

ssize_t send_all(int fd, const void *buf, size_t len);
ssize_t recv_all(int fd, void *buf, size_t len);
int send_packet(int fd, uint32_t type, uint32_t owned_cells, uint32_t time_left, const void *payload, uint32_t payload_len);
int recv_packet(int fd, PacketHeader *out_hdr, char *payload_buf, size_t buf_size);

#endif // PROTOCOL_H

