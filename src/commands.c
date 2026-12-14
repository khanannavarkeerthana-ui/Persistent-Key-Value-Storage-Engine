/*
 * COMMAND MODEL
 * Defines the command IDs and the saved command-record format.
 * The parser creates Cmd values; the engine and log loader use them later.
 */

typedef enum {
    C_PUT,
    C_GET,
    C_DEL,
    C_SCAN,
    C_FIND,
    C_EXISTS,
    C_SAVE,
    C_BGSAVE,
    C_REWRITE,
    C_INCR,
    C_DECR,
    C_APPEND,
    C_STRLEN,
    C_DBSIZE,
    C_FLUSHALL,
    C_HSET,
    C_HGET,
    C_HDEL,
    C_HGETALL,
    C_HEXISTS,
    C_HLEN,
    C_HKEYS,
    C_HVALS,
    C_MSET,
    C_MGET,
    C_SETNX,
    C_WATCH,
    C_MULTI,
    C_EXEC,
    C_ABORT
} CType;

typedef struct {
    uint64_t id;        /* Unique command ID. */
    CType t;            /* Internal command type. */
    char *key;          /* Key being read or changed. */
    char *val;          /* Value or command arguments. */
    char *tag;          /* Browser client ID, when available. */
} Cmd;

typedef struct {
    Cmd *v;             /* Array of commands. */
    size_t n;           /* Number of commands currently stored. */
    size_t cap;         /* Allocated array capacity. */
} CmdList;

/* Keep old log names readable so existing data files can be recovered. */
static const struct {
    CType t;
    const char *name;
} OPS[] = {
    {C_PUT, "SET"},
    {C_GET, "GET"},
    {C_DEL, "DEL"},
    {C_SCAN, "KEYS"},
    {C_FIND, "FIND"},
    {C_EXISTS, "EXISTS"},
    {C_SAVE, "SAVE"},
    {C_BGSAVE, "BGSAVE"},
    {C_REWRITE, "BGREWRITEAOF"},
    {C_INCR, "INCR"},
    {C_DECR, "DECR"},
    {C_APPEND, "APPEND"},
    {C_STRLEN, "STRLEN"},
    {C_DBSIZE, "DBSIZE"},
    {C_FLUSHALL, "FLUSHALL"},
    {C_HSET, "HSET"},
    {C_HGET, "HGET"},
    {C_HDEL, "HDEL"},
    {C_HGETALL, "HGETALL"},
    {C_HEXISTS, "HEXISTS"},
    {C_HLEN, "HLEN"},
    {C_HKEYS, "HKEYS"},
    {C_HVALS, "HVALS"},
    {C_MSET, "MSET"},
    {C_MGET, "MGET"},
    {C_SETNX, "SETNX"},
    {C_WATCH, "WATCH"},
    {C_MULTI, "MULTI"},
    {C_EXEC, "EXEC"},
    {C_ABORT, "ABORT"},

    /* Older command spellings accepted only while reading saved logs. */
    {C_PUT, "PUT"},
    {C_SCAN, "SCN"},
    {C_FIND, "FND"}
};

/* Return the text name for an internal command type. */
static const char *opname(CType type) {
    for (size_t i = 0; i < sizeof(OPS) / sizeof(OPS[0]); i++) {
        if (OPS[i].t == type) {
            return OPS[i].name;
        }
    }

    return "?";
}

/* Release the memory owned by one command. */
static void cmd_free(Cmd *command) {
    free(command->key);
    free(command->val);
    free(command->tag);

    command->key = NULL;
    command->val = NULL;
    command->tag = NULL;
}

/* Add a command to a dynamic command list. */
static void list_push(CmdList *list, Cmd command) {
    if (list->n == list->cap) {
        list->cap = list->cap ? list->cap * 2 : 64;
        list->v = xrealloc(list->v, list->cap * sizeof(Cmd));
    }

    list->v[list->n] = command;
    list->n++;
}

/* Free every command but keep the allocated array for reuse. */
static void list_clear(CmdList *list) {
    for (size_t i = 0; i < list->n; i++) {
        cmd_free(&list->v[i]);
    }

    list->n = 0;
}

