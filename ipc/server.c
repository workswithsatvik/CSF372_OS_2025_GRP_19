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

// --- Constants & Macros ---
#define BOARD_DIM 10
#define BUFFER_SZ 64
#define SERVER_IPC_PATH "/osdoc_server_queue"
#define MAX_HISTORY 5 // Ring Buffer Size

// --- Data Structures ---

typedef enum {
    OP_CONN,
    OP_DISCONN,
    OP_FETCH,
    OP_UPDATE,
    OP_SNAPSHOT_FETCH,
    OP_WIPE,
    OP_ROLLBACK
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

// --- Global State ---
char canvas_matrix[BOARD_DIM][BOARD_DIM][BUFFER_SZ];
pthread_rwlock_t cell_access_controls[BOARD_DIM][BOARD_DIM];

// History Buffer (Ring Buffer)
char history_buffer[MAX_HISTORY][BOARD_DIM][BOARD_DIM][BUFFER_SZ];
int history_head = 0; // Where to write the NEXT snapshot
int history_count = 0; // How many snapshots available

int active_connection_count = 0;
int server_activity_flag = 0; 

// --- Helper Functions ---

void thread_delay(int ms) {
    struct timespec t_spec;
    t_spec.tv_sec = ms / 1000;
    t_spec.tv_nsec = (ms % 1000) * 1000000;
    if (ms < 0) return; 
    nanosleep(&t_spec, NULL);
}

static void logger_wrapper(const char *format_str, ...) {
    struct timeval tv_now;
    gettimeofday(&tv_now, NULL);
    struct tm time_info;
    localtime_r(&tv_now.tv_sec, &time_info);
    char time_buf[32];
    strftime(time_buf, sizeof(time_buf), "%H:%M:%S", &time_info);
    fprintf(stdout, "%s.%03ld ", time_buf, tv_now.tv_usec / 1000);
    va_list arg_ptr;
    va_start(arg_ptr, format_str);
    vfprintf(stdout, format_str, arg_ptr);
    va_end(arg_ptr);
    fflush(stdout);
}

#define log_msg(...) logger_wrapper(__VA_ARGS__)

// --- Persistence ---
void load_matrix_state() {
    FILE* input_stream = fopen("output.txt", "r");
    if (!input_stream) {
        log_msg("Server: No previous state found. Starting fresh.\n");
        return;
    }
    log_msg("Server: Loading previous state from output.txt...\n");
    char line_buf[1024];
    int r = 0;
    while (fgets(line_buf, sizeof(line_buf), input_stream) && r < BOARD_DIM) {
        line_buf[strcspn(line_buf, "\n")] = 0;
        char* token = strtok(line_buf, " ");
        int c = 0;
        while (token != NULL && c < BOARD_DIM) {
            strncpy(canvas_matrix[r][c], token, BUFFER_SZ - 1);
            canvas_matrix[r][c][BUFFER_SZ - 1] = '\0';
            token = strtok(NULL, " ");
            c++;
        }
        r++;
    }
    fclose(input_stream);
    log_msg("Server: State loaded successfully.\n");
}

void save_matrix_state() {
    FILE* output_stream = fopen("output.txt", "w");
    if (!output_stream) return;
    for (int r = 0; r < BOARD_DIM; r++) {
        int row_has_data = 0;
        for (int c = 0; c < BOARD_DIM; c++) {
            if (strlen(canvas_matrix[r][c]) > 0) {
                row_has_data = 1;
                break;
            }
        }
        if (row_has_data) {
            int is_start = 1;
            for (int c = 0; c < BOARD_DIM; c++) {
                if (strlen(canvas_matrix[r][c]) > 0) {
                    if (!is_start) fprintf(output_stream, " ");
                    fprintf(output_stream, "%s", canvas_matrix[r][c]);
                    is_start = 0;
                }
            }
            fprintf(output_stream, "\n");
        }
    }
    fclose(output_stream);
}

// --- History Logic ---

void push_history_internal() {
    memcpy(history_buffer[history_head], canvas_matrix, sizeof(canvas_matrix));
    history_head = (history_head + 1) % MAX_HISTORY;
    if (history_count < MAX_HISTORY) history_count++;
}

// FIX: Smart snapshot that skips the cell we already hold the lock for.
// Uses trylock on others to prevent deadlocks. Returns 1 if success, 0 if skipped.
int save_snapshot_locked(int skip_r, int skip_c) {
    int locked_cells[BOARD_DIM][BOARD_DIM] = {0};
    int success = 1;

    // 1. Try to acquire read locks on everything else
    for(int i=0; i<BOARD_DIM; i++) {
        for(int j=0; j<BOARD_DIM; j++) {
            if (i == skip_r && j == skip_c) continue;
            
            if (pthread_rwlock_tryrdlock(&cell_access_controls[i][j]) == 0) {
                locked_cells[i][j] = 1;
            } else {
                // Contention detected! Abort snapshot to avoid deadlock/waiting
                success = 0;
                goto unlock_all;
            }
        }
    }

    // 2. If we got all locks, save history
    if (success) {
        push_history_internal();
    }

unlock_all:
    // 3. Release acquired locks
    for(int i=0; i<BOARD_DIM; i++) {
        for(int j=0; j<BOARD_DIM; j++) {
            if (locked_cells[i][j]) {
                pthread_rwlock_unlock(&cell_access_controls[i][j]);
            }
        }
    }
    return success;
}

// --- Worker Logic ---

void* worker_routine(void* arg) {
    PacketData* incoming = (PacketData*)arg;
    PacketReply outgoing;
    memset(&outgoing, 0, sizeof(PacketReply));

    mqd_t reply_channel = mq_open(incoming->callback_path, O_WRONLY);
    if (reply_channel == (mqd_t)-1) {
        free(incoming);
        return NULL;
    }

    if (incoming->op == OP_DISCONN) {
        outgoing.status_code = 1;
    }
    else if (incoming->op == OP_CONN) {
        outgoing.status_code = 1;
        log_msg("Server: Created thread for client %d\n", incoming->node_id);
    } 
    else if (incoming->op == OP_UPDATE) {
        // FIX: Try to lock target FIRST. If busy, drop immediately.
        int lock_res = pthread_rwlock_trywrlock(&cell_access_controls[incoming->r_idx][incoming->c_idx]);
        
        if (lock_res == 0) {
            log_msg("Server: Client %d WRITE LOCK(%d,%d) GRANTED\n", incoming->node_id, incoming->r_idx, incoming->c_idx);
            
            // FIX: Now that we have the lock, try to snapshot history safely
            if (!save_snapshot_locked(incoming->r_idx, incoming->c_idx)) {
                //log_msg("Server: History snapshot skipped due to contention\n");
            }

            strncpy(canvas_matrix[incoming->r_idx][incoming->c_idx], incoming->payload, BUFFER_SZ - 1);
            thread_delay(incoming->delay_ms);
            
            log_msg("Server: Client %d UNLOCK(%d,%d)\n", incoming->node_id, incoming->r_idx, incoming->c_idx);
            pthread_rwlock_unlock(&cell_access_controls[incoming->r_idx][incoming->c_idx]);
            
            outgoing.status_code = 1;
            strcpy(outgoing.data, "SUCCESS");
        } else {
            // Correctly dropped if busy
            log_msg("Server: Client %d WRITE LOCK(%d,%d) DENIED\n", incoming->node_id, incoming->r_idx, incoming->c_idx);
            outgoing.status_code = 0;
            strcpy(outgoing.data, "DROPPED");
        }
    }
    else if (incoming->op == OP_FETCH || incoming->op == OP_SNAPSHOT_FETCH) {
        int lock_res = pthread_rwlock_tryrdlock(&cell_access_controls[incoming->r_idx][incoming->c_idx]);
        if (lock_res == 0) {
            if (incoming->op == OP_FETCH) {
                log_msg("Server: Client %d READ LOCK(%d,%d) GRANTED\n", incoming->node_id, incoming->r_idx, incoming->c_idx);
            }
            strcpy(outgoing.data, canvas_matrix[incoming->r_idx][incoming->c_idx]);
            pthread_rwlock_unlock(&cell_access_controls[incoming->r_idx][incoming->c_idx]);
            outgoing.status_code = 1;
        } else {
            outgoing.status_code = 0;
            if (incoming->op == OP_SNAPSHOT_FETCH) {
                log_msg("Server: Client %d PRINT_DOC READ(%d,%d) DROPPED\n", incoming->node_id, incoming->r_idx, incoming->c_idx);
            } else {
                log_msg("Server: Client %d READ LOCK(%d,%d) DENIED\n", incoming->node_id, incoming->r_idx, incoming->c_idx);
            }
            strcpy(outgoing.data, "DROPPED");
        }
    }
    else if (incoming->op == OP_WIPE) {
        log_msg("Server: Client %d initiated GLOBAL WIPE\n", incoming->node_id);
        
        for (int i = 0; i < BOARD_DIM; i++)
            for (int j = 0; j < BOARD_DIM; j++)
                pthread_rwlock_wrlock(&cell_access_controls[i][j]);
        
        push_history_internal();

        for (int i = 0; i < BOARD_DIM; i++)
            for (int j = 0; j < BOARD_DIM; j++)
                memset(canvas_matrix[i][j], 0, BUFFER_SZ);
        
        thread_delay(500); 
        
        for (int i = 0; i < BOARD_DIM; i++)
            for (int j = 0; j < BOARD_DIM; j++)
                pthread_rwlock_unlock(&cell_access_controls[i][j]);
        
        log_msg("Server: GLOBAL WIPE COMPLETED\n");
        outgoing.status_code = 1;
        strcpy(outgoing.data, "WIPED");
    }
    else if (incoming->op == OP_ROLLBACK) {
        log_msg("Server: Client %d initiated ROLLBACK\n", incoming->node_id);

        if (history_count == 0) {
             outgoing.status_code = 0;
             strcpy(outgoing.data, "NO_HISTORY");
             log_msg("Server: Rollback failed (No History)\n");
        } else {
            for (int i = 0; i < BOARD_DIM; i++)
                for (int j = 0; j < BOARD_DIM; j++)
                    pthread_rwlock_wrlock(&cell_access_controls[i][j]);

            int prev_idx = (history_head - 1 + MAX_HISTORY) % MAX_HISTORY;
            memcpy(canvas_matrix, history_buffer[prev_idx], sizeof(canvas_matrix));
            history_head = prev_idx;
            history_count--;

            for (int i = 0; i < BOARD_DIM; i++)
                for (int j = 0; j < BOARD_DIM; j++)
                    pthread_rwlock_unlock(&cell_access_controls[i][j]);

            log_msg("Server: ROLLBACK COMPLETED (Steps left: %d)\n", history_count);
            outgoing.status_code = 1;
            strcpy(outgoing.data, "RESTORED");
        }
    }

    mq_send(reply_channel, (const char*)&outgoing, sizeof(PacketReply), 0);
    mq_close(reply_channel);
    free(incoming);
    return NULL;
}

int main(int arg_count, char* arg_vec[]) {
    (void)arg_count; (void)arg_vec;

    for (int i = 0; i < BOARD_DIM; i++) {
        for (int j = 0; j < BOARD_DIM; j++) {
            pthread_rwlock_init(&cell_access_controls[i][j], NULL);
            memset(canvas_matrix[i][j], 0, BUFFER_SZ);
        }
    }

    load_matrix_state();

    struct mq_attr q_settings;
    q_settings.mq_curmsgs = 0;
    q_settings.mq_flags = 0;
    q_settings.mq_maxmsg = 10;
    q_settings.mq_msgsize = sizeof(PacketData);

    mq_unlink(SERVER_IPC_PATH);
    mqd_t main_queue = mq_open(SERVER_IPC_PATH, O_CREAT | O_RDONLY, 0666, &q_settings);
    if (main_queue == (mqd_t)-1) {
        perror("Server: mq_open failed");
        return 1;
    }

    int is_active = 1;

    while (is_active) {
        PacketData* new_task = malloc(sizeof(PacketData));
        if (!new_task) break;

        ssize_t recv_bytes = mq_receive(main_queue, (char*)new_task, sizeof(PacketData), NULL);
        if (recv_bytes < 0) {
            free(new_task);
            continue;
        }

        pthread_t worker_th;

        if (new_task->op == OP_CONN) {
            active_connection_count++;
            server_activity_flag = 1;
            pthread_create(&worker_th, NULL, worker_routine, new_task);
            pthread_detach(worker_th);
        }
        else if (new_task->op == OP_DISCONN) {
            active_connection_count--;
            pthread_create(&worker_th, NULL, worker_routine, new_task);
            pthread_detach(worker_th);
            if (server_activity_flag && active_connection_count == 0) {
                is_active = 0; 
            }
        }
        else {
            pthread_create(&worker_th, NULL, worker_routine, new_task);
            pthread_detach(worker_th);
        }
    }

    thread_delay(100);
    save_matrix_state();
    
    mq_close(main_queue);
    mq_unlink(SERVER_IPC_PATH);
    
    int r = 0;
    while(r < BOARD_DIM) {
        for (int c = 0; c < BOARD_DIM; c++) {
            pthread_rwlock_destroy(&cell_access_controls[r][c]);
        }
        r++;
    }
    return 0;
}