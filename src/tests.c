/* TEST SUITE: automated checks for commands, persistence, transactions and concurrency. */

/* -------------------------------------------------------------- self-test */

static int g_pass=0,g_fail=0;
#define CHECK(c,msg) do{ if(c){ g_pass++; printf("  [PASS] %s\n",msg);} else { g_fail++; printf("  [FAIL] %s  (line %d)\n",msg,__LINE__);} }while(0)

static void reset_dir(const char*d){
    char p[300];
    kv_mkdir(d);
    snprintf(p,sizeof p,"%s/commands.txt",d);
    remove(p);
    snprintf(p,sizeof p,"%s/store.txt",d);
    remove(p);
}

static int submit_text(Engine*e,const char*txt){
    Cmd c;
    char er[128];
    if(parse_user_line(txt,&c,er,sizeof er)!=0) return -1;
    return engine_submit(e,&c,1);
}

static const char *getv(Engine*e,const char*k){
    Entry*x=table_find(&e->tbl,k);
    return x?x->val:NULL;
}

static int run_now(Engine*e){
    Buf r={
        0
    }
    ;
    size_t n=0;
    int rc=engine_run(e,&r,&n);
    free(r.p);
    return rc==0?(int)n:-1;
}

static long long fsize(const char*p){
    FILE*f=fopen(p,"rb");
    if(!f) return -1;
    fseek(f,0,SEEK_END);
    long long n=ftell(f);
    fclose(f);
    return n;
}

static int count_lines(const char*p){
    FILE*f=fopen(p,"rb");
    int n=0,c;
    if(!f) return -1;
    while((c=fgetc(f))!=EOF) if(c=='\n') n++;
    fclose(f);
    return n;
}

static void wait_bg(Engine*e){
    for(int i=0;i<300&&e->bg_running;i++) kv_sleep_ms(10);
}

static void append_raw(const char*path,const char*s){
    FILE*f=fopen(path,"ab");
    fwrite(s,1,strlen(s),f);
    fclose(f);
}

static void keep_first_lines(const char*src,const char*dst,int k,int extra_bytes){
    FILE*f=fopen(src,"rb");
    Buf d={
        0
    }
    ;
    char t[4096];
    size_t r;
    while((r=fread(t,1,sizeof t,f))>0) buf_add(&d,t,r);
    fclose(f);
    size_t pos=0;
    for(int i=0;i<k;i++){
        char*nl=memchr(d.p+pos,'\n',d.n-pos);
        pos=(size_t)(nl-d.p)+1;
    }
    f=fopen(dst,"wb");
    fwrite(d.p,1,pos+(size_t)extra_bytes,f);
    fclose(f);
    free(d.p);
}

static char *sess(Engine*e,const char*cid,const char*text){
    Buf o={
        0
    }
    ;
    session_commands(e,cid,text,strlen(text),&o);
    if(!o.p) buf_str(&o,"");
    return o.p;
}

static int sess_has(Engine*e,const char*cid,const char*text,const char*needle){
    char*r=sess(e,cid,text);
    int ok=strstr(r,needle)!=NULL;
    free(r);
    return ok;
}

static char *run_out(Engine*e){
    Buf r={
        0
    }
    ;
    size_t n=0;
    engine_run(e,&r,&n);
    if(!r.p) buf_str(&r,"");
    return r.p;
}

static int file_contains(const char*path,const char*needle){
    FILE*f=fopen(path,"rb");
    if(!f) return 0;
    Buf d={
        0
    }
    ;
    char t[4096];
    size_t r;
    while((r=fread(t,1,sizeof t,f))>0) buf_add(&d,t,r);
    fclose(f);
    int ok=d.p&&strstr(d.p,needle)!=NULL;
    free(d.p);
    return ok;
}
typedef struct {
    Engine*e;
    int idx,n;
}
StressJob;

static int g_st_done=0;
static volatile int g_rw_phase=0;

static void stress_worker(void*a){
    StressJob*j=(StressJob*)a;
    char cid[16];
    snprintf(cid,sizeof cid,"c%d",j->idx+1);
    for(int i=0;i<j->n;i++){
        Buf o={
            0
        }
        ;
        LOCK();
        session_commands(j->e,cid,"INCR hits\n",10,&o);
        UNLOCK();
        free(o.p);
        if(i%20==19){
            Buf r={
                0
            }
            ;
            size_t ex=0;
            LOCK();
            engine_run(j->e,&r,&ex);
            UNLOCK();
            free(r.p);
        }
    }
    LAB_LOCK();
    g_st_done++;
    LAB_UNLOCK();
    free(j);
}

static void rw_reader(void*a){
    (void)a;
    RLOCK();
    g_rw_phase=1;
    sleep_ms(200);
    g_rw_phase=2;
    RUNLOCK();
}

static long long lab_val(const char*json,const char*mode){
    char pat[48];
    snprintf(pat,sizeof pat,"\"mode\":\"%s\"",mode);
    const char*p=strstr(json,pat);
    if(!p) return -1;
    p=strstr(p,"\"actual\":");
    return p?atoll(p+9):-1;
}

