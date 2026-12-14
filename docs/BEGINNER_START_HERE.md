# DurableKV - Beginner Start Here

This guide is for learning the project before a coding evaluation. Read it in order. You do **not** need to memorise all source code.

## 1. What does this application do?

DurableKV is a small database. It stores information as **key -> value** pairs.

Example:

```text
SET student:101 Keerthana
GET student:101
```

- `student:101` is the key.
- `Keerthana` is the value.
- `SET` creates a key or changes its value.
- `GET` reads the value.

A hash key can contain multiple fields:

```text
HSET student:101 name Keerthana age 20 department CSAI
HSET student:101 age 21
HGET student:101 name
HGET student:101 age
HGETALL student:101
```

The second `HSET` changes only `age`. It keeps `name` and `department`.

## 2. The most important idea: Enter is not RUN

This project uses deferred execution. There are two stages:

1. **Enter a command:** validate it and save it in `data/commands.txt`. The live database is not changed yet.
2. **Press RUN:** execute the pending commands, update the in-memory hash table and append the executed commands to `data/store.txt`.

Remember this flow:

```text
User types SET
      |
      v
parse_user_line() checks the command
      |
      v
engine_submit() saves it in commands.txt
      |
      v
User presses RUN
      |
      v
engine_run() executes pending commands
      |
      v
apply_write() changes the hash table
      |
      v
store.txt records the executed command
```

At startup, `engine_open()` reads the saved files and rebuilds the hash table.

## 3. Learn these four structures first

### `Entry` - one key/value pair

Found in `src/data_structures.c`:

```c
typedef struct Entry {
    char *key;
    char *val;
    uint64_t ver;
    struct Entry *next;
} Entry;
```

- `key`: the key name.
- `val`: the stored value.
- `ver`: version number of the last command that changed this key. `WATCH` uses it.
- `next`: pointer to the next entry in the same hash bucket.

### `Table` - the complete hash table

```c
typedef struct {
    Entry **b;
    size_t cap;
    size_t count;
} Table;
```

- `b`: array of bucket pointers.
- `cap`: number of buckets.
- `count`: number of stored keys.

### `Cmd` - one command

Found in `src/commands.c`. It contains a command ID, command type, key, value and optional client ID.

### `Engine` - the database as a whole

Found near the beginning of `src/engine.c`. It contains the hash table, pending command list, file paths, file handles and counters.

## 4. What is a hash table?

A hash table helps find a key quickly.

1. `fnv1a(key)` calculates a number from the key text.
2. `% table->cap` converts that number into a bucket index.
3. `table_find()` searches the linked list in that bucket.
4. If too many keys are stored, `table_grow()` doubles the bucket count and redistributes entries.

Two different keys can select the same bucket. This is called a **collision**. DurableKV handles collisions with a linked list (separate chaining).

Average lookup is close to O(1). In a very bad collision case, it can take O(n).

## 5. Which file should I open?

| File | Simple meaning | Open it when the question is about... |
|---|---|---|
| `platform.c` | Windows/Linux operating-system functions, threads and locks | locks, threads, file operations, ports/platform |
| `utilities.c` | reusable memory, buffer, checksum and text helpers | buffers, CRC32, encoding |
| `data_structures.c` | hash table and `Entry` / `Table` | keys, values, collisions, resizing, versions |
| `commands.c` | command types and saved command records | command IDs, command log format |
| `parsing.c` | validates typed commands and JSON | command syntax, arguments, invalid input |
| `engine.c` | applies commands and manages files/recovery | SET/GET/INCR/HSET, RUN, SAVE, persistence |
| `transactions.c` | client state, MULTI/EXEC/DISCARD/WATCH | transactions, clients, conflicts |
| `concurrency.c` | three-threaded counter experiment | lost updates, locks, retry logic |
| `http_server.c` | browser HTTP requests and API routes | endpoints, headers, HTTP responses |
| `tests.c` | automated tests | test cases and regression testing |
| `benchmark_main.c` | program `main()` and benchmark | startup arguments and benchmark |
| `durablekv.c` | includes the modules in the correct order | project build entry point |

### Why are the files separate but included by `durablekv.c`?

Each responsibility is kept in its own readable `.c` file. `durablekv.c` includes them in order as one translation unit. This is deliberate because the original implementation shares many `static` functions and variables between modules.

**Build the project by compiling `src/durablekv.c` only. Do not compile every `.c` file separately or use `gcc src\*.c`.** The provided `build.bat` does the correct thing.

## 6. Important functions to remember

