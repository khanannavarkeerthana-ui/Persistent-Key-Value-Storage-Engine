# DurableKV — Persistent Key-Value Storage Engine

DurableKV is a **C-based persistent key-value storage engine** with a browser-based console. It demonstrates core database and systems concepts including hash-table storage, command parsing, deferred execution, append-only logging, snapshots, crash recovery, multi-client access, concurrency control, and optimistic transaction conflict detection.

The project is an educational implementation of a small Redis-style key-value store. It is not a replacement for a production database.

## Table of Contents

1. Project Overview
2. Key Features
3. Architecture and Execution Flow
4. Storage and Recovery
5. Supported Commands
6. Concurrency and Transactions
7. Browser Interface and HTTP API
8. Project Structure
9. Requirements
10. Build and Run on Windows
11. Testing and Benchmarking
12. Important Implementation Notes
13. Learning and Evaluation Resources

## 1. Project Overview

A key-value store organizes data as pairs:

```text
key   -> value
name  -> "Asha"
age   -> "20"
```

In DurableKV, commands are entered through the browser console. The application separates **submitting a command** from **executing a command**:

1. The user enters a command.
2. The parser checks its syntax and arguments.
3. A valid command is saved in the pending command queue on disk.
4. When the user selects **RUN**, the queued commands are applied to the in-memory hash table and recorded in the execution log.

This deferred-execution workflow is a central feature of the project.

## 2. Key Features

- **In-memory hash table:** Stores keys and values using FNV-1a hashing and separate chaining for collision handling.
- **Dynamic hash-table resizing:** Expands the bucket array as the number of stored keys grows.
- **Command parser and validation:** Checks command names, argument counts, and supported input formats before a command is queued.
- **Deferred command execution:** Keeps accepted commands pending until the user runs the queue.
- **Persistent command files:** Maintains a pending-command file and an append-only execution log.
- **Snapshots:** Supports synchronous and background snapshots through `SAVE` and `BGSAVE`.
- **Log compaction:** Supports `BGREWRITEAOF` to rewrite the execution log using the current live key-value data.
- **Recovery checks:** Uses command identifiers and CRC32 checksums to detect incomplete or corrupted log records during startup recovery.
- **Multiple browser clients:** Gives browser sessions separate client identities and transaction buffers while sharing the same key-value engine.
- **Transactions:** Implements `WATCH`, `MULTI`, `EXEC`, `DISCARD`, and `UNWATCH`.
- **Concurrency demonstration:** Compares unsafe read-modify-write, atomic updates, and optimistic version-check-and-retry.
- **HTTP interface:** Provides a lightweight C HTTP server and a browser-based user interface.
- **Automated regression tests and benchmark mode.**

## 3. Architecture and Execution Flow

The application is organized into modules by responsibility. The main execution path is:

```text
Browser Console
      |
      v
HTTP Server (http_server.c)
      |
      v
Command Parser (parsing.c)
      |
      v
Command Queue (commands.txt)
      |
      | User selects RUN
      v
Execution Engine (engine.c)
      |
      +----------------------+
      |                      |
      v                      v
In-memory Hash Table     Execution Log
(data_structures.c)     (store.txt)
      |
      v
Snapshots and Recovery
(dump.rdb / startup replay)
```

### Main Data Structures

- **`Entry`** represents one stored key-value entry. It contains the key, value, version number, and a pointer to the next entry in the same hash bucket.
- **`Table`** represents the hash table. It stores the bucket array, capacity, and number of entries.
- **`Cmd`** represents a parsed command, including its command identifier, type, key/value data, and client tag where applicable.
- **`Engine`** coordinates the hash table, pending commands, persistence files, and execution state.

### Hashing and Collision Handling

DurableKV uses the FNV-1a hash function to calculate a hash from a key. The hash is mapped to a bucket index using the table capacity. Each bucket can contain a linked list of entries; this collision-resolution method is called **separate chaining**.

When the table needs more capacity, it grows and redistributes its entries.

## 4. Storage and Recovery

The application creates a `data/` directory when it is first run. The main persistence files are:

| File | Purpose |
|---|---|
| `data/commands.txt` | Accepted commands waiting for the user to select RUN. |
| `data/store.txt` | Append-only log of executed commands. The engine replays this log during startup to rebuild the in-memory data. |
| `data/dump.rdb` | Snapshot file created by `SAVE` or `BGSAVE`. |

### Persistence Lifecycle

- **Command submission:** A valid command is written to `commands.txt` and synchronized to disk. It is pending; it has not yet changed the live key-value table.
- **RUN:** The engine applies the pending commands, writes the corresponding execution records to `store.txt`, synchronizes the log, and then clears the pending queue file.
- **Startup:** The engine loads persisted state and replays the execution log to reconstruct the in-memory hash table. Commands that remain pending are restored to the queue.
- **Integrity checks:** Persisted records include command identifiers and CRC32 checksums. The recovery code can detect and repair an incomplete final record; corruption in the middle of a file is treated as an error rather than silently guessed.

`SAVE` writes a snapshot before returning. `BGSAVE` writes a snapshot using a background thread. `BGREWRITEAOF` compacts `store.txt` to represent the current live key-value state.

## 5. Supported Commands

Commands are case-insensitive. Use double quotes around keys or values that contain spaces.

