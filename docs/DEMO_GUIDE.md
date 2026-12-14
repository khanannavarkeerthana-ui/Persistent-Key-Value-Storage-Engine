# DurableKV - single node, multiple clients, concurrency and transactions

## What was added
1. **Many clients on one node.** Every browser tab is a separate *client* (c1, c2, ...) with its own transaction buffer and WATCH list.
   All clients share the same data and the same durable queue. The page has a **Clients** panel that shows who is connected.
2. **Concurrency control.** The server handles every connection on its own thread. One engine lock protects the data:
   a **read-write lock** (many readers at once, or one writer). A *Concurrency lab* proves why this is needed.
3. **Transactions.** `MULTI ... EXEC` (atomic block), `DISCARD`, and `WATCH` (optimistic locking). The block is saved to disk together
   and is **all-or-nothing even if the power fails**.

## 5-minute demo for the teacher
| Step | What you do | What you say |
|------|-------------|--------------|
| 0 | `.\run.bat`, open the page | "One server process. Each tab is a client. The header shows my client id." |
| 1 | Click **Open another client (new tab)** | "Now two clients, c1 and c2, are connected. The Clients panel lists both." |
| 2 | Click **Demo 1: Atomic transaction** | "alice moves 30 between two accounts inside MULTI/EXEC. The two writes are saved as one block and run as one unit, so bob never sees one without the other." |
| 3 | Click **Demo 2: WATCH conflict** | "alice WATCHes a key, bob changes it, alice's transaction is ABORTED because the key version changed. She retries and it commits. This is optimistic locking: no lock is held while she thinks." |
| 4 | Click **Demo 3: five clients, 100 increments** | "Five clients write at the same time. The result is exactly 100: no lost update." |
| 5 | **Concurrency lab -> Run experiment** | "Same counter, three methods. Naive read-then-write loses most updates. An atomic command and the WATCH-retry method lose none." |
| 6 | Close the server. Double-click `crash_demo.bat`, queue `MULTI`, `SET a 1`, `SET b 2`, `SET c 3`, `EXEC`, press Run | "The server dies in the middle of writing the transaction to store.txt (a simulated power cut)." |
| 7 | Start `run.bat` again | "After restart no half transaction was applied (keys = 0) and the whole block is still queued. Run again: it commits exactly once." |
| 8 | `.\durablekv.exe --test` | "186 automated checks pass, including a multi-threaded stress test and the crash cases." |

## How it works (explain in this order)
**Architecture.** One process. A thread per connection (Winsock). A **client table** holds the sessions. The engines (parser, queue,
hash table, persistence) sit behind **one read-write lock**: `GET` requests share it; requests that change data (`/api/commands`, `/api/run`)
take it exclusively. Because everything that changes data runs under the exclusive lock, executions are **serial** (serializable).

**Deferred execution = a durable queue.** Commands from every client go to `commands.txt` (tagged with the client id). `RUN` executes the
whole queue in id order while holding the exclusive lock, then appends the executed commands to `store.txt` and empties `commands.txt`.

**Transactions.** `MULTI` starts buffering in the client's own memory. `EXEC` writes `[WATCH lines] MULTI cmd... EXEC` to `commands.txt` in **one write
and one flush** with consecutive ids, so another client's commands can never end up in the middle. At RUN the block executes as a unit and is logged
to `store.txt` with the same MULTI/EXEC brackets.

**WATCH (optimistic locking).** Every key has a **version = the id of the last command that wrote it** (rebuilt on restart from the log).
`WATCH k` records the version `k` will have after everything already queued. At RUN the engine compares: if another client wrote `k` in between,
the whole block is skipped and one `ABORT` line is logged. The client retries.

**Atomicity across a crash.** The loader treats a block without its `EXEC` as unfinished and removes it completely (from `store.txt` and from
`commands.txt`). Commands that were in a half-written `store.txt` block stay pending, so the retry runs them exactly once.

| ACID | How |
|------|-----|
| Atomicity | EXEC block is all-or-nothing, also after a crash (bracketed lines, incomplete block dropped) |
| Consistency | Commands are validated before they are queued; a bad command inside MULTI aborts the whole EXEC |
| Isolation | RUN holds the exclusive lock for the whole batch; WATCH detects conflicts between clients |
| Durability | Every queued line and every executed block is flushed (`_commit` / FlushFileBuffers) before the reply |

## Likely questions
* **Why a read-write lock instead of a mutex?** Reads never change data, so any number can run together; only writers need exclusivity.
* **Why not a lock per key?** Simpler and provably correct; the cost is that writers wait for each other. Per-key locks are the next step.
* **Is the lab realistic?** It uses the same hash table and version numbers on real threads; the naive method is exactly "GET, then SET".
* **Does a failed command inside a transaction roll back the others?** No, like Redis: commands are validated before EXEC; runtime errors (for example INCR on text) do not undo earlier commands.
* **What if two clients both RUN?** RUN takes the exclusive lock, so the second waits; the queue is shared, so the first RUN executes everyone's commands.
* **What are the limits?** One node, no replication. A key's version is rebuilt from the log, so after log compaction a WATCH may abort when it did not have to (safe, never wrong). Delete-and-recreate of a watched key between WATCH and RUN is not detected.