static int run_tests(void){
    const char*D="testdata";
    Engine e;
    char p[300];
    printf("Test 1: saving commands does not change the database\n");
    reset_dir(D);
    CHECK(engine_open(&e,D)==0,"open empty database");
    submit_text(&e,"SET name Alice");
    submit_text(&e,"SET city Hubballi");
    submit_text(&e,"SET note hello big world");
    CHECK(getv(&e,"name")==NULL,"GET name is still empty before RUN");
    CHECK(e.pending.n==3&&e.tbl.count==0,"3 pending, 0 keys");
    printf("Test 2: RUN executes pending commands once\n");
    CHECK(run_now(&e)==3,"RUN executed 3");
    CHECK(getv(&e,"name")&&!strcmp(getv(&e,"name"),"Alice"),"name = Alice");
    CHECK(!strcmp(getv(&e,"note"),"hello big world"),"value with spaces kept");
    CHECK(run_now(&e)==0,"second RUN executes nothing (no duplicates)");
    printf("Test 3: restart rebuilds hash table from store.txt\n");
    engine_close(&e);
    CHECK(engine_open(&e,D)==0,"reopen");
    CHECK(e.tbl.count==3&&e.pending.n==0,"3 keys, 0 pending after restart");
    CHECK(run_now(&e)==0,"RUN after restart: nothing to redo");
    printf("Test 4: pending commands survive restart, database untouched until RUN\n");
    submit_text(&e,"DEL city");
    submit_text(&e,"GET name");
    submit_text(&e,"SET name Bob");
    engine_close(&e);
    engine_open(&e,D);
    CHECK(e.pending.n==3,"3 pending recovered");
    CHECK(!strcmp(getv(&e,"name"),"Alice"),"name still Alice");
    submit_text(&e,"SET extra 1");
    CHECK(e.pending.n==4,"can keep adding after restart");
    CHECK(run_now(&e)==4,"RUN executed 4");
    CHECK(!strcmp(getv(&e,"name"),"Bob")&&!getv(&e,"city"),"SET/DEL applied in order");
    printf("Test 5: torn write at end of commands.txt\n");
    engine_close(&e);
    append_raw(e.cpath,"9\tSET\tzz");
    CHECK(engine_open(&e,D)==0,"open with half-written line");
    CHECK(e.recovered_bytes>0,"torn bytes removed");
    submit_text(&e,"SET k v");
    engine_close(&e);
    engine_open(&e,D);
    CHECK(e.pending.n==1&&e.next_id>0,"new command saved cleanly after repair");
    printf("Test 6: bad checksum on last line / torn store.txt\n");
    engine_close(&e);
    append_raw(e.cpath,"99\tSET\tx\ty\t00000000\n");
    append_raw(e.spath,"55\tSET\tq");
    CHECK(engine_open(&e,D)==0,"open with corrupt last lines");
    CHECK(e.pending.n==1&&!getv(&e,"x"),"corrupt line ignored");
    run_now(&e);
    CHECK(!strcmp(getv(&e,"k"),"v"),"RUN still works");
    engine_close(&e);
    printf("Test 7: crash in the middle of RUN\n");
    reset_dir("testdata2");
    engine_open(&e,"testdata2");
    for(int i=1;i<=5;i++){
        char t[32];
        snprintf(t,sizeof t,"SET k%d v%d",i,i);
        submit_text(&e,t);
    }
    engine_close(&e);
    snprintf(p,sizeof p,"testdata2/store.txt");
    keep_first_lines("testdata2/commands.txt",p,2,7);
    /* 2 full lines + half a line */
    CHECK(engine_open(&e,"testdata2")==0,"open after simulated crash");
    CHECK(e.pending.n==3,"3 commands still pending");
    CHECK(getv(&e,"k2")&&!getv(&e,"k3"),"k1,k2 applied; k3 not");
    CHECK(count_lines("testdata2/commands.txt")==3,"commands.txt cleaned: only the 3 unrun commands remain");
    CHECK(run_now(&e)==3,"RUN finishes remaining 3");
    engine_close(&e);
    engine_open(&e,"testdata2");
    CHECK(e.tbl.count==5&&e.pending.n==0,"all 5 applied exactly once");
    engine_close(&e);
    printf("Test 8: corruption in the middle is refused, not guessed\n");
    reset_dir("testdata3");
    engine_open(&e,"testdata3");
    submit_text(&e,"SET a 1");
    submit_text(&e,"SET b 2");
    submit_text(&e,"SET c 3");
    engine_close(&e);
    {
        FILE*f=fopen("testdata3/commands.txt","r+b");
        fseek(f,4,SEEK_SET);
        fputc('X',f);
        fclose(f);
    }
    CHECK(engine_open(&e,"testdata3")!=0,"open fails with clear error");
    printf("         -> %s\n",e.err);
    printf("Test 9: invalid commands are rejected\n");
    {
        const char*bad[]={
            "SET","SET k","FOO k v","DEL a b","DEL","SET k \x01x"
        }
        ;
        char er[128];
        Cmd c;
        int ok=1;
        for(size_t i=0;i<sizeof bad/sizeof*bad;i++){
            if(parse_user_line(bad[i],&c,er,sizeof er)>=0){
                ok=0;
                printf("    accepted: %s\n",bad[i]);
            }
        }
        CHECK(ok,"7 invalid lines rejected");
        char longk[400];
        memset(longk,'a',300);
        longk[300]=0;
        char line[500];
        snprintf(line,sizeof line,"GET %s",longk);
        CHECK(parse_user_line(line,&c,er,sizeof er)<0,"key over 256 bytes rejected");
        CHECK(parse_user_line("   ",&c,er,sizeof er)==1,"blank line skipped");
    }
    printf("Test 10: special characters round-trip\n");
    reset_dir("testdata4");
    engine_open(&e,"testdata4");
    submit_text(&e,"set k%x say \"quoted\" 100% caf\xc3\xa9 \\ back");
    run_now(&e);
    engine_close(&e);
    engine_open(&e,"testdata4");
    CHECK(getv(&e,"k%x")&&!strcmp(getv(&e,"k%x"),"say \"quoted\" 100% caf\xc3\xa9 \\ back"),"value identical after restart");
    engine_close(&e);
    printf("Test 11: 5000 commands, restart, RUN\n");
    reset_dir("testdata5");
    engine_open(&e,"testdata5");
    {
        Cmd*cs=xcalloc(5000,sizeof(Cmd));
        for(int i=0;i<5000;i++){
            char k[32],v[32];
            snprintf(k,sizeof k,"key%d",i);
            snprintf(v,sizeof v,"val%d",i);
            cs[i].t=C_PUT;
            cs[i].key=xstrdup(k);
            cs[i].val=xstrdup(v);
        }
        engine_submit(&e,cs,5000);
        free(cs);
    }
    engine_close(&e);
    engine_open(&e,"testdata5");
    CHECK(e.pending.n==5000,"5000 pending after restart");
    CHECK(run_now(&e)==5000,"RUN executed 5000");
    engine_close(&e);
    engine_open(&e,"testdata5");
    CHECK(e.tbl.count==5000&&!strcmp(getv(&e,"key4999"),"val4999"),"5000 keys rebuilt from store.txt");
    engine_close(&e);
    printf("Test 12: commands.txt is empty after RUN, holds only unrun commands\n");
    reset_dir("testdata6");
    engine_open(&e,"testdata6");
    for(int i=1;i<=100;i++){
        char t[32];
        snprintf(t,sizeof t,"SET n%d %d",i,i);
        submit_text(&e,t);
    }
    CHECK(count_lines("testdata6/commands.txt")==100,"100 unrun commands are in commands.txt");
    engine_close(&e);
    engine_open(&e,"testdata6");
    /* power off + restart */
    CHECK(e.pending.n==100&&e.tbl.count==0,"after restart all 100 still waiting, database untouched");
    {
        Buf keep={
            0
        }
        ;
        FILE*f=fopen("testdata6/commands.txt","rb");
        char t[4096];
        size_t r;
        while((r=fread(t,1,sizeof t,f))>0) buf_add(&keep,t,r);
        fclose(f);
        CHECK(run_now(&e)==100,"RUN executed 100");
        CHECK(fsize("testdata6/commands.txt")==0,"commands.txt is now empty");
        engine_close(&e);
        f=fopen("testdata6/commands.txt","wb");
        fwrite(keep.p,1,keep.n,f);
        fclose(f);
        /* simulate crash before cleanup */
        CHECK(engine_open(&e,"testdata6")==0,"reopen after crash between store write and cleanup");
        CHECK(e.pending.n==0&&e.tbl.count==100,"nothing executed twice, 100 keys");
        CHECK(fsize("testdata6/commands.txt")==0,"stale commands removed");
        free(keep.p);
    }
    submit_text(&e,"SET after 1");
    CHECK(e.next_id==102&&e.pending.n==1,"new ids continue correctly (no reuse)");
    engine_close(&e);
    printf("Test 13: parser - quotes, JSON validation, grammar errors\n");
    {
        Cmd c;
        char er[160];
        CHECK(parse_user_line("SET \"my key\" \"hello world\"",&c,er,sizeof er)==0&&!strcmp(c.key,"my key")&&!strcmp(c.val,"hello world"),"quoted key and quoted value");
        cmd_free(&c);
        CHECK(parse_user_line("SET \"a\\\"b\" x",&c,er,sizeof er)==0&&!strcmp(c.key,"a\"b"),"escaped quote inside quotes");
        cmd_free(&c);
        CHECK(parse_user_line("set u {\"a\" : 1 , \"b\":[1, 2 ,{\"c\":null}] }",&c,er,sizeof er)==0&&!strcmp(c.val,"{\"a\":1,\"b\":[1,2,{\"c\":null}]}"),"JSON accepted and compacted");
        cmd_free(&c);
        const char*badj[]={
            "SET u {\"a\":}","SET u {\"a\":1","SET u [1,2,]","SET u {a:1}","SET u {\"a\":01}","SET u {\"a\":1} extra","SET u {\"a\":\"x}","SET k \"unclosed","SET k \"a\" b","FIND age","KEYS","GET a b c","FOO"
        }
        ;
        int allbad=1;
        for(size_t i=0;i<sizeof badj/sizeof*badj;i++){
            if(parse_user_line(badj[i],&c,er,sizeof er)>=0){
                allbad=0;
                printf("    accepted: %s\n",badj[i]);
                cmd_free(&c);
            }
        }
        CHECK(allbad,"13 malformed lines rejected with an error message");
        parse_user_line("SET u {\"a\":}",&c,er,sizeof er);
        printf("         e.g. -> %s\n",er);
    }
    printf("Test 14: NoSQL documents - field GET, SCAN, FIND, restart\n");
    reset_dir("testdata7");
    engine_open(&e,"testdata7");
    submit_text(&e,"SET user:1 {\"name\":\"Keerthana\",\"age\":20,\"address\":{\"city\":\"Hubballi\"},\"skills\":[\"C\",\"Java\"]}");
    submit_text(&e,"SET user:2 {\"name\":\"Suchitra\",\"age\":21,\"address\":{\"city\":\"Dharwad\"}}");
    submit_text(&e,"SET user:3 {\"name\":\"Ramappa\",\"age\":20,\"address\":{\"city\":\"Hubballi\"}}");
    submit_text(&e,"SET plain hello world");
    submit_text(&e,"SET other:1 {\"age\":20}");
    run_now(&e);
    engine_close(&e);
    engine_open(&e,"testdata7");
    CHECK(e.tbl.count==5&&getv(&e,"user:1")&&getv(&e,"user:1")[0]=='{',"documents rebuilt from store.txt after restart");
    {
        const char*q[]={
            "GET user:1 address.city","GET user:1 skills.1","GET user:1 nope","GET plain x","KEYS user:*","FIND age 20","FIND address.city Hubballi","FIND name Suchitra","GET user:2"
        }
        ;
        const char*want[]={
            "\\\"Hubballi\\\"","\\\"Java\\\"","field not found","not a document","3 keys","3 matches","2 matches","1 match","Dharwad"
        }
        ;
        for(size_t i=0;i<sizeof q/sizeof*q;i++){
            Buf r={
                0
            }
            ;
            size_t n=0;
            submit_text(&e,q[i]);
            engine_run(&e,&r,&n);
            char msg[96];
            snprintf(msg,sizeof msg,"%s -> %s",q[i],want[i]);
            CHECK(r.p&&strstr(r.p,want[i]),msg);
            free(r.p);
        }
    }
    {
        Buf r={
            0
        }
        ;
        size_t n=0;
        submit_text(&e,"KEYS user:*");
        engine_run(&e,&r,&n);
        CHECK(r.p&&strstr(r.p,"user:1")&&strstr(r.p,"user:3")&&!strstr(r.p,"other:1"),"KEYS user:* lists only matching keys");
        free(r.p);
    }
    engine_close(&e);
    engine_open(&e,"testdata7");
    CHECK(e.pending.n==0&&e.tbl.count==5,"query commands replay safely after restart");
    engine_close(&e);
    printf("Test 15: Redis-style commands, replies and invalid-command handling\n");
    reset_dir("testdata8");
    engine_open(&e,"testdata8");
    {
        const char*q[]={
            "SET name Keerthana","GET name","GET missing","EXISTS name","EXISTS missing","DEL name","DEL name","KEYS *"
        }
        ;
        const char*want[]={
            "\"status\":\"OK\"","Keerthana","(nil)","(integer) 1","(integer) 0","(integer) 1","(integer) 0","(empty list)"
        }
        ;
        for(size_t i=0;i<sizeof q/sizeof*q;i++){
            Buf r={
                0
            }
            ;
            size_t n=0;
            submit_text(&e,q[i]);
            engine_run(&e,&r,&n);
            char msg[96];
            snprintf(msg,sizeof msg,"%s -> %s",q[i],want[i]);
            CHECK(r.p&&strstr(r.p,want[i]),msg);
            free(r.p);
        }
    }
    submit_text(&e,"SET user:1 a");
    submit_text(&e,"SET user:22 b");
    submit_text(&e,"SET xuser:1 c");
    run_now(&e);
    {
        Buf r={
            0
        }
        ;
        size_t n=0;
        submit_text(&e,"KEYS user:?");
        engine_run(&e,&r,&n);
        CHECK(r.p&&strstr(r.p,"user:1")&&!strstr(r.p,"user:22")&&!strstr(r.p,"xuser"),"KEYS user:? matches one character only");
        free(r.p);
        r.p=NULL;
        r.n=r.cap=0;
        submit_text(&e,"KEYS *:1");
        engine_run(&e,&r,&n);
        CHECK(r.p&&strstr(r.p,"xuser:1")&&strstr(r.p,"user:1")&&!strstr(r.p,"user:22"),"KEYS *:1 matches by suffix");
        free(r.p);
    }
    {
        Cmd c;
        char er[160];
        CHECK(parse_user_line("PUT k v",&c,er,sizeof er)<0&&strstr(er,"SET"),"old name PUT is invalid (hint: SET)");
        CHECK(parse_user_line("DELETE k",&c,er,sizeof er)<0&&strstr(er,"DEL"),"old name DELETE is invalid (hint: DEL)");
        CHECK(parse_user_line("SCAN user:",&c,er,sizeof er)<0&&strstr(er,"KEYS"),"old name SCAN is invalid (hint: KEYS)");
        CHECK(parse_user_line("hello world",&c,er,sizeof er)<0&&strstr(er,"invalid command"),"random text is an invalid command");
        CHECK(parse_user_line("set a b",&c,er,sizeof er)==0,"commands are case-insensitive (set = SET)");
        cmd_free(&c);
    }
    engine_close(&e);
    printf("Test 16: SAVE, BGSAVE, BGREWRITEAOF\n");
    reset_dir("testdata9");
    remove("testdata9/dump.rdb");
    engine_open(&e,"testdata9");
    submit_text(&e,"SET a 1");
    submit_text(&e,"SET b 2");
    submit_text(&e,"SET c 3");
    submit_text(&e,"DEL b");
    submit_text(&e,"SET a 10");
    run_now(&e);
    CHECK(count_lines("testdata9/store.txt")==5,"store.txt has 5 lines before anything else");
    {
        Buf r={
            0
        }
        ;
        size_t n=0;
        submit_text(&e,"SAVE");
        engine_run(&e,&r,&n);
        CHECK(r.p&&strstr(r.p,"\"status\":\"OK\""),"SAVE replies OK");
        free(r.p);
    }
    CHECK(count_lines("testdata9/dump.rdb")==2,"dump.rdb holds the 2 live keys (a, c)");
    {
        CmdList dl={
            0
        }
        ;
        long long g=0,dr=0;
        char er[128];
        CHECK(load_log("testdata9/dump.rdb",&dl,&g,&dr,er,sizeof er)==0&&dl.n==2,"dump.rdb is a valid checksummed file");
        list_free(&dl);
    }
    remove("testdata9/dump.rdb");
    {
        Buf r={
            0
        }
        ;
        size_t n=0;
        submit_text(&e,"BGSAVE");
        engine_run(&e,&r,&n);
        CHECK(r.p&&strstr(r.p,"Background saving started"),"BGSAVE starts in the background");
        free(r.p);
    }
    wait_bg(&e);
    CHECK(count_lines("testdata9/dump.rdb")==2,"BGSAVE finished: dump.rdb has 2 keys");
    CHECK(count_lines("testdata9/store.txt")==7,"store.txt now 7 lines (5 + SAVE + BGSAVE)");
    {
        Buf r={
            0
        }
        ;
        size_t n=0;
        submit_text(&e,"BGREWRITEAOF");
        engine_run(&e,&r,&n);
        CHECK(r.p&&strstr(r.p,"compacted to 2 lines"),"BGREWRITEAOF compacts store.txt");
        free(r.p);
    }
    CHECK(count_lines("testdata9/store.txt")==2,"store.txt: 7 lines -> 2 (one MSET of the live keys + marker)");
    engine_close(&e);
    engine_open(&e,"testdata9");
    CHECK(e.tbl.count==2&&!strcmp(getv(&e,"a"),"10")&&!strcmp(getv(&e,"c"),"3")&&!getv(&e,"b"),"restart after compaction: same data");
    CHECK(e.pending.n==0&&run_now(&e)==0,"nothing runs twice after compaction");
    submit_text(&e,"SET d 4");
    run_now(&e);
    engine_close(&e);
    engine_open(&e,"testdata9");
    CHECK(e.tbl.count==3&&!strcmp(getv(&e,"d"),"4")&&!strcmp(getv(&e,"a"),"10"),"new writes after compaction survive restart");
    engine_close(&e);
    reset_dir("testdata10");
    engine_open(&e,"testdata10");
    {
        const char*q[]={
            "SET a 1","SET a 2","DEL a","SET b 3","BGREWRITEAOF","SET c 4"
        }
        ;
        for(size_t i=0;i<6;i++) submit_text(&e,q[i]);
    }
    CHECK(run_now(&e)==6,"BGREWRITEAOF in the middle of a RUN batch");
    CHECK(count_lines("testdata10/store.txt")==3,"store.txt = MSET(b) + marker + c (3 lines)");
    engine_close(&e);
    engine_open(&e,"testdata10");
    CHECK(e.tbl.count==2&&getv(&e,"b")&&getv(&e,"c")&&!getv(&e,"a")&&e.pending.n==0,"mid-batch compaction restarts to the right state");
    engine_close(&e);
    {
        Cmd c;
        char er[160];
        CHECK(parse_user_line("SAVE now",&c,er,sizeof er)<0&&strstr(er,"no arguments"),"SAVE with arguments is invalid");
        CHECK(parse_user_line("bgsave",&c,er,sizeof er)==0,"bgsave (lowercase) accepted");
        cmd_free(&c);
    }
    printf("Test 17: INCR, DECR, APPEND, STRLEN, DBSIZE, FLUSHALL\n");
    reset_dir("testdata11");
    engine_open(&e,"testdata11");
    {
        const char*q[]={
            "INCR hits","INCR hits","DECR hits","INCR hits","SET s hello","APPEND s \" world\"","STRLEN s","STRLEN none","SET word abc","INCR word","DBSIZE"
        }
        ;
        const char*want[]={
            "(integer) 1","(integer) 2","(integer) 1","(integer) 2","OK","(integer) 11","(integer) 11","(integer) 0","OK","ERR value is not an integer","(integer) 3"
        }
        ;
        for(size_t i=0;i<sizeof q/sizeof*q;i++){
            Buf r={
                0
            }
            ;
            size_t n=0;
            submit_text(&e,q[i]);
            engine_run(&e,&r,&n);
            char msg[96];
            snprintf(msg,sizeof msg,"%s -> %s",q[i],want[i]);
            CHECK(r.p&&strstr(r.p,want[i]),msg);
            free(r.p);
        }
    }
    engine_close(&e);
    engine_open(&e,"testdata11");
    CHECK(!strcmp(getv(&e,"hits"),"2")&&!strcmp(getv(&e,"s"),"hello world")&&!strcmp(getv(&e,"word"),"abc"),"counters and appended text replay correctly after restart");
    submit_text(&e,"INCR hits");
    submit_text(&e,"BGREWRITEAOF");
    run_now(&e);
    engine_close(&e);
    engine_open(&e,"testdata11");
    CHECK(!strcmp(getv(&e,"hits"),"3")&&e.tbl.count==3,"INCR survives compaction + restart");
    submit_text(&e,"FLUSHALL");
    run_now(&e);
    CHECK(e.tbl.count==0,"FLUSHALL empties the database");
    engine_close(&e);
    engine_open(&e,"testdata11");
    CHECK(e.tbl.count==0&&e.pending.n==0,"FLUSHALL is remembered after restart");
    submit_text(&e,"SET x 1");
    run_now(&e);
    CHECK(e.tbl.count==1,"database usable after FLUSHALL");
    engine_close(&e);
    {
        Cmd c;
        char er[160];
        const char*bad[]={
            "DBSIZE x","INCR","APPEND k","FLUSHALL now","STRLEN a b"
        }
        ;
        int ok=1;
        for(size_t i=0;i<sizeof bad/sizeof*bad;i++) if(parse_user_line(bad[i],&c,er,sizeof er)>=0){
            ok=0;
            printf("    accepted: %s\n",bad[i]);
        }
        CHECK(ok,"wrong arguments for the new commands are rejected");
    }
    printf("Test 18: hashes - HSET, HGET, HDEL, HGETALL, HEXISTS, HLEN, HKEYS, HVALS\n");
    reset_dir("testdata12");
    engine_open(&e,"testdata12");
    {
        const char*q[]={
            "HSET student:101 name Keerthana age 20 department CSAI","HSET student:101 age 21","HGET student:101 age","HGET student:101 name",
            "HLEN student:101","HEXISTS student:101 age","HEXISTS student:101 zip","HGET student:101 zip","HGETALL student:101","HKEYS student:101","HVALS student:101",
            "HDEL student:101 department zip","HLEN student:101","HGET nokey f","HLEN nokey","HGETALL nokey",
            "SET s hello","HSET s a b","HGET s a","HSET p full \"Keerthana S\"","HGET p full"
        }
        ;
        const char*want[]={
            "(integer) 3","(integer) 0","\"value\":\"21\"","\"value\":\"Keerthana\"","(integer) 3","(integer) 1","(integer) 0","(nil)",
            "age = 21\\u000adepartment = CSAI","name\\u000aage\\u000adepartment","Keerthana\\u000a21\\u000aCSAI","(integer) 1","(integer) 2","(nil)","(integer) 0","(empty list)",
            "OK","WRONGTYPE","WRONGTYPE","(integer) 1","\"value\":\"Keerthana S\""
        }
        ;
        for(size_t i=0;i<sizeof q/sizeof*q;i++){
            Buf r={
                0
            }
            ;
            size_t n=0;
            submit_text(&e,q[i]);
            engine_run(&e,&r,&n);
            char msg[110];
            snprintf(msg,sizeof msg,"%s -> %.30s",q[i],want[i]);
            CHECK(r.p&&strstr(r.p,want[i]),msg);
            free(r.p);
        }
    }
    CHECK(getv(&e,"student:101")&&!strcmp(getv(&e,"student:101"),"{\"name\":\"Keerthana\",\"age\":21}"),"hash stored as one compact record; only the age field changed");
    engine_close(&e);
    engine_open(&e,"testdata12");
    CHECK(!strcmp(getv(&e,"student:101"),"{\"name\":\"Keerthana\",\"age\":21}"),"hash identical after restart (replay)");
    submit_text(&e,"HSET student:101 age 22");
    submit_text(&e,"BGREWRITEAOF");
    run_now(&e);
    engine_close(&e);
    engine_open(&e,"testdata12");
    CHECK(!strcmp(getv(&e,"student:101"),"{\"name\":\"Keerthana\",\"age\":22}"),"hash survives compaction + restart");
    {
        Buf r={
            0
        }
        ;
        size_t n=0;
        submit_text(&e,"GET student:101 age");
        engine_run(&e,&r,&n);
        CHECK(r.p&&strstr(r.p,"22"),"a hash can also be read as a JSON document");
        free(r.p);
    }
    submit_text(&e,"HSET n zip 0560 zip2 560");
    run_now(&e);
    CHECK(!strcmp(getv(&e,"n"),"{\"zip\":\"0560\",\"zip2\":560}"),"numbers stored as numbers, other text as strings");
    {
        Buf r={
            0
        }
        ;
        size_t n=0;
        submit_text(&e,"HDEL student:101 name age");
        engine_run(&e,&r,&n);
        CHECK(r.p&&strstr(r.p,"(integer) 2")&&!getv(&e,"student:101"),"deleting the last field removes the key (like Redis)");
        free(r.p);
    }
    {
        Buf r={
            0
        }
        ;
        size_t n=0;
        submit_text(&e,"SET d {\"a\":1}");
        submit_text(&e,"APPEND d x");
        engine_run(&e,&r,&n);
        CHECK(r.p&&strstr(r.p,"invalid JSON document")&&!strcmp(getv(&e,"d"),"{\"a\":1}"),"APPEND cannot break a JSON document");
        free(r.p);
    }
    {
        Cmd c;
        char er[160];
        const char*bad[]={
            "HSET k","HSET k f","HSET k f v g","HGET k","HGET k f g","HDEL k","HLEN","HGETALL a b","HSET k \"\" v","SET k \"{abc\""
        }
        ;
        int ok=1;
        for(size_t i=0;i<sizeof bad/sizeof*bad;i++) if(parse_user_line(bad[i],&c,er,sizeof er)>=0){
            ok=0;
            printf("    accepted: %s\n",bad[i]);
        }
        CHECK(ok,"10 malformed hash/JSON commands rejected");
    }
    engine_close(&e);
    printf("Test 19: MSET, MGET, SETNX and compaction with many keys\n");
    reset_dir("testdata13");
    engine_open(&e,"testdata13");
    {
        const char*q[]={
            "MSET a 10 b 20","MGET a b zz","SETNX name Rahul","SETNX name Other","MSET \"k 1\" \"v 1\" j {\"a\":1}"
        }
        ;
        const char*want[]={
            "OK","3 values","(integer) 1","(integer) 0","OK"
        }
        ;
        for(size_t i=0;i<sizeof q/sizeof*q;i++){
            Buf r={
                0
            }
            ;
            size_t n=0;
            submit_text(&e,q[i]);
            engine_run(&e,&r,&n);
            char msg[120];
            snprintf(msg,sizeof msg,"%s -> %s",q[i],want[i]);
            CHECK(r.p&&strstr(r.p,want[i]),msg);
            free(r.p);
        }
    }
    {
        Buf r={
            0
        }
        ;
        size_t n=0;
        submit_text(&e,"MGET a b zz");
        engine_run(&e,&r,&n);
        CHECK(r.p&&strstr(r.p,"10\\u000a20\\u000a(nil)"),"MGET lists values in order, (nil) for a missing key");
        free(r.p);
    }
    CHECK(!strcmp(getv(&e,"name"),"Rahul")&&!strcmp(getv(&e,"a"),"10")&&!strcmp(getv(&e,"k 1"),"v 1")&&!strcmp(getv(&e,"j"),"{\"a\":1}"),"SETNX kept the first value; MSET stored every pair");
    engine_close(&e);
    engine_open(&e,"testdata13");
    CHECK(e.tbl.count==5&&!strcmp(getv(&e,"b"),"20")&&!strcmp(getv(&e,"j"),"{\"a\":1}"),"MSET / SETNX replay correctly after restart");
    engine_close(&e);
    reset_dir("testdata14");
    engine_open(&e,"testdata14");
    {
        static char big[20000];
        int off=snprintf(big,sizeof big,"MSET");
        for(int i=0;i<200;i++) off+=snprintf(big+off,sizeof big-(size_t)off," k%d value%d",i,i);
        submit_text(&e,big);
        run_now(&e);
        CHECK(e.tbl.count==200,"one MSET created 200 keys");
    }
    submit_text(&e,"HSET h f 1");
    submit_text(&e,"BGREWRITEAOF");
    run_now(&e);
    CHECK(count_lines("testdata14/store.txt")==2,"BGREWRITEAOF works even when one command made many keys");
    engine_close(&e);
    engine_open(&e,"testdata14");
    CHECK(e.tbl.count==201&&!strcmp(getv(&e,"k199"),"value199")&&getv(&e,"h")&&getv(&e,"h")[0]=='{',"all 201 keys (strings and a hash) survive compaction + restart");
    engine_close(&e);
    {
        Cmd c;
        char er[160];
        const char*bad[]={
            "MSET a","MSET","MGET","SETNX k","MSET a {bad","SETNX k \"{abc\"","MSET a \"\""
        }
        ;
        int ok=1;
        for(size_t i=0;i<sizeof bad/sizeof*bad;i++) if(parse_user_line(bad[i],&c,er,sizeof er)>=0){
            ok=0;
            printf("    accepted: %s\n",bad[i]);
        }
        CHECK(ok,"7 malformed MSET / MGET / SETNX lines are rejected");
        parse_user_line("MSET a",&c,er,sizeof er);
        printf("         e.g. -> %s\n",er);
    }
    printf("Test 20: transactions - MULTI / EXEC / DISCARD (atomic block, saved together)\n");
    reset_dir("testdata20");
    engine_open(&e,"testdata20");
    {
        char*r=sess(&e,"c1","MULTI\nSET a 1\nINCR n\nEXEC\n");
        CHECK(strstr(r,"\"saved\":2")&&strstr(r,"ONE atomic block"),"EXEC queues the buffered commands as one block");
        free(r);
    }
    CHECK(e.pending.n==4&&e.pending.v[0].t==C_MULTI&&e.pending.v[3].t==C_EXEC&&e.pending.v[1].id==e.pending.v[0].id+1,"saved as MULTI + 2 commands + EXEC with consecutive ids");
    CHECK(!getv(&e,"a"),"nothing executed before RUN");
    {
        char*r=run_out(&e);
        CHECK(strstr(r,"transaction committed (2 commands")&&strstr(r,"\"client\":\"c1\""),"RUN commits the whole block");
        free(r);
    }
    CHECK(!strcmp(getv(&e,"a"),"1")&&!strcmp(getv(&e,"n"),"1")&&e.tx_committed==1,"both commands applied");
    CHECK(count_lines("testdata20/store.txt")==4&&file_contains("testdata20/store.txt","MULTI"),"store.txt holds MULTI, SET, INCR, EXEC");
    engine_close(&e);
    engine_open(&e,"testdata20");
    CHECK(!strcmp(getv(&e,"a"),"1")&&e.pending.n==0,"restart replays the committed block");
    CHECK(sess_has(&e,"c2","EXEC\n","EXEC without MULTI"),"EXEC without MULTI is an error");
    CHECK(sess_has(&e,"c2","MULTI\nMULTI\n","can not be nested"),"MULTI cannot be nested");
    free(sess(&e,"c2","DISCARD\n"));
    CHECK(sess_has(&e,"c2","MULTI\nSET x 1\nFOO bar\nEXEC\n","EXECABORT")&&e.pending.n==0,"an invalid command inside MULTI makes EXEC abort, nothing is queued");
    CHECK(sess_has(&e,"c2","MULTI\nSAVE\n","not allowed inside MULTI"),"SAVE is not allowed inside a transaction");
    free(sess(&e,"c2","DISCARD\n"));
    CHECK(sess_has(&e,"c2","MULTI\nSET x 1\nDISCARD\n","transaction discarded")&&e.pending.n==0,"DISCARD throws the buffer away");
    engine_close(&e);
    printf("Test 21: WATCH - optimistic locking between clients\n");
    reset_dir("testdata21");
    engine_open(&e,"testdata21");
    submit_text(&e,"SET k 1");
    run_now(&e);
    free(sess(&e,"c1","WATCH k\n"));
    free(sess(&e,"c2","SET k 2\n"));
    free(sess(&e,"c1","MULTI\nSET k 3\nEXEC\n"));
    {
        char*r=run_out(&e);
        CHECK(strstr(r,"changed by another client")&&strstr(r,"ABORTED"),"RUN aborts the transaction: client c2 changed the watched key first");
        free(r);
    }
    CHECK(!strcmp(getv(&e,"k"),"2")&&e.tx_aborted==1&&e.tx_committed==0,"c2's value kept, c1's block not executed at all");
    CHECK(file_contains("testdata21/store.txt","ABORT"),"an ABORT line records that the block was consumed");
    engine_close(&e);
    engine_open(&e,"testdata21");
    CHECK(!strcmp(getv(&e,"k"),"2")&&e.pending.n==0,"after restart: value 2, nothing pending (the aborted block is not re-run)");
    free(sess(&e,"c1","WATCH k\nMULTI\nSET k 9\nEXEC\n"));
    {
        char*r=run_out(&e);
        CHECK(strstr(r,"transaction committed")&&!strcmp(getv(&e,"k"),"9"),"nobody touched the key: transaction commits");
        free(r);
    }
    free(sess(&e,"c1","SET k 10\nWATCH k\nMULTI\nINCR k\nEXEC\n"));
    {
        char*r=run_out(&e);
        CHECK(strstr(r,"transaction committed")&&!strcmp(getv(&e,"k"),"11"),"the client's own earlier queued write is not a conflict");
        free(r);
    }
    engine_close(&e);
    printf("Test 22: a transaction is all-or-nothing, even across a crash\n");
    reset_dir("testdata22");
    engine_open(&e,"testdata22");
    free(sess(&e,"c1","MULTI\nSET a 1\nSET b 2\nINCR n\nEXEC\n"));
    engine_close(&e);
    keep_first_lines("testdata22/commands.txt","testdata22/store.txt",2,7);
    CHECK(engine_open(&e,"testdata22")==0,"open after a power cut in the middle of RUN (MULTI + 1 command + half a line in store.txt)");
    CHECK(e.pending.n==5&&!getv(&e,"a")&&fsize("testdata22/store.txt")==0,"the half-written block was removed completely; all 5 lines are pending again");
    {
        char*r=run_out(&e);
        free(r);
    }
    CHECK(!strcmp(getv(&e,"a"),"1")&&!strcmp(getv(&e,"b"),"2")&&!strcmp(getv(&e,"n"),"1"),"RUN again: the block commits exactly once");
    engine_close(&e);
    reset_dir("testdata22b");
    engine_open(&e,"testdata22b");
    free(sess(&e,"c1","MULTI\nSET a 1\nSET b 2\nEXEC\n"));
    engine_close(&e);
    keep_first_lines("testdata22b/commands.txt","testdata22b/commands.txt",3,5);
    CHECK(engine_open(&e,"testdata22b")==0&&e.pending.n==0&&e.recovered_bytes>0,"a block cut in half in commands.txt was never acknowledged: dropped");
    engine_close(&e);
    printf("Test 23: many clients on one node\n");
    reset_dir("testdata23");
    engine_open(&e,"testdata23");
    char id1[20],id2[20];
    CLK_LOCK();
    {
        Client*a=client_touch(NULL);
        snprintf(id1,sizeof id1,"%s",a->id);
        Client*b=client_touch(NULL);
        snprintf(id2,sizeof id2,"%s",b->id);
        CHECK(strcmp(id1,id2)!=0,"each new client gets its own id");
        CHECK(client_touch(id1)==a,"the same id finds the same session");
        Client*bad=client_touch("bad id!");
        CHECK(strcmp(bad->id,"bad id!")!=0,"an invalid id is replaced by a fresh one");
    }
    CLK_UNLOCK();
    free(sess(&e,id1,"SET from1 x\n"));
    free(sess(&e,id2,"SET from2 y\n"));
    CHECK(e.pending.n==2&&e.pending.v[0].tag&&!strcmp(e.pending.v[0].tag,id1)&&!strcmp(e.pending.v[1].tag,id2),"each queued command remembers the client that typed it");
    engine_close(&e);
    engine_open(&e,"testdata23");
    CHECK(e.pending.n==2&&e.pending.v[1].tag&&!strcmp(e.pending.v[1].tag,id2),"...and so does the queue file after a restart");
    {
        Buf o={
            0
        }
        ;
        CLK_LOCK();
        clients_json(&o);
        CLK_UNLOCK();
        CHECK(o.p&&strstr(o.p,id1)&&strstr(o.p,id2),"the Clients panel data lists both");
        free(o.p);
    }
    engine_close(&e);
    printf("Test 24: real concurrency - 8 client threads, shared queue, shared lock\n");
    reset_dir("testdata24");
    engine_open(&e,"testdata24");
    g_st_done=0;
    for(int k=0;k<8;k++){
        StressJob*j=(StressJob*)xcalloc(1,sizeof *j);
        j->e=&e;
        j->idx=k;
        j->n=100;
        start_thread(stress_worker,j);
    }
    for(int w=0;w<2000;w++){
        LAB_LOCK();
        int d=g_st_done;
        LAB_UNLOCK();
        if(d>=8) break;
        sleep_ms(5);
    }
    {
        char*r=run_out(&e);
        free(r);
    }
    CHECK(!strcmp(getv(&e,"hits"),"800"),"8 clients x 100 INCR = exactly 800 (no lost update, no corruption)");
    CHECK(count_lines("testdata24/store.txt")==800&&fsize("testdata24/commands.txt")==0,"800 log lines, queue file empty");
    engine_close(&e);
    engine_open(&e,"testdata24");
    CHECK(!strcmp(getv(&e,"hits"),"800")&&e.pending.n==0,"restart replays to 800: ids are unique and ordered");
    engine_close(&e);
    g_rw_phase=0;
    start_thread(rw_reader,NULL);
    for(int w=0;w<500&&g_rw_phase<1;w++) sleep_ms(2);
    RLOCK();
    CHECK(g_rw_phase==1,"a second reader got the shared lock while the first still held it");
    RUNLOCK();
    LOCK();
    CHECK(g_rw_phase==2,"a writer had to wait until the reader let go (exclusive lock)");
    UNLOCK();
    printf("Test 25: concurrency lab - why locks and transactions are needed\n");
    {
        Buf o={
            0
        }
        ;
        CHECK(lab_run(8,300,&o)==0,"lab ran 8 clients x 300 increments on one counter");
        long long expd=2400,nv=lab_val(o.p,"naive"),av=lab_val(o.p,"atomic"),ov=lab_val(o.p,"optimistic");
        printf("         naive read-then-write: %lld of %lld (lost %lld)   atomic INCR: %lld   optimistic WATCH+retry: %lld\n",nv,expd,expd-nv,av,ov);
        CHECK(av==expd,"atomic command: no update lost");
        CHECK(ov==expd,"optimistic WATCH + retry: no update lost");
        CHECK(nv<=expd,"naive read-then-write can only lose updates, never invent them");
        free(o.p);
    }
    printf("\nResult: %d passed, %d failed\n",g_pass,g_fail);
    return g_fail?1:0;
}
