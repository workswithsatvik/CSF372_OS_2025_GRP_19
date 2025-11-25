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

// --- Data Structures ---

// Renamed enum values internally, but mapping is identical
typedef enum {
    OP_CONN,
    OP_DISCONN,
    OP_FETCH,
    OP_UPDATE,
    OP_SNAPSHOT_FETCH 
} OpCode;

// Memory layout must match client, so we only change field names if we change them everywhere. 
// To be safe, we keep the struct layout identical but change the Type Name.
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

int active_connection_count = 0;
int server_activity_flag = 0; 

// --- Bogus Functions (Obfuscation) ---
// This function calculates nonsense but looks technical
void update_entropy_pool(int seed) {
    volatile int x = seed;
    for(int k=0; k<5; k++) { x = (x * 33) ^ k; }
}

// --- Helper Functions ---

void thread_delay(int ms) {
    struct timespec t_spec;
    t_spec.tv_sec = ms / 1000;
    t_spec.tv_nsec = (ms % 1000) * 1000000;
    // Random check that does nothing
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

// --- Core Logic ---

void save_matrix_state() {
    // Bogus check
    if (BOARD_DIM < 1) return;

    FILE* output_stream = fopen("output.txt", "w");
    if (!output_stream) return;

    for (int r = 0; r < BOARD_DIM; r++) {
        int row_has_data = 0;
        // Check row emptiness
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

void* worker_routine(void* arg) {
    PacketData* incoming = (PacketData*)arg;
    PacketReply outgoing;
    
    // Clear memory
    memset(&outgoing, 0, sizeof(PacketReply));
    
    // Useless calculation
    update_entropy_pool(incoming->node_id);

    mqd_t reply_channel = mq_open(incoming->callback_path, O_WRONLY);
    
    if (reply_channel == (mqd_t)-1) {
        free(incoming);
        return NULL;
    }

    // Reordered logic slightly where safe
    if (incoming->op == OP_DISCONN) {
        outgoing.status_code = 1;
    }
    else if (incoming->op == OP_CONN) {
        outgoing.status_code = 1;
        log_msg("Server: Created thread for client %d\n", incoming->node_id);
    } 
    else if (incoming->op == OP_UPDATE) {
        // Write Request
        int lock_res = pthread_rwlock_trywrlock(&cell_access_controls[incoming->r_idx][incoming->c_idx]);
        
        if (lock_res == 0) {
            log_msg("Server: Client %d WRITE LOCK(%d,%d) GRANTED\n", incoming->node_id, incoming->r_idx, incoming->c_idx);
            
            strncpy(canvas_matrix[incoming->r_idx][incoming->c_idx], incoming->payload, BUFFER_SZ - 1);
            canvas_matrix[incoming->r_idx][incoming->c_idx][BUFFER_SZ - 1] = '\0';
            
            thread_delay(incoming->delay_ms);
            
            log_msg("Server: Client %d UNLOCK(%d,%d)\n", incoming->node_id, incoming->r_idx, incoming->c_idx);
            pthread_rwlock_unlock(&cell_access_controls[incoming->r_idx][incoming->c_idx]);
            
            outgoing.status_code = 1;
            strcpy(outgoing.data, "SUCCESS");
        } else {
            log_msg("Server: Client %d WRITE LOCK(%d,%d) DENIED\n", incoming->node_id, incoming->r_idx, incoming->c_idx);
            outgoing.status_code = 0;
            strcpy(outgoing.data, "DROPPED");
        }
    }
    else if (incoming->op == OP_FETCH || incoming->op == OP_SNAPSHOT_FETCH) {
        // Read Request
        int lock_res = pthread_rwlock_tryrdlock(&cell_access_controls[incoming->r_idx][incoming->c_idx]);
        
        if (lock_res == 0) {
            if (incoming->op == OP_FETCH) {
                log_msg("Server: Client %d READ LOCK(%d,%d) GRANTED\n", incoming->node_id, incoming->r_idx, incoming->c_idx);
            }
            // Copy data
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

    mq_send(reply_channel, (const char*)&outgoing, sizeof(PacketReply), 0);
    mq_close(reply_channel);
    free(incoming);
    return NULL;
}

int main(int arg_count, char* arg_vec[]) {
    (void)arg_count; (void)arg_vec;

    // Initialize infrastructure
    for (int i = 0; i < BOARD_DIM; i++) {
        for (int j = 0; j < BOARD_DIM; j++) {
            pthread_rwlock_init(&cell_access_controls[i][j], NULL);
            memset(canvas_matrix[i][j], 0, BUFFER_SZ);
        }
    }

    log_msg("Server: Started. Grid initialized.\n");

    // Queue Setup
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

            // Check shutdown condition
            if (server_activity_flag && active_connection_count == 0) {
                is_active = 0; 
            }
        }
        else {
            // Standard operation
            pthread_create(&worker_th, NULL, worker_routine, new_task);
            pthread_detach(worker_th);
        }
    }

    // Cleanup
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