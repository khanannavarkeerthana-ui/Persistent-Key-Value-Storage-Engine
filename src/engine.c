/* STORAGE ENGINE: command execution, hash values, persistence and startup recovery. */

/* ----------------------------------------------------------------- engine */
typedef struct {
    char dir[400], cpath[450], spath[450], dpath[450];
    volatile int bg_running;
    int cfd, sfd;
    long long csize, ssize;
    /* known-good file sizes */
    Table tbl;
    CmdList pending;
    uint64_t last_applied, next_id;
    size_t total_cmds, stored_ops;
    unsigned long runs, tx_committed, tx_aborted;
    /* statistics shown in the Clients panel */
    long long recovered_bytes;
    /* torn bytes removed at startup */
    char err[512];
}
Engine;
/* ---- hashes: stored as compact JSON objects, e.g. {"name":"Asha","age":21} ---- */

static const char WRONGTYPE[]="WRONGTYPE Operation against a key holding the wrong kind of value";
typedef struct {
    char *k,*v;
}
Mem;
/* k = field name as written between the quotes, v = raw JSON value */

static void mem_free(Mem*m,size_t n){
    for(size_t i=0;i<n;i++){
        free(m[i].k);
        free(m[i].v);
    }
    free(m);
}

static int obj_parse(const char*doc,Mem**out,size_t*n){
    *out=NULL;
    *n=0;
    if(*doc!='{') return -1;
    const char*p=doc+1;
    if(*p=='}') return 0;
    size_t cap=0;
    Mem*arr=NULL;
    for(;;){
        const char*ks=p+1,*ke=ks;
        while(*ke!='"'){
            if(*ke=='\\') ke++;
            ke++;
        }
        const char*vs=ke+2,*ve=jskip(vs);
        if(*n==cap){
            cap=cap?cap*2:8;
            arr=xrealloc(arr,cap*sizeof(Mem));
        }
        arr[*n].k=xmemdup0(ks,(size_t)(ke-ks));
        arr[*n].v=xmemdup0(vs,(size_t)(ve-vs));
        (*n)++;
        p=ve;
        if(*p==','){
            p++;
            continue;
        }
        break;
    }
    *out=arr;
    return 0;
}

static long mem_find(Mem*m,size_t n,const char*k){
    for(size_t i=0;i<n;i++) if(!strcmp(m[i].k,k)) return (long)i;
    return -1;
}

static void obj_write(Buf*b,Mem*m,size_t n){
    buf_str(b,"{");
    for(size_t i=0;i<n;i++){
        if(i) buf_str(b,",");
        buf_str(b,"\"");
        buf_str(b,m[i].k);
        buf_str(b,"\":");
        buf_str(b,m[i].v);
    }
    buf_str(b,"}");
}

static char *field_esc(const char*s){
    Buf q={
        0
    }
    ;
    json_quote(&q,s);
    char*r=xmemdup0(q.p+1,q.n-2);
    free(q.p);
    return r;
}

static void unesc(const char*s,size_t n,Buf*out){
    buf_add(out,"",0);
    for(size_t i=0;i<n;i++){
        if(s[i]!='\\'||i+1>=n){
            buf_add(out,s+i,1);
            continue;
        }
        char c=s[++i];
        if(c=='n') buf_add(out,"\n",1);
        else if(c=='t') buf_add(out,"\t",1);
        else if(c=='r') buf_add(out,"\r",1);
        else if(c=='b') buf_add(out,"\b",1);
        else if(c=='f') buf_add(out,"\f",1);
        else if(c=='u'&&i+4<n){
            unsigned cp=0;
            for(int k=0;k<4;k++) cp=cp*16+(unsigned)hexv(s[i+1+k]);
            i+=4;
            char u[3];
            if(cp<0x80){
                u[0]=(char)cp;
                buf_add(out,u,1);
            }
            else if(cp<0x800){
                u[0]=(char)(0xC0|(cp>>6));
                u[1]=(char)(0x80|(cp&63));
                buf_add(out,u,2);
            }
            else {
                u[0]=(char)(0xE0|(cp>>12));
                u[1]=(char)(0x80|((cp>>6)&63));
                u[2]=(char)(0x80|(cp&63));
                buf_add(out,u,3);
            }
        }
        else buf_add(out,&c,1);
    }
}

static void mem_text(const Mem*m,Buf*out){
    /* strings without quotes, numbers as written */
    if(m->v[0]=='"') unesc(m->v+1,strlen(m->v)-2,out);
    else {
        buf_add(out,"",0);
        buf_str(out,m->v);
    }
}

