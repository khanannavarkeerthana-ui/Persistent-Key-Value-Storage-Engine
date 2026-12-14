/*
 * HASH TABLE
 * Stores the live key/value entries in memory using separate chaining.
 * Read this file to understand lookup, insertion, deletion and WATCH versions.
 */

typedef struct Entry {
    char *key;              /* The key name. */
    char *val;              /* The value stored for this key. */
    uint64_t ver;           /* ID of the last command that changed this key. */
    struct Entry *next;     /* Next entry in this bucket's linked list. */
} Entry;

typedef struct {
    Entry **b;              /* Array of bucket pointers. */
    size_t cap;             /* Number of buckets. */
    size_t count;           /* Number of keys stored. */
} Table;

/* Convert key text into a repeatable hash number. */
static uint32_t fnv1a(const char *key) {
    uint32_t hash = 2166136261u;

    while (*key) {
        hash ^= (unsigned char)*key;
        hash *= 16777619u;
        key++;
    }

    return hash;
}

/* Start with 1024 empty buckets. */
static void table_init(Table *table) {
    table->cap = 1024;
    table->count = 0;
    table->b = xcalloc(table->cap, sizeof(Entry *));
}

/* Find a key in the linked list belonging to its bucket. */
static Entry *table_find(Table *table, const char *key) {
    size_t bucket = fnv1a(key) % table->cap;
    Entry *entry = table->b[bucket];

    while (entry != NULL) {
        if (strcmp(entry->key, key) == 0) {
            return entry;
        }

        entry = entry->next;
    }

    return NULL;
}

/* Double the bucket array and move every entry to its new bucket. */
static void table_grow(Table *table) {
    size_t new_capacity = table->cap * 2;
    Entry **new_buckets = xcalloc(new_capacity, sizeof(Entry *));

    for (size_t i = 0; i < table->cap; i++) {
        Entry *entry = table->b[i];

        while (entry != NULL) {
            Entry *next_entry = entry->next;
            size_t new_bucket = fnv1a(entry->key) % new_capacity;

            entry->next = new_buckets[new_bucket];
            new_buckets[new_bucket] = entry;
            entry = next_entry;
        }
    }

    free(table->b);
    table->b = new_buckets;
    table->cap = new_capacity;
}

/* ID of the command currently being applied. */
static uint64_t g_stamp = 0;

/* Insert a key or replace its value. Save the key version for WATCH. */
static void table_put_ver(Table *table, const char *key,
                          const char *value, uint64_t version) {
    Entry *entry = table_find(table, key);

    /* If the key already exists, only replace its value and version. */
    if (entry != NULL) {
        free(entry->val);
        entry->val = xstrdup(value);
        entry->ver = version;
        return;
    }

    /* Grow before inserting when the table reaches 75% full. */
    if (table->count >= table->cap * 3 / 4) {
        table_grow(table);
    }

    /* Create a new entry and put it at the beginning of its bucket list. */
    entry = xcalloc(1, sizeof(Entry));
    entry->key = xstrdup(key);
    entry->val = xstrdup(value);
    entry->ver = version;

    size_t bucket = fnv1a(key) % table->cap;
    entry->next = table->b[bucket];
    table->b[bucket] = entry;
    table->count++;
}

/* Normal writes use the ID of the command currently being executed. */
static void table_put(Table *table, const char *key, const char *value) {
    table_put_ver(table, key, value, g_stamp);
}

/* Return a key's version. A key that does not exist has version zero. */
static uint64_t key_ver(Table *table, const char *key) {
    Entry *entry = table_find(table, key);
    return entry != NULL ? entry->ver : 0;
}

/* Remove a key from its bucket list. Return 1 if found, otherwise 0. */
static int table_del(Table *table, const char *key) {
    size_t bucket = fnv1a(key) % table->cap;
    Entry **link = &table->b[bucket];

    while (*link != NULL) {
        Entry *entry = *link;

        if (strcmp(entry->key, key) == 0) {
            *link = entry->next;
            free(entry->key);
            free(entry->val);
            free(entry);
            table->count--;
            return 1;
        }

        link = &entry->next;
    }

    return 0;
}

/* Free every entry and the bucket array. */
static void table_free(Table *table) {
    if (table->b == NULL) {
        return;
    }

    for (size_t i = 0; i < table->cap; i++) {
        Entry *entry = table->b[i];

        while (entry != NULL) {
            Entry *next_entry = entry->next;
            free(entry->key);
            free(entry->val);
            free(entry);
            entry = next_entry;
        }
    }

    free(table->b);
    table->b = NULL;
    table->cap = 0;
    table->count = 0;
}

/* Remove all keys and create a fresh empty table. */
static void table_clear(Table *table) {
    table_free(table);
    table_init(table);
}
