#define _XOPEN_SOURCE 700
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <stdarg.h>
#include <sys/time.h>
#include <pthread.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <mqueue.h>

#define TARGET_SERVER "/osdoc_server_queue"
#define Q_TEMPLATE_MAIN "/client_queue_%d"
#define Q_TEMPLATE_SNAP "/client_queue_%d_p"
#define BOARD_DIM 10
#define BUFFER_SZ 64

typedef enum {
    OP_CONN,
    OP_DISCONN,
    OP_FETCH,
    OP_UPDATE,
    OP_SNAPSHOT_FETCH,
    OP_WIPE,
    OP_ROLLBACK // BONUS
} OpCode;

typedef struct {
    int node_id;
    OpCode op;
    int r_idx;
    int c_idx;
    char payload[BUFFER_SZ];
    int delay_ms;
    char callback_path[64];
} PacketData;

typedef struct {
    int status_code; 
    char data[BUFFER_SZ];
} PacketReply;

mqd_t remote_ipc;
mqd_t primary_ipc_handle;
mqd_t snap_ipc_handle;
char primary_ipc_path[64];
char snap_ipc_path[64];
pthread_mutex_t com_lock = PTHREAD_MUTEX_INITIALIZER;
volatile int keep_running = 1;
int my_session_id;

void thread_delay(int ms) {
    struct timespec req;
    req.tv_sec = ms / 1000;
    req.tv_nsec = (ms % 1000) * 1000000;
    nanosleep(&req, NULL);
}

static void log_with_timestamp(const char *format, ...) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    struct tm tm_info;
    localtime_r(&tv.tv_sec, &tm_info);
    char time_str[32];
    strftime(time_str, sizeof(time_str), "%H:%M:%S", &tm_info);
    fprintf(stdout, "%s.%03ld ", time_str, tv.tv_usec / 1000);
    va_list args;
    va_start(args, format);
    vfprintf(stdout, format, args);
    va_end(args);
    fflush(stdout);
}

#define sys_log(...) log_with_timestamp(__VA_ARGS__)

void dump_snapshot_file(const char* content) {
    char fname[64];
    snprintf(fname, sizeof(fname), "output_client%d.txt", my_session_id);
    FILE* f = fopen(fname, "w");
    if (f) {
        fprintf(f, "%s", content);
        fclose(f);
    }
}

void transmit_packet(mqd_t reply_handle, const char* reply_name, PacketData* pkt, PacketReply* result) {
    strcpy(pkt->callback_path, reply_name);
    if (mq_send(remote_ipc, (const char*)pkt, sizeof(PacketData), 0) == -1) {
        perror("Client: Failed to send request");
        memset(result, 0, sizeof(PacketReply));
        return;
    }
    if (mq_receive(reply_handle, (char*)result, sizeof(PacketReply), NULL) == -1) {
        perror("Client: Failed to receive response");
        memset(result, 0, sizeof(PacketReply));
    }
}

void capture_grid_state(mqd_t ipc_h, const char* ipc_name) {
    char full_dump[4096] = "";
    for (int r = 0; r < BOARD_DIM; r++) {
        char row_builder[512] = "";
        int row_not_empty = 0;
        int start_of_line = 1;
        for (int c = 0; c < BOARD_DIM; c++) {
            PacketData req;
            PacketReply resp;
            req.node_id = my_session_id;
            req.op = OP_SNAPSHOT_FETCH;
            req.r_idx = r;
            req.c_idx = c;
            transmit_packet(ipc_h, ipc_name, &req, &resp);
            if (resp.status_code) {
                if (strlen(resp.data) > 0) {
                    if (!start_of_line) strcat(row_builder, " ");
                    strcat(row_builder, resp.data);
                    row_not_empty = 1;
                    start_of_line = 0;
                }
            } else {
                if (!start_of_line) strcat(row_builder, " ");
                strcat(row_builder, "???");
                row_not_empty = 1;
                start_of_line = 0;
            }
        }
        if (row_not_empty) {
            strcat(full_dump, row_builder);
            strcat(full_dump, "\n");
        }
    }
    dump_snapshot_file(full_dump);
}

void* bg_snapshot_task(void* arg) {
    (void)arg;
    while (keep_running) {
        sleep(2);
        if (!keep_running) break;
        capture_grid_state(snap_ipc_handle, snap_ipc_path);
    }
    return NULL;
}