static const char *hash_read(Table*t,const Cmd*c,Buf*ob,char*stb,size_t sl){
    /* returns the reply; any text goes to ob */
    Entry*en=table_find(t,c->key);
    Mem*m=NULL;
    size_t n=0;
    if(en&&(en->val[0]!='{'||obj_parse(en->val,&m,&n)!=0)) return WRONGTYPE;
    const char*status="(nil)";
    if(c->t==C_HGET||c->t==C_HEXISTS){
        char*f=field_esc(c->val);
        long k=mem_find(m,n,f);
        free(f);
        if(c->t==C_HEXISTS) status=k>=0?"(integer) 1":"(integer) 0";
        else if(k>=0){
            mem_text(&m[k],ob);
            status="OK";
        }
    }
    else if(c->t==C_HLEN){
        snprintf(stb,sl,"(integer) %lu",(unsigned long)n);
        status=stb;
    }
    else if(!n) status="(empty list)";
    else {
        for(size_t i=0;i<n;i++){
            if(i) buf_str(ob,"\n");
            if(c->t!=C_HVALS) unesc(m[i].k,strlen(m[i].k),ob);
            if(c->t==C_HGETALL) buf_str(ob," = ");
            if(c->t!=C_HKEYS) mem_text(&m[i],ob);
        }
        snprintf(stb,sl,"%lu field%s",(unsigned long)n,n==1?"":"s");
        status=stb;
    }
    mem_free(m,n);
    return status;
}

static int parse_ll(const char*s,long long*out){
    const char*p=s;
    if(*p=='-'||*p=='+') p++;
    if(!*p||strlen(p)>18) return -1;
    for(const char*q=p;*q;q++) if(!isdigit((unsigned char)*q)) return -1;
    *out=strtoll(s,NULL,10);
    return 0;
}
/* Applies one WRITE command to the table and returns the reply text (NULL for read-only commands).
Used by RUN and by startup replay, so both always produce exactly the same data. */

static const char *mget_read(Table*t,const Cmd*c,Buf*ob,char*stb,size_t sl){
    /* c->val is a JSON array of keys */
    const char*p=c->val+1;
    size_t n=0;
    for(;;){
        const char*ks=p+1,*ke=ks;
        while(*ke!='"'){
            if(*ke=='\\') ke++;
            ke++;
        }
        Buf kb={
            0
        }
        ;
        unesc(ks,(size_t)(ke-ks),&kb);
        Entry*en=table_find(t,kb.p?kb.p:"");
        free(kb.p);
        if(n) buf_str(ob,"\n");
        buf_str(ob,en?en->val:"(nil)");
        n++;
        p=ke+1;
        if(*p==','){
            p++;
            continue;
        }
        break;
    }
    snprintf(stb,sl,"%lu value%s",(unsigned long)n,n==1?"":"s");
    return stb;
}