/* Free every command and the array itself. */
static void list_free(CmdList *list) {
    list_clear(list);
    free(list->v);
    list->v = NULL;
    list->cap = 0;
}

/*
 * Convert a Cmd into one durable log line:
 * ID, command name, key, value, optional client ID, checksum.
 */
static void format_line(Buf *output, const Cmd *command) {
    Buf line = {0};

    buf_printf(&line, "%llu\t%s\t",
               (unsigned long long)command->id, opname(command->t));

    enc(&line, command->key);
    buf_str(&line, "\t");

    if (command->val != NULL) {
        enc(&line, command->val);
    }

    if (command->tag != NULL && command->tag[0] != '\0') {
        buf_str(&line, "\t");
        enc(&line, command->tag);
    }

    uint32_t checksum = crc32b(line.p, line.n);
    buf_add(output, line.p, line.n);
    buf_printf(output, "\t%08x\n", (unsigned)checksum);

    free(line.p);
}

/*
 * Read one saved log line. Reject it if the checksum, ID, command name,
 * key, value or optional client field is invalid.
 */
static int parse_line(const char *line, size_t length, Cmd *output) {
    if (length < 12) {
        return -1;
    }

    /* The final 9 characters are TAB plus eight hexadecimal CRC digits. */
    size_t data_length = length - 9;
    if (line[data_length] != '\t') {
        return -1;
    }

    uint32_t expected_checksum = 0;
    for (int i = 0; i < 8; i++) {
        int digit = hexv(line[data_length + 1 + i]);
        if (digit < 0) {
            return -1;
        }
        expected_checksum = (expected_checksum << 4) | (uint32_t)digit;
    }

    if (crc32b(line, data_length) != expected_checksum) {
        return -1;
    }

    /* Split the data into four required fields and one optional client field. */
    const char *fields[5];
    size_t field_lengths[5];
    int field_count = 0;
    size_t start = 0;

    for (size_t i = 0; i <= data_length; i++) {
        if (i == data_length || line[i] == '\t') {
            if (field_count >= 5) {
                return -1;
            }

            fields[field_count] = line + start;
            field_lengths[field_count] = i - start;
            field_count++;
            start = i + 1;
        }
    }

    if ((field_count != 4 && field_count != 5) ||
        field_lengths[0] == 0 || field_lengths[0] > 19) {
        return -1;
    }

    /* The command ID must contain only decimal digits and must not be zero. */
    char id_text[24];
    memcpy(id_text, fields[0], field_lengths[0]);
    id_text[field_lengths[0]] = '\0';

    for (size_t i = 0; i < field_lengths[0]; i++) {
        if (!isdigit((unsigned char)id_text[i])) {
            return -1;
        }
    }

    uint64_t id = strtoull(id_text, NULL, 10);
    if (id == 0) {
        return -1;
    }

    /* Find the command type using its saved text name. */
    CType type = C_PUT;
    int known_command = 0;

    for (size_t i = 0; i < sizeof(OPS) / sizeof(OPS[0]); i++) {
        if (strlen(OPS[i].name) == field_lengths[1] &&
            memcmp(OPS[i].name, fields[1], field_lengths[1]) == 0) {
            type = OPS[i].t;
            known_command = 1;
            break;
        }
    }

    if (!known_command || field_lengths[2] == 0) {
        return -1;
    }

    char *key = dec(fields[2], field_lengths[2]);
    if (key == NULL) {
        return -1;
    }

    char *value = dec(fields[3], field_lengths[3]);
    if (value == NULL) {
        free(key);
        return -1;
    }

    /* These commands require a non-empty value in the saved record. */
    if ((type == C_PUT || type == C_FIND || type == C_APPEND ||
         type == C_SETNX || type == C_HSET || type == C_HDEL ||
         type == C_HGET || type == C_HEXISTS) && value[0] == '\0') {
        free(key);
        free(value);
        return -1;
    }

    char *client_id = NULL;
    if (field_count == 5 && field_lengths[4] > 0) {
        client_id = dec(fields[4], field_lengths[4]);
        if (client_id == NULL) {
            free(key);
            free(value);
            return -1;
        }
    }

    output->id = id;
    output->t = type;
    output->key = key;
    output->val = value;
    output->tag = client_id;

    return 0;
}
