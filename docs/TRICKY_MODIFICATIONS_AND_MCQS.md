# DurableKV - Tricky Coding Modifications and MCQ Practice

Use this after `BEGINNER_START_HERE.md`. The locations below refer to function names, not fixed line numbers.

## Part A - How to approach an unexpected modification

Before changing code, answer these questions:

1. Is the request about **input syntax**, **command behaviour**, **storage**, **HTTP**, or **concurrency**?
2. Which file owns that responsibility?
3. Does the command need to be parsed, executed, logged and replayed?
4. What should happen for a missing key, invalid value or duplicate field?
5. Which test proves the change works after a restart?

For a new normal database command, the common path is:

```text
commands.c      add an internal command type/name if required
parsing.c       recognise the command and validate its arguments
engine.c        implement the actual read/write behaviour
transactions.c  include the command in WATCH's write-key detection if it writes keys
 tests.c        add tests for normal input, edge cases and restart
```

Not every modification needs all these files. Do not edit files that are unrelated to the feature.

## Part B - Common tricky modifications

### 1. Change the maximum key length

Find `#define MAX_KEY 256` in `src/platform.c`. Change the number. `parse_user_line()` uses this constant to reject keys that are too long.

**Trick:** changing the constant does not change the maximum value size. That is `MAX_VALUE`.

### 2. Change the maximum value length

Find `#define MAX_VALUE 4096` in `src/platform.c`. Some operations also check this limit when building a new value, such as `APPEND` and `HSET`.

**Trick:** input validation and result-size validation are both important. Do not remove the result-size checks.

### 3. Change the initial hash-table size

In `table_init()` in `src/data_structures.c`, find:

```c
t->cap = 1024;
```

This is the initial number of buckets. `table_grow()` doubles the capacity. `table_put_ver()` triggers growth when the table reaches 75% full:

```c
if (t->count >= t->cap * 3 / 4) {
    table_grow(t);
}
```

**Trick:** capacity is the number of buckets; count is the number of stored keys. They are not the same.

### 4. Change the default server port

In `main()` in `src/benchmark_main.c`, find:

```c
int port = 8080;
```

Change the default. The `--port` command-line option can still override it.

### 5. Change how many clients/operations the concurrency lab allows

Find `lab_run()` in `src/concurrency.c`. It clamps `clients` to 2..32 and `ops` to 1..5000. Change the limits carefully; very large values can create too many threads or take a long time.

### 6. Preserve other fields when changing one hash field

Use `HSET`, not `SET`:

```text
HSET student:101 age 21
```

The `C_HSET` case in `apply_write()` parses the existing object, searches for the field, replaces only that field's value, and writes the object back. Other fields remain.

**Trick:** `SET student:101 ...` replaces the entire key value. `HSET` changes one or more fields inside the hash.

### 7. Add a simple new write command (example: INCRBY)

This is a multi-file change. Use existing `INCR` / `DECR` as the pattern.

1. Add a new command type in `CType` in `commands.c`.
2. Add its external name to `OPS` in `commands.c`.
3. Recognise the word and parse its arguments in `parse_user_line()` in `parsing.c`.
4. Implement the value change in `apply_write()` in `engine.c`.
5. Add the key to `cmd_writes_key()` in `transactions.c` so WATCH projection knows it changes that key.
6. Add tests in `run_tests()` in `tests.c`.

**Trick:** if you forget step 5, WATCH may not correctly predict the version of a key that is changed by the new command while it is waiting in the queue.

### 8. Add an HTTP API endpoint

1. Write a handler near `api_get()`, `api_commands()` or `api_run()` in `http_server.c`.
2. Validate the request parameters and return a useful 400 error for bad input.
3. Add a route in `handle_client()`.
4. For shared engine reads, use the read lock. For shared engine writes, use the write lock.
5. Update `web/index.html` only if the browser UI needs a button or display for the new route.

**Trick:** adding a handler function alone does not make a route available. `handle_client()` must route the request to it.

### 9. Make a command reject a missing argument

Find the command's branch in `parse_user_line()`. Use `next_token()` to read each required argument and reject if it returns 1 (no token) or -1 (invalid token). Do not wait until `apply_write()` to discover that required input is missing.

### 10. Make a write command safe for WATCH

Find `cmd_writes_key()` in `transactions.c`. Add the new write command to the correct `switch` case and compare its key with the watched key.