static const char *apply_write(Table*t,const Cmd*c,char*msg,size_t ms){
    switch(c->t){
        case C_PUT: table_put(t,c->key,c->val);
        return "OK";
        case C_DEL: return table_del(t,c->key)?"(integer) 1":"(integer) 0";
        case C_INCR: case C_DECR: {
            Entry*en=table_find(t,c->key);
            long long v=0;
            if(en&&parse_ll(en->val,&v)!=0) return "ERR value is not an integer";
            v+=(c->t==C_INCR)?1:-1;
            char nb[32];
            snprintf(nb,sizeof nb,"%lld",v);
            table_put(t,c->key,nb);
            snprintf(msg,ms,"(integer) %lld",v);
            return msg;
        }
        case C_APPEND: {
            Entry*en=table_find(t,c->key);
            size_t a=en?strlen(en->val):0,b=strlen(c->val);
            if(a+b>MAX_VALUE) return "ERR value would be longer than 4096 bytes";
            char*nv=xrealloc(NULL,a+b+1);
            if(a) memcpy(nv,en->val,a);
            memcpy(nv+a,c->val,b);
            nv[a+b]=0;
            if(nv[0]=='{'||nv[0]=='['){
                /* never create a broken JSON document */
                Buf cb={
                    0
                }
                ;
                char er[64];
                if(json_compact(nv,a+b,&cb,er,sizeof er)!=0){
                    free(cb.p);
                    free(nv);
                    return "ERR result would be an invalid JSON document";
                }
                free(nv);
                nv=cb.p;
            }
            table_put(t,c->key,nv);
            size_t total=strlen(nv);
            free(nv);
            snprintf(msg,ms,"(integer) %lu",(unsigned long)total);
            return msg;
        }
        case C_SETNX: if(table_find(t,c->key)) return "(integer) 0";
        table_put(t,c->key,c->val);
        return "(integer) 1";
        case C_MSET: {
            /* c->val is a JSON object {"key":"value",...} */
            Mem*add=NULL;
            size_t an=0;
            if(obj_parse(c->val,&add,&an)!=0) return "ERR bad MSET data";
            for(size_t i=0;i<an;i++){
                Buf kb={
                    0
                }
                ,vb={
                    0
                }
                ;
                unesc(add[i].k,strlen(add[i].k),&kb);
                mem_text(&add[i],&vb);
                table_put(t,kb.p?kb.p:"",vb.p?vb.p:"");
                free(kb.p);
                free(vb.p);
            }
            mem_free(add,an);
            return "OK";
        }
        case C_FLUSHALL: table_clear(t);
        return "OK";
        case C_HSET: {
            Entry*en=table_find(t,c->key);
            Mem*cur=NULL,*add=NULL;
            size_t cn=0,an=0;
            if(en&&(en->val[0]!='{'||obj_parse(en->val,&cur,&cn)!=0)) return WRONGTYPE;
            obj_parse(c->val,&add,&an);
            size_t created=0;
            for(size_t i=0;i<an;i++){
                long k=mem_find(cur,cn,add[i].k);
                if(k>=0){
                    free(cur[k].v);
                    cur[k].v=add[i].v;
                    add[i].v=NULL;
                }
                /* change one field */
                else {
                    cur=xrealloc(cur,(cn+1)*sizeof(Mem));
                    cur[cn].k=add[i].k;
                    cur[cn].v=add[i].v;
                    add[i].k=add[i].v=NULL;
                    cn++;
                    created++;
                }
            }
            Buf b={
                0
            }
            ;
            obj_write(&b,cur,cn);
            if(b.n>MAX_VALUE){
                free(b.p);
                mem_free(cur,cn);
                mem_free(add,an);
                return "ERR hash would be longer than 4096 bytes";
            }
            table_put(t,c->key,b.p);
            free(b.p);
            mem_free(cur,cn);
            mem_free(add,an);
            snprintf(msg,ms,"(integer) %lu",(unsigned long)created);
            return msg;
        }
        case C_HDEL: {
            Entry*en=table_find(t,c->key);
            if(!en) return "(integer) 0";
            Mem*cur=NULL;
            size_t cn=0;
            if(en->val[0]!='{'||obj_parse(en->val,&cur,&cn)!=0) return WRONGTYPE;
            size_t removed=0;
            const char*p=c->val+1;
            /* c->val is a JSON array of field names */
            for(;;){
                const char*ks=p+1,*ke=ks;
                while(*ke!='"'){
                    if(*ke=='\\') ke++;
                    ke++;
                }
                char*f=xmemdup0(ks,(size_t)(ke-ks));
                long k=mem_find(cur,cn,f);
                free(f);
                if(k>=0){
                    free(cur[k].k);
                    free(cur[k].v);
                    for(size_t j=(size_t)k;j+1<cn;j++) cur[j]=cur[j+1];
                    cn--;
                    removed++;
                }
                p=ke+1;
                if(*p==','){
                    p++;
                    continue;
                }
                break;
            }
            if(cn==0) table_del(t,c->key);
            else {
                Buf b={
                    0
                }
                ;
                obj_write(&b,cur,cn);
                table_put(t,c->key,b.p);
                free(b.p);
            }
            mem_free(cur,cn);
            snprintf(msg,ms,"(integer) %lu",(unsigned long)removed);
            return msg;
        }
        default: return NULL;
    }
}

static int write_all(int fd,const char*p,size_t n){
    while(n){
        size_t ch=n>(1u<<20)?(1u<<20):n;
        int w=(int)kv_write(fd,p,(unsigned)ch);
        if(w<=0) return -1;
        p+=w;
        n-=(size_t)w;
    }
    return 0;
}

static int cut_file(const char*path,long long size){
    int fd=kv_open(path,F_TRUNC);
    if(fd<0) return -1;
    int r=kv_trunc(fd,size);
    if(r==0) r=kv_sync(fd);
    kv_close(fd);
    return r;
}
/* Atomically replace a file: write temp file, flush, swap. */

static int rewrite_file(const char*path,const char*data,size_t n){
    char tmp[500];
    snprintf(tmp,sizeof tmp,"%s.tmp",path);
    int fd=kv_open(tmp,F_NEW,F_MODE);
    if(fd<0) return -1;
    int r=write_all(fd,data,n);
    if(r==0) r=kv_sync(fd);
    kv_close(fd);
    if(r!=0) return -1;
    return kv_replace(tmp,path);
}
/* Read a log file. Valid lines -> out. A torn/corrupt LAST line is cut off.
Corruption in the middle is an error (we refuse to guess). */

