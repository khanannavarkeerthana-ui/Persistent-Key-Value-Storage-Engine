# DurableKV - persistent key-value store with deferred execution

A Redis-style key-value engine written in C for Windows, with a browser console.
Commands are saved to disk the moment you press Enter and are executed only when you press Run.

## Run it (VS Code or File Explorer)
```
cd D:\DurableKV
.\run.bat
```
Open the address printed in the terminal (usually http://localhost:8080; if busy it uses 8081, 8082 ...).
Stop with Ctrl+C. Other options: `.\durablekv.exe --port 8090`, `--data D:\mydata`, `--no-browser`, `--test`, `--bench 20000`.
Rebuild (needs MinGW gcc): `.\build.bat`  or  `gcc -O2 -Wall -o durablekv.exe src\durablekv.c -lws2_32`

## Commands (Redis format)
| Command | Reply / meaning |
|---------|-----------------|
| `SET key value` | `OK`. Value is text or a JSON document: `SET user:1 {"name":"Asha","age":20}` |
| `GET key` | the value, or `(nil)` |
| `GET key field.path` | one field of a JSON document, e.g. `GET user:1 address.city` |
| `DEL key` | `(integer) 1` deleted, `(integer) 0` not found |
| `EXISTS key` | `(integer) 1` or `0` |
| `KEYS pattern` | matching keys; `*` any text, `?` one character |
| `DBSIZE` | number of keys |
| `INCR key` / `DECR key` | add / subtract 1 (missing key counts as 0); error if not a number |
| `APPEND key value` | add text to the end; replies with the new length |
| `STRLEN key` | length of the value |
| `FIND field.path value` | JSON documents whose field equals the value (custom) |
| `FLUSHALL` | delete every key |
| `SETNX key value` | set only if the key does not exist: `(integer) 1` set, `(integer) 0` already there |
| `MSET k v [k v ...]` | set several keys in one command: `MSET a 10 b 20` replies `OK` |
| `MGET k [k ...]` | read several keys: `MGET a b zz` lists the values, `(nil)` for a missing key |
| `HSET key field value [field value ...]` | create or update fields of a hash; replies with the number of NEW fields |
| `HGET key field` | one field, or `(nil)` |
| `HGETALL key` | every field and value |
| `HDEL key field [field ...]` | remove fields; replies with how many were removed |
| `HEXISTS key field` | `(integer) 1` or `0` |
| `HLEN key` / `HKEYS key` / `HVALS key` | number of fields / field names / values |
| `SAVE` | snapshot of the database to `data/dump.rdb` |
| `BGSAVE` | same snapshot, written by a background thread |
| `BGREWRITEAOF` | compact the log file `store.txt` |

Console-only commands: `RUN` (execute the queue), `PENDING`, `HELP`, `CLEAR`, `EXIT`.
Anything else is shown as an **INVALID COMMAND** with the reason and correct usage, and is never saved.
Commands are case-insensitive. Use "double quotes" for keys or values containing spaces.

## Hash versus ordinary string
A record stored as one string must be parsed and rebuilt to change a single value:
```
SET student:101 "name=Keerthana,age=20,department=CSAI"      (to change the age you must rewrite the whole string)
```
A hash keeps named fields, so one field can be changed on its own:
```
HSET student:101 name Keerthana age 20 department CSAI        -> (integer) 3   (3 new fields)
HSET student:101 age 21                                       -> (integer) 0   (changed an existing field)
HGET student:101 age                                          -> 21
HGETALL student:101                                           -> name = Keerthana / age = 21 / department = CSAI
HDEL student:101 department                                   -> (integer) 1
```
Inside DurableKV a hash is stored as a compact JSON object, e.g. `{"name":"Keerthana","age":21}`, so it is saved, replayed
after a restart and compacted like any other value, and can also be read with `GET student:101 age`.
Numbers are stored as numbers and everything else as text. A hash command on a plain-text key gives `WRONGTYPE`
(as in Redis), and deleting the last field removes the key.

## How it works
| File | Meaning |
|------|---------|
| `data/commands.txt` | ONLY commands typed but not run yet (the queue). Emptied after RUN. |
| `data/store.txt`    | Append-only log of executed commands (AOF-style). The database is rebuilt from it at startup. |
| `data/dump.rdb`     | Snapshot from SAVE / BGSAVE (same checksummed line format). |

* **Enter** = append to the queue file and flush it to disk (`_commit` / FlushFileBuffers). The database is untouched.
* **Run** = execute the queued commands in RAM, append them to store.txt, flush, empty the queue file.
* **Startup** = replay store.txt into the RAM hash table; commands still in the queue file are loaded back as pending.

## Safety
* Power off with unrun commands: they are already on disk and are all pending again after restart.
* Partial writes: each line has a CRC32; a half-written last line is detected and removed at startup.
* Crash during RUN: executed ids are in store.txt, so those commands are never run again.
* Duplicate execution: command ids only increase and are never reused.
* Corruption in the middle of a file is refused with a clear error instead of guessing.
* The server listens on 127.0.0.1 only; POST requests need an `X-KV` header.

## Source code (kept in separate files)
The code is organised by responsibility. Start with `docs/BEGINNER_START_HERE.md` before reading the source.

| File | What it does |
|---|---|
| `src/platform.c` | Windows/Linux file, socket, thread and lock helpers |
| `src/utilities.c` | Dynamic buffers, memory helpers, CRC32 and text encoding |
| `src/data_structures.c` | `Entry`, `Table`, hash function, lookup, insert, delete and resize |
| `src/commands.c` | Command types, command names and command-list helpers |
| `src/parsing.c` | Command grammar, argument validation and JSON parsing |
| `src/engine.c` | Write commands, hash fields, queue execution, persistence and recovery |
| `src/transactions.c` | Client state, `MULTI`, `EXEC`, `DISCARD` and `WATCH` |
| `src/concurrency.c` | Multi-threaded lost-update demonstration |
| `src/http_server.c` | HTTP server, API handlers and request routing |
| `src/tests.c` | Automated regression tests |
| `src/benchmark_main.c` | `main()`, command-line options and benchmark |
| `src/durablekv.c` | Includes the modules above in the required order |

**Build rule:** the modules are separate files, but they are included by `src/durablekv.c` as one translation unit. This keeps shared `static` functions and variables working. Run `.\build.bat` or `gcc -O2 -Wall -Wextra -o durablekv.exe src\durablekv.c -lws2_32`. Do not compile every module separately with `gcc src\*.c`.

## Tests and benchmark
`.\test.bat` runs 186 automated checks. `.\bench.bat` measures save, run, recovery and lookup speed.

## Folder layout
```text
DurableKV/
  durablekv.exe
  run.bat  build.bat  test.bat  bench.bat  crash_demo.bat
  src/              separate C source modules listed above
  web/index.html    browser console
  docs/             demo and beginner coding guides
  data/             created on first run
  README.md
```

## Multi-client, concurrency and transactions (new)
* Each browser tab is a **client** (c1, c2, ...). The **Clients** panel shows state, queued commands and transaction results per client.
* **Transactions:** `WATCH key`, `MULTI`, `EXEC`, `DISCARD`. `EXEC` saves the buffered commands as ONE atomic block; it runs as a unit at RUN and is
  all-or-nothing even across a power cut. If a WATCHed key was changed by another client, the block is ABORTED (nothing runs) and the client retries.
* **Concurrency:** one thread per connection, one engine **read-write lock** (readers share, writers are exclusive). The **Concurrency lab** compares
  naive read-then-write (loses updates), an atomic command and WATCH-with-retry.
* **Crash demo:** `crash_demo.bat` (server option `--crash-after-lines N`) simulates a power cut in the middle of writing a transaction.
* Read **docs/DEMO_GUIDE.md** for the 5-minute demo script, the explanation and likely questions.


## Evaluation preparation
1. Read `docs/BEGINNER_START_HERE.md` first.
2. Read `docs/TRICKY_MODIFICATIONS_AND_MCQS.md` and attempt the questions before checking the answers.
3. Read `docs/DEMO_GUIDE.md` for the multi-client and concurrency demonstration.

The source files remain separate under `src/`. `src/durablekv.c` includes them in the required order as one translation unit; compile only that entry file using `build.bat`.