**Trick:** WATCH is not a mutex. It checks whether a key's version changed before the transaction runs.

### 11. Add a regression test

Find `run_tests()` in `tests.c`. Use the existing `CHECK(condition, "short explanation")` macro. For a persistence-related change, close the engine, reopen it and check that the expected value remains.

**Trick:** a command passing before restart does not prove that the persistence/recovery path works.

### 12. Change the default browser/server behaviour

Find `main()` in `benchmark_main.c`. It handles `--test`, `--bench`, `--port`, `--data`, `--no-browser`, and `--crash-after-lines`. Keep the argument parsing and help text consistent when adding a new option.

## Part C - Tricky MCQs

Try to answer each question before opening the answer.

1. When a user types `SET a 10`, what happens immediately?
   - A. The hash table changes immediately.
   - B. The command is validated and saved as pending.
   - C. `store.txt` is rewritten as a snapshot.
   - D. The server restarts.
   **Answer: B.** The database changes when RUN executes the pending queue.

2. Which function parses a command typed by the user?
   - A. `table_find()`
   - B. `parse_user_line()`
   - C. `engine_open()`
   - D. `respond_json()`
   **Answer: B.** It converts input text into a `Cmd`.

3. Which function changes a key's value in the in-memory table for normal write commands?
   - A. `apply_write()`
   - B. `serve()`
   - C. `parse_line()`
   - D. `run_bench()`
   **Answer: A.** It performs the write operation and calls hash-table helpers.

4. What does `Entry.next` represent?
   - A. Next command ID.
   - B. Next server port.
   - C. Next entry in the same bucket's linked list.
   - D. Next file name.
   **Answer: C.** It implements separate chaining for collisions.

5. What happens when two keys have the same hash bucket?
   - A. One key is discarded.
   - B. Both can be stored in that bucket's linked list.
   - C. The server stops.
   - D. Their values are merged.
   **Answer: B.** This is a hash collision handled by chaining.

6. What does `table_grow()` do?
   - A. Doubles the number of buckets and redistributes entries.
   - B. Doubles every value.
   - C. Deletes old keys.
   - D. Compacts `store.txt`.
   **Answer: A.** It grows the bucket array when the table is sufficiently full.

7. What does `Entry.ver` store?
   - A. Value length.
   - B. Number of connected clients.
   - C. ID/version of the last command that wrote the key.
   - D. Hash bucket index.
   **Answer: C.** WATCH compares this version.

8. Does WATCH hold a key lock while the client thinks?
   - A. Yes, always.
   - B. No, it remembers a version and checks it later.
   - C. It locks the entire disk.
   - D. It prevents all GET requests.
   **Answer: B.** WATCH is optimistic conflict detection.

9. Which operation is safer for incrementing a shared counter?
   - A. GET, calculate in browser, SET.
   - B. INCR.
   - C. GET twice.
   - D. Save a screenshot.
   **Answer: B.** INCR is executed as one protected server-side write operation.

10. Which file contains commands waiting for RUN?
    - A. `dump.rdb`
    - B. `store.txt`
    - C. `commands.txt`
    - D. `index.html`
    **Answer: C.** It is the durable pending queue.

11. Which file is replayed to rebuild the database after restart?
    - A. `store.txt`
    - B. `index.html`
    - C. `build.bat`
    - D. `bench.bat`
    **Answer: A.** It contains executed commands.

12. What is CRC32 used for in the log?
    - A. Encryption.
    - B. User authentication.
    - C. Detecting accidental corruption/incomplete records.
    - D. Hash-table resizing.
    **Answer: C.** CRC32 is an integrity check, not encryption.

13. What is the purpose of `engine_open()`?
    - A. Open the browser.
    - B. Load saved records and reconstruct the in-memory table.
    - C. Parse a single HTTP request.
    - D. Start the benchmark.
    **Answer: B.** It performs startup recovery.

14. What is the purpose of `engine_submit()`?
    - A. Execute all commands immediately.
    - B. Save commands to the pending queue and assign IDs.
    - C. Delete the hash table.
    - D. Open a TCP port.
    **Answer: B.** It saves commands; RUN executes them later.

15. What does `engine_run()` do?
    - A. Runs pending commands in order.
    - B. Formats source code.
    - C. Creates a new browser tab.
    - D. Changes the server port.
    **Answer: A.** It applies queued commands and records results.