static int load_log(const char*path,CmdList*out,long long*good,long long*dropped,char*err,size_t es){
    *good=0;
    FILE*f=fopen(path,"rb");
    if(!f){
        if(errno==ENOENT) return 0;
        snprintf(err,es,"cannot open %s: %s",path,strerror(errno));
        return -1;
    }
    Buf d={
        0
    }
    ;
    char tmp[65536];
    size_t r;
    while((r=fread(tmp,1,sizeof tmp,f))>0) buf_add(&d,tmp,r);
    fclose(f);
    size_t pos=0,len=d.n;
    uint64_t prev=0;
    int grp=0;
    size_t grp_pos=0,grp_idx=0;
    while(pos<len){
        char*nl=(char*)memchr(d.p+pos,'\n',len-pos);
        if(!nl) break;
        /* no newline: torn */
        size_t ll=(size_t)(nl-(d.p+pos));
        Cmd c;
        if(parse_line(d.p+pos,ll,&c)!=0 || c.id<=prev){
            if(nl+1==d.p+len) break;
            /* bad last line: torn */
            snprintf(err,es,"%s is corrupted near byte %llu (not at the end). Restore a backup.",path,(unsigned long long)pos);
            free(d.p);
            return -1;
        }
        if(!grp&&(c.t==C_WATCH||c.t==C_MULTI)){
            grp=1;
            grp_pos=pos;
            grp_idx=out->n;
        }
        else if(grp&&c.t==C_EXEC) grp=0;
        prev=c.id;
        list_push(out,c);
        pos=(size_t)(nl-d.p)+1;
    }
    if(grp){
        /* a transaction without its EXEC line (power cut in the middle): all or nothing, so drop all of it */
        while(out->n>grp_idx){
            out->n--;
            cmd_free(&out->v[out->n]);
        }
        pos=grp_pos;
    }
    *good=(long long)pos;
    if(pos<len){
        *dropped+=(long long)(len-pos);
        if(cut_file(path,(long long)pos)!=0){
            snprintf(err,es,"cannot repair %s",path);
            free(d.p);
            return -1;
        }
    }
    free(d.p);
    return 0;
}

static void engine_close(Engine*e){
    if(e->cfd>0){
        kv_close(e->cfd);
    }
    if(e->sfd>0){
        kv_close(e->sfd);
    }
    e->cfd=e->sfd=0;
    table_free(&e->tbl);
    list_free(&e->pending);
}

static int engine_open(Engine*e,const char*dir){
    memset(e,0,sizeof *e);
    snprintf(e->dir,sizeof e->dir,"%s",dir);
    kv_mkdir(dir);
    snprintf(e->cpath,sizeof e->cpath,"%s/commands.txt",dir);
    snprintf(e->spath,sizeof e->spath,"%s/store.txt",dir);
    snprintf(e->dpath,sizeof e->dpath,"%s/dump.rdb",dir);
    table_init(&e->tbl);
    CmdList st={
        0
    }
    ,cm={
        0
    }
    ;
    long long sg=0,cg=0;
    if(load_log(e->spath,&st,&sg,&e->recovered_bytes,e->err,sizeof e->err)<0) goto fail;
    for(size_t i=0;i<st.n;i++){
        Cmd*c=&st.v[i];
        /* startup recovery: rebuild hash table */
        {
            char tmp[64];
            g_stamp=c->id;
            apply_write(&e->tbl,c,tmp,sizeof tmp);
        }
        e->last_applied=c->id;
    }
    e->stored_ops=st.n;
    list_free(&st);
    if(load_log(e->cpath,&cm,&cg,&e->recovered_bytes,e->err,sizeof e->err)<0) goto fail;
    uint64_t maxid=0;
    size_t already_done=0;
    for(size_t i=0;i<cm.n;i++){
        if(cm.v[i].id>maxid) maxid=cm.v[i].id;
        if(cm.v[i].id>e->last_applied) list_push(&e->pending,cm.v[i]);
        else {
            cmd_free(&cm.v[i]);
            already_done++;
        }
    }
    e->total_cmds=e->pending.n;
    free(cm.v);
    cm.v=NULL;
    cm.n=0;
    e->next_id=(maxid>e->last_applied?maxid:e->last_applied)+1;
    if(already_done){
        /* crash happened after RUN but before commands.txt was emptied: keep only pending */
        Buf pb={
            0
        }
        ;
        for(size_t i=0;i<e->pending.n;i++) format_line(&pb,&e->pending.v[i]);
        if(rewrite_file(e->cpath,pb.p,pb.n)!=0){
            snprintf(e->err,sizeof e->err,"cannot clean up %s",e->cpath);
            free(pb.p);
            goto fail;
        }
        cg=(long long)pb.n;
        free(pb.p);
    }
    e->cfd=kv_open(e->cpath,F_APPEND,F_MODE);
    e->sfd=kv_open(e->spath,F_APPEND,F_MODE);
    if(e->cfd<0||e->sfd<0){
        snprintf(e->err,sizeof e->err,"cannot open data files in '%s': %s",dir,strerror(errno));
        e->cfd=e->sfd=0;
        goto fail;
    }
    e->csize=cg;
    e->ssize=sg;
    return 0;
    fail:
    list_free(&st);
    list_free(&cm);
    engine_close(e);
    return -1;
}
/* Save commands (does NOT execute them). One write + one flush for the batch. */

