/* MAIN AND BENCHMARK: command-line options, test mode and server startup. */

/* -------------------------------------------------------------- benchmark */

static int run_bench(int N){
    Engine e;
    reset_dir("benchdata");
    engine_open(&e,"benchdata");
    printf("Benchmark with %d commands (each save is flushed to disk)\n\n",N);
    int single=N<500?N:500;
    double t=now_sec();
    for(int i=0;i<single;i++){
        char l[64];
        snprintf(l,sizeof l,"SET single%d value%d",i,i);
        submit_text(&e,l);
    }
    double d=now_sec()-t;
    printf("  Save 1-by-1 (flush every command): %6d cmds in %8.3f s  = %10.0f cmds/s\n",single,d,single/d);
    Cmd*cs=xcalloc((size_t)N,sizeof(Cmd));
    for(int i=0;i<N;i++){
        char k[32],v[48];
        snprintf(k,sizeof k,"key%d",i);
        snprintf(v,sizeof v,"value-number-%d",i);
        cs[i].t=C_PUT;
        cs[i].key=xstrdup(k);
        cs[i].val=xstrdup(v);
    }
    t=now_sec();
    engine_submit(&e,cs,(size_t)N);
    d=now_sec()-t;
    free(cs);
    printf("  Save as one batch (single flush):   %6d cmds in %8.3f s  = %10.0f cmds/s\n",N,d,N/d);
    t=now_sec();
    int ex=run_now(&e);
    d=now_sec()-t;
    printf("  RUN (execute + commit to store):    %6d cmds in %8.3f s  = %10.0f cmds/s\n",ex,d,ex/d);
    engine_close(&e);
    t=now_sec();
    engine_open(&e,"benchdata");
    d=now_sec()-t;
    printf("  Startup recovery (rebuild table):   %6lu keys in %8.3f s\n",(unsigned long)e.tbl.count,d);
    char k[32];
    int hits=0;
    int L=1000000;
    t=now_sec();
    for(int i=0;i<L;i++){
        snprintf(k,sizeof k,"key%d",i%N);
        if(table_find(&e.tbl,k)) hits++;
    }
    d=now_sec()-t;
    printf("  In-memory GET lookups:              %6d ops  in %8.3f s  = %10.0f ops/s (hits=%d)\n",L,d,L/d,hits);
    engine_close(&e);
    return 0;
}
int main(int argc,char**argv){
    setvbuf(stdout,NULL,_IONBF,0);
    crc_init();
    init_locks();
    int port=8080,browser=1,test=0,bench=0,N=10000;
    const char*dir="data";
    for(int i=1;i<argc;i++){
        if(!strcmp(argv[i],"--test")) test=1;
        else if(!strcmp(argv[i],"--bench")){
            bench=1;
            if(i+1<argc&&isdigit((unsigned char)argv[i+1][0])) N=atoi(argv[++i]);
        }
        else if(!strcmp(argv[i],"--port")&&i+1<argc) port=atoi(argv[++i]);
        else if(!strcmp(argv[i],"--data")&&i+1<argc) dir=argv[++i];
        else if(!strcmp(argv[i],"--no-browser")) browser=0;
        else if(!strcmp(argv[i],"--crash-after-lines")&&i+1<argc) g_crash_after=(unsigned long)atol(argv[++i]);
        else {
            printf("Usage: durablekv [--port N] [--data DIR] [--no-browser] | --test | --bench [N]\n");
            return 1;
        }
    }
    if(test) return run_tests();
    if(bench) return run_bench(N>0?N:10000);
    Engine e;
    if(engine_open(&e,dir)!=0){
        fprintf(stderr,"STARTUP ERROR: %s\n",e.err);
        return 1;
    }
    printf("Data folder: %s\nRecovered %lu stored keys, %lu pending commands waiting for RUN.\n",dir,(unsigned long)e.tbl.count,(unsigned long)e.pending.n);
    if(e.recovered_bytes) printf("Repaired %lld bytes of half-written data from an interrupted write.\n",e.recovered_bytes);
    return serve(&e,port,browser);
}