int main(int ac, char* av[]) {
    if (ac != 2) {
        fprintf(stderr, "Usage: %s <client_id>\n", av[0]);
        return 1;
    }
    my_session_id = atoi(av[1]);
    sys_log("Client %d: Starting\n", my_session_id);

    struct mq_attr q_cfg;
    q_cfg.mq_curmsgs = 0;
    q_cfg.mq_maxmsg = 10;
    q_cfg.mq_flags = 0;
    q_cfg.mq_msgsize = sizeof(PacketReply);

    snprintf(snap_ipc_path, sizeof(snap_ipc_path), Q_TEMPLATE_SNAP, my_session_id);
    mq_unlink(snap_ipc_path);
    snap_ipc_handle = mq_open(snap_ipc_path, O_CREAT | O_RDONLY, 0666, &q_cfg);

    snprintf(primary_ipc_path, sizeof(primary_ipc_path), Q_TEMPLATE_MAIN, my_session_id);
    mq_unlink(primary_ipc_path);
    primary_ipc_handle = mq_open(primary_ipc_path, O_CREAT | O_RDONLY, 0666, &q_cfg);

    remote_ipc = mq_open(TARGET_SERVER, O_WRONLY);

    PacketData pkt;
    PacketReply res;
    pkt.node_id = my_session_id;
    pkt.op = OP_CONN;
    
    pthread_mutex_lock(&com_lock);
    transmit_packet(primary_ipc_handle, primary_ipc_path, &pkt, &res);
    pthread_mutex_unlock(&com_lock);

    pthread_t bg_thread;
    pthread_create(&bg_thread, NULL, bg_snapshot_task, NULL);

    int prev_op_write = 0;
    int last_write_duration = 0; 

    FILE* script_ptr = fopen("input.txt", "r");
    if (script_ptr) {
        char buffer[256];
        while (fgets(buffer, sizeof(buffer), script_ptr)) {
            buffer[strcspn(buffer, "\n")] = 0;
            int script_cid;
            char command[16];
            
            if (sscanf(buffer, "C%d %s", &script_cid, command) < 2) continue;
            if (script_cid != my_session_id) continue;

            if (strcmp(command, "WRITE") == 0) {
                prev_op_write = 1;
                int r, c, d;
                char txt[BUFFER_SZ];
                sscanf(buffer, "C%d WRITE %d %d %s %d", &script_cid, &r, &c, txt, &d);
                last_write_duration = d; 
                sys_log("Client %d: Requesting WRITE lock for (%d,%d)\n", my_session_id, r, c);
                pkt.op = OP_UPDATE;
                pkt.r_idx = r;
                pkt.c_idx = c;
                pkt.delay_ms = d;
                strncpy(pkt.payload, txt, BUFFER_SZ);
                pthread_mutex_lock(&com_lock);
                transmit_packet(primary_ipc_handle, primary_ipc_path, &pkt, &res);
                pthread_mutex_unlock(&com_lock);
                
                if (res.status_code) {
                    sys_log("Client %d: WRITE(%d,%d) = '%s', sleeping for %dms\n", my_session_id, r, c, txt, d);
                    sys_log("Client %d: WRITE(%d,%d) COMPLETED\n", my_session_id, r, c);
                } else {
                    sys_log("Client %d: WRITE(%d,%d) DROPPED\n", my_session_id, r, c);
                }
            }
            else if (strcmp(command, "READ") == 0) {
                prev_op_write = 0;
                int r, c;
                sscanf(buffer, "C%d READ %d %d", &script_cid, &r, &c);
                sys_log("Client %d: Requesting READ lock for (%d,%d)\n", my_session_id, r, c);
                pkt.op = OP_FETCH;
                pkt.r_idx = r;
                pkt.c_idx = c;
                pthread_mutex_lock(&com_lock);
                transmit_packet(primary_ipc_handle, primary_ipc_path, &pkt, &res);
                pthread_mutex_unlock(&com_lock);
                
                if (res.status_code) {
                    sys_log("Client %d: READ(%d,%d) SUCCESS - Value: '%s'\n", my_session_id, r, c, res.data);
                } else {
                    sys_log("Client %d: READ(%d,%d) DROPPED\n", my_session_id, r, c);
                }
            } 
            else if (strcmp(command, "SLEEP") == 0) {
                prev_op_write = 0;
                int duration;
                sscanf(buffer, "C%d SLEEP %d", &script_cid, &duration);
                sys_log("Client %d: Sleeping for %dms\n", my_session_id, duration);
                thread_delay(duration);
            }
            // --- BONUS COMMANDS ---
            else if (strcmp(command, "WIPE") == 0) {
                prev_op_write = 0;
                sys_log("Client %d: Requesting GLOBAL WIPE\n", my_session_id);
                pkt.op = OP_WIPE;
                pthread_mutex_lock(&com_lock);
                transmit_packet(primary_ipc_handle, primary_ipc_path, &pkt, &res);
                pthread_mutex_unlock(&com_lock);
                sys_log("Client %d: WIPE RESULT: %s\n", my_session_id, res.data);
            }
            else if (strcmp(command, "ROLLBACK") == 0) {
                prev_op_write = 0;
                sys_log("Client %d: Requesting ROLLBACK\n", my_session_id);
                pkt.op = OP_ROLLBACK;
                pthread_mutex_lock(&com_lock);
                transmit_packet(primary_ipc_handle, primary_ipc_path, &pkt, &res);
                pthread_mutex_unlock(&com_lock);
                sys_log("Client %d: ROLLBACK RESULT: %s\n", my_session_id, res.data);
            }
        }
        fclose(script_ptr);
    }

    keep_running = 0;
    pthread_cancel(bg_thread);
    pthread_join(bg_thread, NULL);

    int skip_final = (prev_op_write && last_write_duration >= 2000);
    if (!skip_final) {
        sleep(2);
        pthread_mutex_lock(&com_lock);
        capture_grid_state(primary_ipc_handle, primary_ipc_path);
        pthread_mutex_unlock(&com_lock);
    }

    pkt.op = OP_DISCONN;
    pthread_mutex_lock(&com_lock);
    transmit_packet(primary_ipc_handle, primary_ipc_path, &pkt, &res);
    pthread_mutex_unlock(&com_lock);

    mq_close(remote_ipc);
    mq_close(primary_ipc_handle);
    mq_close(snap_ipc_handle);
    mq_unlink(primary_ipc_path);
    mq_unlink(snap_ipc_path);
    return 0;
}