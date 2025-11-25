# OS Doc Implementation LLD (System V IPC)

## 1. Design Strategy
The system implements a collaborative document editor using a centralized Server and multiple Clients communicating via System V Message Queues. This architecture was chosen to support macOS (which lacks native POSIX MQ support) while maintaining standard, non-blocking IPC capabilities required by the assignment.

## 2. Communication Protocol
* **Mechanism**: System V Message Queues (`msgget`, `msgsnd`, `msgrcv`).
* **Topology**: Star topology. A single message queue identified by `ftok("Makefile", 65)` is shared by all entities.
* **Routing (Multiplexing)**:
    * **Server Queue**: Listens on `mtype = 1`. All Client requests (READ/WRITE/PRINT_READ) are sent with this type.
    * **Client Queue**: Each Client `ID` listens on `mtype = ID + 2`. The Server routes replies to specific clients using this offset type.

## 3. Synchronization & Concurrency
* **Server-Side**:
    * **Worker Pool**: 10 threads created at startup to handle concurrent requests.
    * **Grid Locking**: A 10x10 array of `pthread_rwlock_t` (Reader-Writer Locks) protects the document cells.
    * **Access Control**: 
        * Writers use `pthread_rwlock_trywrlock`. If locked, the request is immediately DROPPED.
        * Readers use `pthread_rwlock_tryrdlock`. Multiple readers are allowed, but writers block them.
* **Client-Side**:
    * **Write Simulation**: Upon receiving a WRITE grant, the Client sleeps for `duration + 50ms`. The extra buffer ensures the Server has time to process the unlock before the Client sends a subsequent request, preventing race conditions.
    * **Background Printer**: A detached thread wakes every 2 seconds to scan the grid (sending `REQ_PRINT_READ`) and dump the state to `output_client<id>.txt`.

## 4. Data Integrity
* **Payloads**: Fixed-size structs (`request_payload_t`, `response_payload_t`) ensure binary compatibility between processes.
* **Logging**: A mutex-protected `ts_printf` function ensures chronological, thread-safe logging. `dprintf` is used to write directly to the file descriptor, bypassing C library buffering to ensure logs appear immediately in the test runner.