16. What lock is used for read-only engine endpoints?
    - A. Exclusive write lock.
    - B. Shared read lock (`RLOCK`).
    - C. No synchronization is ever needed.
    - D. A file checksum.
    **Answer: B.** Multiple readers can share the read lock.

17. Can two write requests modify the shared engine at exactly the same time in this version?
    - A. Yes, because each key has its own lock.
    - B. No, the global write lock serializes writers.
    - C. Only when the keys are different.
    - D. Only after restart.
    **Answer: B.** This version uses one global engine read/write lock, not per-key locks.

18. If `HSET student:101 age 21` runs, what should happen to `name`?
    - A. It is deleted.
    - B. It stays unchanged.
    - C. The whole key is deleted.
    - D. It becomes 21.
    **Answer: B.** HSET updates the named field only.

19. If the key exists as plain text and HSET is attempted, what is expected?
    - A. Convert the text to a hash silently.
    - B. Return WRONGTYPE.
    - C. Restart the server.
    - D. Delete the key.
    **Answer: B.** Hash commands reject a non-hash value.

20. If a new command writes a key, why may `cmd_writes_key()` need updating?
    - A. To change the port.
    - B. To let WATCH projection know that the queued command changes the key.
    - C. To change the browser title.
    - D. To change CRC32.
    **Answer: B.** Otherwise projected versions can be incorrect.

21. If a command is recognised by the parser but no value changes after RUN, which function should be checked next?
    - A. `apply_write()` / command execution path.
    - B. `kv_mkdir()` only.
    - C. `serve_index()` only.
    - D. `now_sec()`.
    **Answer: A.** Parsing acceptance and execution are separate stages.

22. If a new API handler exists but the URL returns 404, what should be checked?
    - A. `handle_client()` route selection.
    - B. Hash function FNV constants.
    - C. `CRC32` polynomial.
    - D. `table_grow()`.
    **Answer: A.** The request must be routed to the handler.

23. What should a persistence test do after checking a value?
    - A. Only print the value.
    - B. Close and reopen the engine, then check the value again.
    - C. Delete `store.txt`.
    - D. Change the browser font.
    **Answer: B.** This verifies recovery, not just the current RAM state.

24. Why should the source modules not be compiled separately with `gcc src\*.c`?
    - A. The files contain HTML.
    - B. They are included by `durablekv.c` as one translation unit and share static definitions.
    - C. The compiler cannot compile C files.
    - D. Each file is a different program.
    **Answer: B.** Compile `src/durablekv.c` only using `build.bat`.

25. What does the concurrency lab's naive method demonstrate?
    - A. It is always the fastest and safest.
    - B. Separate read and write steps can lose updates.
    - C. CRC32 is broken.
    - D. Hash collisions delete keys.
    **Answer: B.** Other clients can read the same old value before either write occurs.

## Part D - Short coding exercises to practise

Try these in order. First explain the expected result, then find the function, then make the smallest change, then run `test.bat`.

1. Change `MAX_KEY` from 256 to 128. Test a 128-character key and a 129-character key.
2. Change the initial hash capacity from 1024 to 16. Insert enough keys to trigger `table_grow()` and check that all keys remain.
3. Store a hash with three fields, update one field with HSET, and prove the other two fields remain.
4. Try HSET on a key created with SET. Explain why WRONGTYPE is returned.
5. Run INCR on a missing key, then on a text value. Explain both results.
6. Use WATCH, then let another client change the same key before RUN. Explain why EXEC aborts.
7. Use WATCH on one key while another client changes a different key. Explain why the watched transaction can still commit.
8. Add a test that saves a key, closes the engine, reopens it and verifies the value.
9. Change the default port to 8090 and still test `--port 8088`.
10. Add a simple GET-only HTTP endpoint. Add both its handler and route; return 400 when its required query parameter is missing.

## Part E - The five facts most likely to prevent a tricky mistake

1. **SET replaces a whole value; HSET changes fields inside a hash.**
2. **Entering a command saves it; RUN executes it.**
3. **INCR is safer than client-side GET followed by SET.**
4. **WATCH checks versions; it does not make clients wait on a per-key lock.**
5. **After modifying a command, test normal execution, invalid input, and restart recovery.**