| Function | What it does |
|---|---|
| `table_find()` | Finds a key in the hash table. |
| `table_put()` | Inserts a new key or replaces its value. |
| `table_del()` | Deletes a key. |
| `parse_user_line()` | Converts user text such as `SET a 1` into a `Cmd`. |
| `apply_write()` | Performs a write operation on the in-memory table. |
| `engine_submit()` | Saves commands to the pending file; does not execute them. |
| `engine_run()` | Executes the pending commands. |
| `engine_open()` | Loads files and reconstructs the database at startup. |
| `session_commands()` | Handles commands from one browser client and its transaction state. |
| `handle_client()` | Reads an HTTP request and routes it to the correct handler. |
| `serve()` | Starts the web server and worker threads. |
| `run_tests()` | Runs the automated test suite. |

## 7. Concurrency: how are lost updates prevented?

### Global read/write lock

The current engine uses one **global read/write lock**:

- `RLOCK()` / `RUNLOCK()` protect reads. Multiple readers may run together.
- `LOCK()` / `UNLOCK()` protect changes. Only one writer can hold the lock at a time.

This prevents two server write requests from changing the shared hash table at the same time. It is simple and safe, but it also means writes to different keys wait for one another. This version does **not** have a separate lock for each key.

### Atomic command versus unsafe GET then SET

Unsafe pattern:

```text
GET counter
# calculate value + 1 in the client
SET counter new_value
```

Two clients can read the same old value and overwrite one another.

Safer pattern:

```text
INCR counter
```

`INCR` reads and changes the value inside one server-side write operation protected by the engine lock.

### What does WATCH do?

`WATCH` is **optimistic conflict detection**, not a lock that makes another client wait.

1. `WATCH key` remembers the key's current/projected version.
2. The client buffers commands using `MULTI`.
3. `EXEC` queues the transaction as one block.
4. At `RUN`, `engine_run()` compares the watched version with the current version.
5. If another client changed the key, the transaction is aborted. The client should read the latest value and retry.

`Entry.ver` stores the version. `key_ver()` reads it.

## 8. Browser and HTTP API basics

The browser talks to the C server using HTTP. The main routes are:

| Method | Route | Purpose |
|---|---|---|
| GET | `/` | Send the browser page. |
| GET | `/api/hello` | Create/find the browser client ID. |
| GET | `/api/state` | Return current keys, pending commands, stats and clients. |
| GET | `/api/get?key=...` | Read one key. |
| GET | `/api/disk` | Return information about saved files. |
| POST | `/api/commands` | Submit typed commands. |
| POST | `/api/run` | Execute the shared pending queue. |
| POST | `/api/lab` | Run the concurrency experiment. |

`handle_client()` reads the request and selects the route. POST requests must include the `X-KV` header. The browser client ID is sent using `X-Client` or the `client` query parameter.

## 9. Persistence: which file does what?

| File | Purpose |
|---|---|
| `data/commands.txt` | accepted commands waiting for RUN |
| `data/store.txt` | executed command log; used to rebuild the database |
| `data/dump.rdb` | snapshot created by SAVE/BGSAVE |

Every log line has a command ID and CRC32 checksum. A partial/corrupt final line can be detected. A corruption in the middle is rejected rather than guessed.

## 10. C basics you need for this project

- `struct`: groups related fields together, like `Entry` or `Cmd`.
- `*pointer`: stores the address of another variable or structure.
- `->`: accesses a field through a pointer. `entry->val` means the `val` field of the entry pointed to by `entry`.
- `&variable`: gets the address of a variable.
- `NULL`: means a pointer does not point to an object.
- `malloc` / `calloc`: request memory. `free`: release memory.
- `if / else`: makes a decision.
- `for / while`: repeats code.
- `return`: exits a function and optionally sends a result back.
- `static` on a function or global variable: limits its visibility to this translation unit.

## 11. Build and test on Windows

Open PowerShell in the extracted project folder:

```powershell
.\build.bat
.\test.bat
.\run.bat
```

The test suite currently reports **186 passed, 0 failed** on the rebuilt source in the validation environment.

## 12. A short answer you can say to the evaluator

"DurableKV is a persistent key-value store written in C. The parser validates each command. The engine first saves accepted commands in a durable queue. When RUN is pressed, it executes them against an in-memory hash table and appends the executed commands to a checksummed log. On restart, the engine replays the log to rebuild the table. A global read/write lock protects shared data, while WATCH uses key versions to detect transaction conflicts."

Learn that explanation first. Then learn the function map above.
