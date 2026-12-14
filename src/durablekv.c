/*
 * DurableKV source layout
 * -----------------------
 * The implementation is organized by responsibility across the files below.
 * They are included in this order into ONE translation unit. This is
 * intentional: it preserves the original static functions, shared state,
 * initialization order, and behavior without changing function logic.
 *
 * Build using the existing build.bat (compile this file only).
 */

#include "platform.c"
#include "utilities.c"
#include "data_structures.c"
#include "commands.c"
#include "parsing.c"
#include "engine.c"
#include "transactions.c"
#include "concurrency.c"
#include "http_server.c"
#include "tests.c"
#include "benchmark_main.c"
