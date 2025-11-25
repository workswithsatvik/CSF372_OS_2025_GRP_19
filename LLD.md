# Low-Level Design Document: OS Doc (Bonus Features)

## 1. Introduction
This extension to the OS Doc system introduces advanced features targeting **system reliability**, **administrative control**, and **state versioning**. Specifically, we implemented State Persistence (Crash Recovery), a Global Wipe command, and a "Time Machine" Rollback system using Circular Buffers.

## 2. Feature 1: State Persistence (Crash Recovery)

### 2.1 Description
To prevent data loss upon server shutdown, the system persists the document state to disk and reloads it upon the next startup.

### 2.2 Implementation Strategy
* **On Shutdown:** The existing `save_matrix_state()` function dumps the 10x10 grid to `output.txt`.
* **On Startup:** A new function `load_matrix_state()` checks for the existence of `output.txt`.
* **Parsing Logic:** The file is read line-by-line. Tokenization (via `strtok`) populates the `canvas_matrix` **before** the server opens its message queues, ensuring the state is consistent before any client connects.

### 2.3 Reasoning
In distributed systems, volatile memory is insufficient. Persistence ensures that the "Master Copy" survives process termination, mimicking the durability property of ACID transactions.

## 3. Feature 2: Admin "Global Wipe"

### 3.1 Description
A new command `WIPE` allows a client to instantly clear all data from the board. This simulates an administrative "Reset" function.

### 3.2 Implementation Strategy
* **Coarse-Grained Locking:** Unlike standard operations that lock a single cell (Fine-Grained), the Wipe operation must guarantee that **no other client is reading or writing anywhere** during the wipe.
* **The Algorithm:**
    1.  The server enters a nested loop covering `0,0` to `9,9`.
    2.  It acquires a **Blocking Write Lock** (`pthread_rwlock_wrlock`) on *every single cell*, effectively freezing the entire grid.
    3.  It performs `memset` to clear the data.
    4.  It releases all locks.

### 3.3 Reasoning
This demonstrates the trade-off between concurrency and consistency. While standard operations prioritize concurrency, administrative tasks require total consistency. By escalating to a "Whole Board" lock, we prevent race conditions where a client might read a partially wiped board.

## 4. Feature 3: "The Time Machine" (Atomic Rollback)

### 4.1 Description
The system maintains a history of previous document states. A client can issue a `ROLLBACK` command to atomically revert the entire document to a previous version.

### 4.2 Implementation Strategy
* **Circular Buffer:** We utilize a fixed-size Ring Buffer (`history_buffer[MAX_HISTORY][...]`) to store snapshots. This allows efficient memory usage without dynamic allocation growth.
* **Snapshotting:** Before any successful `WRITE` or `WIPE` operation, the current state is copied to the buffer head.
* **Atomic Restoration:**
    1.  Upon `ROLLBACK` command, the server acquires **Global Write Locks** on all cells.
    2.  It uses circular arithmetic to locate the previous index: `(head - 1 + MAX) % MAX`.
    3.  It performs a bulk `memcpy` from history to the active canvas.
    4.  Pointers are backtracked, and locks are released.

### 4.3 Reasoning
This feature demonstrates advanced **Memory Management** (handling fixed buffers) and **State Restoration**. It provides a safety net for the users, allowing them to undo destructive actions (like an accidental Wipe), significantly enhancing the system's usability and robustness.