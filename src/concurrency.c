/*
 * CONCURRENCY LAB
 * Multiple client threads try to increase the same counter.
 * The lab compares an unsafe update, an atomic update and WATCH with retry.
 */

static Table g_lab_tbl;
static int g_lab_init = 0;
static int g_lab_running = 0;
static int g_lab_done = 0;
static long long g_lab_retries = 0;
static uint64_t g_lab_ver = 0;

typedef struct {
    int mode;
    int ops;
} LabJob;

/* Read the current counter and its version. Caller must hold LAB_LOCK. */
static void lab_get(long long *value, uint64_t *version) {
    Entry *entry = table_find(&g_lab_tbl, "counter");

    *value = entry != NULL ? atoll(entry->val) : 0;
    *version = entry != NULL ? entry->ver : 0;
}

/* Store the counter and give it a new version. Caller must hold LAB_LOCK. */
static void lab_put(long long value) {
    char text[32];

    snprintf(text, sizeof(text), "%lld", value);
    g_lab_ver++;
    table_put_ver(&g_lab_tbl, "counter", text, g_lab_ver);
}

/* One worker performs 'ops' increments using the selected mode. */
static void lab_worker(void *argument) {
    LabJob *job = (LabJob *)argument;
    long long old_value;
    long long current_value;
    uint64_t old_version;
    uint64_t current_version;

    for (int i = 0; i < job->ops; i++) {
        if (job->mode == 0) {
            /* UNSAFE: reading and writing happen under separate locks. */
            LAB_LOCK();
            lab_get(&old_value, &old_version);
            LAB_UNLOCK();

            yield_cpu();

            LAB_LOCK();
            lab_put(old_value + 1);
            LAB_UNLOCK();
        }
        else if (job->mode == 1) {
            /* ATOMIC: read and write happen during the same lock period. */
            LAB_LOCK();
            lab_get(&old_value, &old_version);
            lab_put(old_value + 1);
            LAB_UNLOCK();
        }
        else {
            /* OPTIMISTIC: update only if the version is still unchanged. */
            for (;;) {
                LAB_LOCK();
                lab_get(&old_value, &old_version);
                LAB_UNLOCK();

                yield_cpu();

                LAB_LOCK();
                lab_get(&current_value, &current_version);

                if (current_version == old_version) {
                    lab_put(old_value + 1);
                    LAB_UNLOCK();
                    break;
                }

                /* Someone changed the counter, so retry with its latest value. */
                g_lab_retries++;
                LAB_UNLOCK();
            }
        }
    }

    LAB_LOCK();
    g_lab_done++;
    LAB_UNLOCK();
    free(job);
}

/* Run the three modes and return their results as JSON for the browser. */
static int lab_run(int clients, int ops, Buf *output) {
    if (clients < 2) clients = 2;
    if (clients > 32) clients = 32;
    if (ops < 1) ops = 1;
    if (ops > 5000) ops = 5000;

    LAB_LOCK();

    if (g_lab_running) {
        LAB_UNLOCK();
        return -1;
    }

    g_lab_running = 1;

    if (!g_lab_init) {
        table_init(&g_lab_tbl);
        g_lab_init = 1;
    }

    LAB_UNLOCK();

    const char *mode_names[3] = {"naive", "atomic", "optimistic"};
    const char *mode_titles[3] = {
        "Naive: read and write separately",
        "Atomic: read and write inside one lock",
        "Optimistic: compare version and retry if changed"
    };

    long long expected = (long long)clients * ops;
    buf_printf(output,
               "{\"clients\":%d,\"ops\":%d,\"expected\":%lld,\"results\":[",
               clients, ops, expected);

    for (int mode = 0; mode < 3; mode++) {
        /* Start this experiment with a fresh counter. */
        LAB_LOCK();
        table_clear(&g_lab_tbl);
        g_lab_ver = 0;
        g_lab_retries = 0;
        g_lab_done = 0;
        LAB_UNLOCK();

        double start_time = now_sec();

        /* Create one worker thread for every client. */
        for (int i = 0; i < clients; i++) {
            LabJob *job = (LabJob *)xcalloc(1, sizeof(LabJob));
            job->mode = mode;
            job->ops = ops;

            if (start_thread(lab_worker, job) != 0) {
                free(job);
                LAB_LOCK();
                g_lab_done++;
                LAB_UNLOCK();
            }
        }

        /* Wait until every worker reports that it has finished. */
        for (;;) {
            LAB_LOCK();
            int finished = g_lab_done;
            LAB_UNLOCK();

            if (finished >= clients) {
                break;
            }

            sleep_ms(2);
        }

        double elapsed_ms = (now_sec() - start_time) * 1000.0;
        long long actual_value;
        uint64_t final_version;
        long long retry_count;

        LAB_LOCK();
        lab_get(&actual_value, &final_version);
        retry_count = g_lab_retries;
        LAB_UNLOCK();

        if (mode > 0) {
            buf_str(output, ",");
        }

        buf_printf(output,
                   "{\"mode\":\"%s\",\"title\":\"%s\",\"actual\":%lld,\"lost\":%lld,\"retries\":%lld,\"ms\":%.1f}",
                   mode_names[mode], mode_titles[mode], actual_value,
                   expected - actual_value, retry_count, elapsed_ms);
    }

    buf_str(output, "]}");

    LAB_LOCK();
    g_lab_running = 0;
    LAB_UNLOCK();

    return 0;
}