static int engine_submit(Engine*e,Cmd*cmds,size_t n){
    Buf b={
        0
    }
    ;
    uint64_t id=e->next_id;
    for(size_t i=0;i<n;i++){
        cmds[i].id=id++;
        format_line(&b,&cmds[i]);
    }
    if(write_all(e->cfd,b.p,b.n)!=0 || kv_sync(e->cfd)!=0){
        snprintf(e->err,sizeof e->err,"could not write commands.txt: %s",strerror(errno));
        kv_trunc(e->cfd,e->csize);
        free(b.p);
        return -1;
        /* remove partial write */
    }
    e->csize+=(long long)b.n;
    e->next_id=id;
    for(size_t i=0;i<n;i++) list_push(&e->pending,cmds[i]);
    e->total_cmds+=n;
    free(b.p);
    return 0;
}
/* Execute all pending commands. results (JSON objects) for first 500 go to res. */

static int cmp_entry(const void*a,const void*b);
/* ---- persistence commands ------------------------------------------------
* SAVE          write a snapshot of the whole database to dump.rdb (waits until done)
* BGSAVE        same, but the file is written by a background thread
* BGREWRITEAOF  compact store.txt: keep one SET line per live key
* dump.rdb uses the same checksummed line format as store.txt.                   */

static size_t snapshot_lines(Table*t,uint64_t first_id,Buf*out){
    Entry**arr=xcalloc(t->count?t->count:1,sizeof(Entry*));
    size_t k=0;
    for(size_t i=0;i<t->cap;i++) for(Entry*en=t->b[i];en;en=en->next) arr[k++]=en;
    qsort(arr,k,sizeof(Entry*),cmp_entry);
    for(size_t i=0;i<k;i++){
        Cmd c={
            0
        }
        ;
        c.id=first_id+i;
        c.t=C_PUT;
        c.key=arr[i]->key;
        c.val=arr[i]->val;
        format_line(out,&c);
    }
    free(arr);
    return k;
}

static int do_save(Engine*e){
    Buf b={
        0
    }
    ;
    snapshot_lines(&e->tbl,1,&b);
    int r=rewrite_file(e->dpath,b.p?b.p:"",b.n);
    free(b.p);
    return r;
}
typedef struct {
    Engine*e;
    char path[460];
    Buf data;
}
BgJob;
#ifdef _WIN32