| Category | Commands | Purpose |
|---|---|---|
| Basic key-value | `SET`, `GET`, `DEL`, `EXISTS`, `KEYS`, `DBSIZE`, `FLUSHALL` | Create, read, delete, search, and count keys. |
| Numeric and string | `INCR`, `DECR`, `APPEND`, `STRLEN` | Update numeric values and append or measure text values. |
| Multi-key | `MSET`, `MGET`, `SETNX` | Set or retrieve multiple keys and set a key only if it does not already exist. |
| Hash fields | `HSET`, `HGET`, `HGETALL`, `HDEL`, `HEXISTS`, `HLEN`, `HKEYS`, `HVALS` | Store and operate on named fields within a hash-style value. |
| JSON-related | `GET key field.path`, `FIND field.path value` | Read a nested JSON field or find documents by a field value. |
| Persistence | `SAVE`, `BGSAVE`, `BGREWRITEAOF` | Create a snapshot or compact the execution log. |
| Browser console | `RUN`, `PENDING`, `HELP`, `CLEAR`, `EXIT` | Manage the pending command queue and console. |
| Transaction control | `WATCH`, `MULTI`, `EXEC`, `DISCARD`, `UNWATCH` | Watch key versions and buffer, commit, or discard a transaction. |

### Example

```text
SET student:101 "Keerthana"
GET student:101

HSET student:101 name Keerthana age 20 department CSAI
HSET student:101 age 21
HGET student:101 age
HGETALL student:101
```

The hash-field commands allow an individual field to be changed without replacing the other fields. Hash-style values are represented internally as JSON objects.

## 6. Concurrency and Transactions

### Server-Side Concurrency Control

The shared engine uses a **global read-write lock**:

- Multiple read operations can hold the read lock concurrently.
- A write operation takes the exclusive write lock.
- This protects shared engine data from simultaneous conflicting access.
- Because the lock is global, writes to different keys are also serialized. This implementation does not use one lock per key.

### Atomic Operations and Lost Updates

A client-side sequence such as `GET counter`, calculate a new value, and then `SET counter new_value` can lose updates when clients interleave their operations.

A server-side operation such as `INCR counter` performs the read and update within one protected write operation.

### WATCH and Transaction Flow

- `WATCH key` records the version of one or more keys for the client.
- `MULTI` starts a transaction buffer for that client.
- Commands entered after `MULTI` are buffered for the transaction.
- `EXEC` places the transaction commands into the shared pending queue as one contiguous transaction block.
- When the queue is run, the engine checks the watched key versions. If a watched key changed, the transaction is aborted; the client can read the latest value and retry.
- `DISCARD` clears the current transaction buffer. `UNWATCH` stops watching keys.

`WATCH` is optimistic conflict detection; it does not hold a lock while a client is preparing a transaction and does not make other clients wait.

### Concurrency Lab

The browser's concurrency lab runs a separate counter experiment with multiple worker threads and compares:

1. **Naive:** Reads and writes under separate lock periods; updates can be lost.
2. **Atomic:** Reads and writes while holding the same lock.
3. **Optimistic:** Reads a value and version, then writes only if the version is unchanged; otherwise retries.

This lab demonstrates concurrency strategies. It is separate from the engine's global read-write lock used for normal server requests.

## 7. Browser Interface and HTTP API

Run the application and open the local URL printed in the terminal, normally:

`http://localhost:8080`

The server binds to the loopback interface (`127.0.0.1`), so it is intended for local use on the same computer.

The implemented routes are:

| Method | Route | Purpose |
|---|---|---|
| `GET` | `/` | Serves the browser interface. |
| `GET` | `/api/hello` | Creates or retrieves a browser client identity. |
| `GET` | `/api/state` | Returns key counts, pending commands, execution statistics, entries, and client information. |
| `GET` | `/api/get?key=...` | Reads a key. |
| `GET` | `/api/disk` | Returns information about persistence files. |
| `POST` | `/api/commands` | Submits commands for a client. |
| `POST` | `/api/run` | Executes the shared pending queue. |
| `POST` | `/api/lab` | Runs the concurrency demonstration. |

POST requests must include the `X-KV` header. In this implementation the server checks for the presence of this header; it should not be treated as a complete authentication or authorization system.

The server is bound to localhost and is not designed to be exposed directly to an untrusted network.

## 8. Project Structure

```text
DurableKV/
├── README.md
├── build.bat
├── run.bat
├── test.bat
├── bench.bat
├── crash_demo.bat
├── durablekv.exe
├── web/
│   └── index.html
├── src/
│   ├── durablekv.c
│   ├── platform.c
│   ├── utilities.c
│   ├── data_structures.c
│   ├── commands.c
│   ├── parsing.c
│   ├── engine.c
│   ├── transactions.c
│   ├── concurrency.c
│   ├── http_server.c
│   ├── tests.c
│   └── benchmark_main.c
└── docs/
    ├── BEGINNER_START_HERE.md
    ├── TRICKY_MODIFICATIONS_AND_MCQS.md
    └── DEMO_GUIDE.md
```

### Source File Responsibilities

| File | Responsibility |
|---|---|
| `platform.c` | Platform-specific files, sockets, threads, and locks. |
| `utilities.c` | Buffers, memory helpers, CRC32, and encoding. |
| `data_structures.c` | Entry, Table, hashing, lookup, insert, delete, and resize. |
| `commands.c` | Command types, names, and command-list helpers. |
| `parsing.c` | Command syntax, validation, and JSON parsing. |
| `engine.c` | Command execution, queue handling, persistence, and recovery. |
| `transactions.c` | Client state, MULTI, EXEC, DISCARD, and WATCH. |
| `concurrency.c` | Multi-threaded lost-update demonstration. |
| `http_server.c` | HTTP server, API handlers, and routing. |
| `tests.c` | Automated regression tests. |
| `benchmark_main.c` | Program entry point, command-line options, and benchmark. |
| `durablekv.c` | Main build entry point; includes the modules above. |

The source modules are kept in separate files, but `src/durablekv.c` includes them in a defined order as **one translation unit**. This preserves the existing shared `static` functions and variables.

Therefore, compile `src/durablekv.c` only; do not compile every `.c` file separately with a wildcard command.