static DWORD WINAPI bg_worker(LPVOID p){
#else
    static void *bg_worker(void*p){
#endif
        BgJob*j=(BgJob*)p;
        rewrite_file(j->path,j->data.p?j->data.p:"",j->data.n);
        LOCK();
        j->e->bg_running=0;
        UNLOCK();
        free(j->data.p);
        free(j);
        return 0;
    }
    static int do_bgsave(Engine*e){
        /* 0 started, 1 already running, -1 failed */
        if(e->bg_running) return 1;
        BgJob*j=xcalloc(1,sizeof *j);
        j->e=e;
        snprintf(j->path,sizeof j->path,"%s",e->dpath);
        snapshot_lines(&e->tbl,1,&j->data);
        /* point-in-time copy is taken now */
        e->bg_running=1;
#ifdef _WIN32
        HANDLE h=CreateThread(NULL,0,bg_worker,j,0,NULL);
        int ok=h!=NULL;
        if(h) CloseHandle(h);
#else
        pthread_t t;
        int ok=pthread_create(&t,NULL,bg_worker,j)==0;
        if(ok) pthread_detach(t);
#endif
        if(!ok){
            e->bg_running=0;
            free(j->data.p);
            free(j);
            return -1;
        }
        return 0;
    }
    /* New store.txt = one SET per live key, then a marker line whose id is the id of the
    BGREWRITEAOF command. Ids stay increasing and the last id is unchanged, so duplicate
    protection keeps working. The file is replaced atomically (temp file + swap). */
    static int rewrite_store(Engine*e,uint64_t marker_id,size_t*lines_out){
        size_t n=e->tbl.count;
        if(n&&marker_id<2) return -1;
        Buf b={
            0
        }
        ;
        if(n){
            /* one MSET line holding every live key, then the marker line */
            Entry**arr=xcalloc(n,sizeof(Entry*));
            size_t k=0;
            for(size_t i=0;i<e->tbl.cap;i++) for(Entry*en=e->tbl.b[i];en;en=en->next) arr[k++]=en;
            qsort(arr,k,sizeof(Entry*),cmp_entry);
            Buf v={
                0
            }
            ;
            buf_str(&v,"{");
            for(size_t i=0;i<k;i++){
                if(i) buf_str(&v,",");
                json_quote(&v,arr[i]->key);
                buf_str(&v,":");
                if(arr[i]->val[0]=='{'||arr[i]->val[0]=='[') buf_str(&v,arr[i]->val);
                else json_quote(&v,arr[i]->val);
            }
            buf_str(&v,"}");
            Cmd ms={
                0
            }
            ;
            ms.id=marker_id-1;
            ms.t=C_MSET;
            ms.key=(char*)"-";
            ms.val=v.p;
            format_line(&b,&ms);
            free(v.p);
            free(arr);
        }
        Cmd m={
            0
        }
        ;
        m.id=marker_id;
        m.t=C_REWRITE;
        m.key=(char*)"-";
        m.val=(char*)"";
        format_line(&b,&m);
        kv_close(e->sfd);
        /* Windows cannot replace a file that is still open */
        int r=rewrite_file(e->spath,b.p,b.n);
        e->sfd=kv_open(e->spath,F_APPEND,F_MODE);
        if(r==0){
            e->ssize=(long long)b.n;
            *lines_out=n?2:1;
        }
        free(b.p);
        return r;
    }
    static size_t list_matches(Entry**arr,size_t k,Buf*ob,int with_values){
        qsort(arr,k,sizeof(Entry*),cmp_entry);
        for(size_t i=0;i<k&&i<50;i++){
            if(i) buf_str(ob,"\n");
            buf_str(ob,arr[i]->key);
            if(with_values){
                buf_str(ob," = ");
                buf_str(ob,arr[i]->val);
            }
        }
        return k;
    }
    static int glob_match(const char*p,const char*s){
        /* Redis-style pattern: * = any text, ? = one character */
        for(;*p;p++,s++){
            if(*p=='*'){
                while(p[1]=='*') p++;
                if(!p[1]) return 1;
                for(;;s++){
                    if(glob_match(p+1,s)) return 1;
                    if(!*s) return 0;
                }
            }
            if(!*s) return 0;
            if(*p!='?'&&*p!=*s) return 0;
        }
        return !*s;
    }
    static size_t do_keys(Table*t,const char*pattern,Buf*ob){
        /* KEYS pattern */
        Entry**arr=xcalloc(t->count?t->count:1,sizeof(Entry*));
        size_t k=0;
        for(size_t i=0;i<t->cap;i++) for(Entry*en=t->b[i];en;en=en->next) if(glob_match(pattern,en->key)) arr[k++]=en;
        k=list_matches(arr,k,ob,0);
        free(arr);
        return k;
    }
    static size_t do_find(Table*t,const char*field,const char*value,Buf*ob){
        /* FIND field value */
        Entry**arr=xcalloc(t->count?t->count:1,sizeof(Entry*));
        size_t k=0;
        for(size_t i=0;i<t->cap;i++) for(Entry*en=t->b[i];en;en=en->next){
            if(en->val[0]!='{') continue;
            const char*v=jpath(en->val,field);
            if(!v) continue;
            Buf sc={
                0
            }
            ;
            jscalar(v,&sc);
            if(sc.p&&!strcmp(sc.p,value)) arr[k++]=en;
            free(sc.p);
        }
        k=list_matches(arr,k,ob,1);
        free(arr);
        return k;
    }
    static unsigned long g_crash_after=0;
    /* --crash-after-lines N: simulate a power cut in the middle of the next store.txt write */
    static void client_note(const char*id,int kind);
    static void add_result(Buf*res,size_t*shown,uint64_t id,const char*op,const char*key,const char*status,const char*value,const char*client){
        if(*shown>=500) return;
        if((*shown)++) buf_str(res,",");
        buf_printf(res,"{\"id\":%llu,\"op\":\"%s\",\"key\":\"",(unsigned long long)id,op);
        json_esc(res,key);
        buf_str(res,"\",\"status\":\"");
        json_esc(res,status);
        buf_str(res,"\"");
        if(value){
            buf_str(res,",\"value\":\"");
            json_esc(res,value);
            buf_str(res,"\"");
        }
        if(client&&client[0]){
            buf_str(res,",\"client\":\"");
            json_esc(res,client);
            buf_str(res,"\"");
        }
        buf_str(res,"}");
    }
    /* Execute ONE command in RAM; its line goes to 'lines' (the batch for store.txt) and its result to 'res'. */
    static void run_cmd(Engine*e,Cmd*c,Buf*lines,Buf*res,size_t*shown){
        if(c->t!=C_REWRITE) format_line(lines,c);
        const char*status="OK";
        const char*out=NULL;
        char stb[96];
        Buf ob={
            0
        }
        ;
        char wb[64];
        g_stamp=c->id;
        const char*wr=apply_write(&e->tbl,c,wb,sizeof wb);
        if(wr) status=wr;
        else if(c->t==C_GET){
            Entry*en=table_find(&e->tbl,c->key);
            if(!en) status="(nil)";
            else if(c->val[0]==0) out=en->val;
            else if(en->val[0]!='{'&&en->val[0]!='[') status="not a document";
            else {
                const char*v=jpath(en->val,c->val);
                if(!v) status="field not found";
                else {
                    buf_add(&ob,v,(size_t)(jskip(v)-v));
                    out=ob.p;
                }
            }
        }
        else if(c->t==C_EXISTS) status=table_find(&e->tbl,c->key)?"(integer) 1":"(integer) 0";
        else if(c->t==C_SCAN){
            size_t k=do_keys(&e->tbl,c->key,&ob);
            if(k) snprintf(stb,sizeof stb,"%lu key%s",(unsigned long)k,k==1?"":"s");
            else snprintf(stb,sizeof stb,"(empty list)");
            status=stb;
            out=ob.p;
        }
        else if(c->t==C_FIND){
            size_t k=do_find(&e->tbl,c->key,c->val,&ob);
            snprintf(stb,sizeof stb,"%lu match%s",(unsigned long)k,k==1?"":"es");
            status=stb;
            out=ob.p;
        }
        else if(c->t==C_MGET){
            status=mget_read(&e->tbl,c,&ob,stb,sizeof stb);
            if(ob.p) out=ob.p;
        }
        else if(c->t==C_HGET||c->t==C_HEXISTS||c->t==C_HLEN||c->t==C_HGETALL||c->t==C_HKEYS||c->t==C_HVALS){
            status=hash_read(&e->tbl,c,&ob,stb,sizeof stb);
            if(ob.p) out=ob.p;
        }
        else if(c->t==C_STRLEN){
            Entry*en=table_find(&e->tbl,c->key);
            snprintf(stb,sizeof stb,"(integer) %lu",(unsigned long)(en?strlen(en->val):0));
            status=stb;
        }
        else if(c->t==C_DBSIZE){
            snprintf(stb,sizeof stb,"(integer) %lu",(unsigned long)e->tbl.count);
            status=stb;
        }
        else if(c->t==C_SAVE){
            if(e->bg_running) status="ERR background save in progress";
            else status=do_save(e)==0?"OK":"ERR could not write dump.rdb";
        }
        else if(c->t==C_BGSAVE){
            int r=do_bgsave(e);
            status=r==0?"Background saving started":r>0?"ERR background save already in progress":"ERR could not start background save";
        }
        else if(c->t==C_REWRITE){
            size_t ln=0;
            if(rewrite_store(e,c->id,&ln)==0){
                lines->n=0;
                if(lines->p) lines->p[0]=0;
                snprintf(stb,sizeof stb,"OK, store.txt compacted to %lu lines",(unsigned long)ln);
                status=stb;
            }
            else {
                format_line(lines,c);
                status="ERR could not rewrite store.txt";
            }
        }
        add_result(res,shown,c->id,opname(c->t),c->key,status,out,c->tag);
        free(ob.p);
    }
    /* Execute all pending commands. A WATCH/MULTI ... EXEC group is ATOMIC: either all of its commands run (and are logged
    as one block) or, if a watched key was changed by someone else, none of them run and one ABORT line is logged. */
    static int engine_run(Engine*e,Buf*res,size_t*executed){
        *executed=0;
        if(e->pending.n==0) return 0;
        Buf lines={
            0
        }
        ;
        size_t shown=0;
        e->runs++;
        size_t i=0;
        while(i<e->pending.n){
            Cmd*c=&e->pending.v[i];
            if(c->t==C_WATCH||c->t==C_MULTI){
                size_t m=i;
                while(m<e->pending.n&&e->pending.v[m].t==C_WATCH) m++;
                size_t x=m;
                while(x<e->pending.n&&e->pending.v[x].t!=C_EXEC) x++;
                if(m>=e->pending.n||e->pending.v[m].t!=C_MULTI||x>=e->pending.n){
                    format_line(&lines,c);
                    add_result(res,&shown,c->id,opname(c->t),c->key,"ignored (incomplete transaction)",NULL,c->tag);
                    i++;
                    continue;
                }
                Cmd*ex=&e->pending.v[x];
                char why[260];
                why[0]=0;
                int ok=1;
                for(size_t w=i;w<m&&ok;w++){
                    Cmd*wc=&e->pending.v[w];
                    uint64_t want=strtoull(wc->val,NULL,10), now=key_ver(&e->tbl,wc->key);
                    if(now!=want){
                        ok=0;
                        snprintf(why,sizeof why,"WATCHed key '%.60s' was changed by another client (version %llu when watched, %llu now)",wc->key,(unsigned long long)want,(unsigned long long)now);
                    }
                }
                if(!ok){
                    e->tx_aborted++;
                    client_note(ex->tag,2);
                    for(size_t w=i;w<=x;w++){
                        Cmd*cc=&e->pending.v[w];
                        add_result(res,&shown,cc->id,opname(cc->t),cc->key,cc->t==C_EXEC?"ABORTED: transaction not executed":"(skipped)",NULL,cc->tag);
                    }
                    add_result(res,&shown,ex->id,"TXN","-",why,NULL,ex->tag);
                    Cmd ab={
                        0
                    }
                    ;
                    ab.id=ex->id;
                    ab.t=C_ABORT;
                    ab.key=(char*)"-";
                    ab.val=why;
                    ab.tag=ex->tag;
                    format_line(&lines,&ab);
                }
                else {
                    e->tx_committed++;
                    client_note(ex->tag,1);
                    char note[96];
                    for(size_t w=i;w<=x;w++){
                        Cmd*cc=&e->pending.v[w];
                        if(cc->t==C_WATCH||cc->t==C_MULTI||cc->t==C_EXEC){
                            format_line(&lines,cc);
                            if(cc->t==C_EXEC){
                                snprintf(note,sizeof note,"OK: transaction committed (%lu command%s ran as one unit)",(unsigned long)(x-m-1),x-m-1==1?"":"s");
                                add_result(res,&shown,cc->id,"EXEC","-",note,NULL,cc->tag);
                            }
                            else add_result(res,&shown,cc->id,opname(cc->t),cc->key,"OK",NULL,cc->tag);
                        }
                        else run_cmd(e,cc,&lines,res,&shown);
                    }
                }
                i=x+1;
                continue;
            }
            run_cmd(e,c,&lines,res,&shown);
            i++;
        }
        if(g_crash_after>0&&lines.n){
            /* test hook: write only part of the batch, then die like a power cut */
            size_t off=0;
            unsigned long cnt=0;
            while(off<lines.n&&cnt<g_crash_after){
                char*nl=(char*)memchr(lines.p+off,'\n',lines.n-off);
                if(!nl) break;
                off=(size_t)(nl-lines.p)+1;
                cnt++;
            }
            size_t extra=0;
            if(off<lines.n){
                char*nl=(char*)memchr(lines.p+off,'\n',lines.n-off);
                size_t l=nl?(size_t)(nl-(lines.p+off)):lines.n-off;
                extra=l/2;
            }
            write_all(e->sfd,lines.p,off+extra);
            kv_sync(e->sfd);
            fprintf(stderr,"\n*** SIMULATED POWER CUT: only %lu line(s) of this RUN reached store.txt, plus half of the next one. The process is killed now. ***\n",cnt);
            fflush(stderr);
            _exit(137);
        }
        if(write_all(e->sfd,lines.p,lines.n)!=0 || kv_sync(e->sfd)!=0){
            char msg[256];
            snprintf(msg,sizeof msg,"could not write store.txt: %s",strerror(errno));
            kv_trunc(e->sfd,e->ssize);
            free(lines.p);
            char dir[400];
            snprintf(dir,sizeof dir,"%s",e->dir);
            engine_close(e);
            if(engine_open(e,dir)!=0) fprintf(stderr,"reopen failed: %s\n",e->err);
            snprintf(e->err,sizeof e->err,"%s",msg);
            return -1;
            /* memory rebuilt from disk */
        }
        e->ssize+=(long long)lines.n;
        *executed=e->pending.n;
        e->stored_ops+=e->pending.n;
        e->last_applied=e->pending.v[e->pending.n-1].id;
        list_clear(&e->pending);
        free(lines.p);
        /* executed commands are now in store.txt, so commands.txt must hold nothing */
        if(kv_trunc(e->cfd,0)==0 && kv_sync(e->cfd)==0) e->csize=0;
        else fprintf(stderr,"warning: could not empty commands.txt (safe: executed ids are skipped on restart)\n");
        return 0;
    }
