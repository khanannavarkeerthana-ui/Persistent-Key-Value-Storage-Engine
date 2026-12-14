/* CLIENTS AND TRANSACTIONS: per-client buffers, MULTI/EXEC and WATCH versions. */

/* ===================================================== clients (sessions) =====
* ONE node, MANY clients. Every browser tab is a client with its own id, its own transaction buffer and its own WATCH
* list. All clients share the same data and the same queue. The engine lock makes every request atomic. */
typedef struct {
    int used;
    char id[20];
    long long first,last;
    int in_multi, tx_err;
    CmdList tx;
    char *wkeys[16];
    uint64_t wvers[16];
    int nwatch;
    unsigned long lines, queued, runs, tx_ok, tx_abort;
}
Client;
#define MAX_CLIENTS 64

static Client g_cl[MAX_CLIENTS];

static unsigned long g_cl_seq=0;

static int client_id_ok(const char*s){
    size_t n=strlen(s);
    if(n<1||n>15) return 0;
    for(size_t i=0;i<n;i++) if(!isalnum((unsigned char)s[i])) return 0;
    return 1;
}

static void client_clear_tx(Client*c){
    list_free(&c->tx);
    for(int i=0;i<c->nwatch;i++) free(c->wkeys[i]);
    c->nwatch=0;
    c->in_multi=0;
    c->tx_err=0;
}

static Client *client_touch(const char*id){
    /* caller holds CLK */
    long long now=(long long)time(NULL);
    Client*c=NULL;
    if(id&&id[0]&&client_id_ok(id)) for(int i=0;i<MAX_CLIENTS;i++) if(g_cl[i].used&&!strcmp(g_cl[i].id,id)){
        c=&g_cl[i];
        break;
    }
    if(!c){
        int slot=-1;
        for(int i=0;i<MAX_CLIENTS;i++) if(!g_cl[i].used){
            slot=i;
            break;
        }
        if(slot<0){
            long long old=now+1;
            for(int i=0;i<MAX_CLIENTS;i++) if(!g_cl[i].in_multi&&g_cl[i].nwatch==0&&g_cl[i].last<old){
                old=g_cl[i].last;
                slot=i;
            }
            if(slot<0) slot=0;
            client_clear_tx(&g_cl[slot]);
        }
        c=&g_cl[slot];
        memset(c,0,sizeof *c);
        c->used=1;
        c->first=now;
        if(id&&id[0]&&client_id_ok(id)){
            snprintf(c->id,sizeof c->id,"%s",id);
            if(id[0]=='c'){
                unsigned long n=strtoul(id+1,NULL,10);
                if(n>g_cl_seq) g_cl_seq=n;
            }
        }
        else snprintf(c->id,sizeof c->id,"c%lu",++g_cl_seq);
    }
    c->last=now;
    return c;
}

static void client_note(const char*id,int kind){
    /* kind: 0 ran the queue, 1 transaction committed, 2 transaction aborted */
    if(!id||!id[0]) return;
    CLK_LOCK();
    for(int i=0;i<MAX_CLIENTS;i++) if(g_cl[i].used&&!strcmp(g_cl[i].id,id)){
        if(kind==0) g_cl[i].runs++;
        else if(kind==1) g_cl[i].tx_ok++;
        else g_cl[i].tx_abort++;
        break;
    }
    CLK_UNLOCK();
}

static void clients_json(Buf*o){
    /* caller holds CLK */
    long long now=(long long)time(NULL);
    int first=1;
    buf_str(o,"[");
    for(int i=0;i<MAX_CLIENTS;i++){
        Client*c=&g_cl[i];
        if(!c->used) continue;
        if(!first) buf_str(o,",");
        first=0;
        buf_printf(o,"{\"id\":\"%s\",\"state\":\"%s\",\"buffered\":%lu,\"watching\":[",c->id,c->in_multi?"in transaction":"idle",(unsigned long)c->tx.n);
        for(int k=0;k<c->nwatch;k++){
            if(k) buf_str(o,",");
            buf_str(o,"\"");
            json_esc(o,c->wkeys[k]);
            buf_str(o,"\"");
        }
        buf_printf(o,"],\"lines\":%lu,\"queued\":%lu,\"runs\":%lu,\"txCommitted\":%lu,\"txAborted\":%lu,\"idleSec\":%lld}",c->lines,c->queued,c->runs,c->tx_ok,c->tx_abort,now-c->last);
    }
    buf_str(o,"]");
}
/* the key's version as it WILL be once everything already queued has run: the id of the last queued write to it */

static int cmd_writes_key(const Cmd*c,const char*key){
    switch(c->t){
        case C_PUT: case C_DEL: case C_INCR: case C_DECR: case C_APPEND: case C_SETNX: case C_HSET: case C_HDEL: return !strcmp(c->key,key);
        case C_FLUSHALL: return 1;
        case C_MSET: {
            Mem*m=NULL;
            size_t n=0;
            int hit=0;
            if(obj_parse(c->val,&m,&n)==0){
                for(size_t i=0;i<n;i++){
                    Buf kb={
                        0
                    }
                    ;
                    unesc(m[i].k,strlen(m[i].k),&kb);
                    if(kb.p&&!strcmp(kb.p,key)) hit=1;
                    free(kb.p);
                }
                mem_free(m,n);
            }
            return hit;
        }
        default: return 0;
    }
}

static uint64_t projected_ver(Engine*e,const char*key){
    uint64_t v=key_ver(&e->tbl,key);
    for(size_t i=0;i<e->pending.n;i++) if(cmd_writes_key(&e->pending.v[i],key)) v=e->pending.v[i].id;
    return v;
}

static void ev_add(Buf*ev,size_t*n,size_t line,const char*kind,const char*msg){
    if(*n) buf_str(ev,",");
    (*n)++;
    buf_printf(ev,"{\"line\":%lu,\"kind\":\"%s\",\"msg\":\"",(unsigned long)line,kind);
    json_esc(ev,msg);
    buf_str(ev,"\"}");
}

static Cmd ctl_cmd(CType t,const char*key,const char*val,const char*tag){
    Cmd c={
        0
    }
    ;
    c.t=t;
    c.key=xstrdup(key);
    c.val=xstrdup(val);
    c.tag=xstrdup(tag);
    return c;
}
/* Process typed lines for ONE client. Normal commands go to the shared queue (commands.txt). MULTI starts a transaction:
the client's commands are held in its buffer, and EXEC writes them to the queue as ONE contiguous, atomic block
(preceded by the WATCH lines). Caller holds the engine write lock. Returns -1 if the queue file could not be written. */

static int session_commands(Engine*e,const char*cid,const char*body,size_t n,Buf*o){
    CLK_LOCK();
    Client*cl=client_touch(cid);
    char me[20];
    snprintf(me,sizeof me,"%s",cl->id);
    CmdList ok={
        0
    }
    ;
    Buf errs={
        0
    }
    ,evs={
        0
    }
    ;
    size_t rejected=0,nev=0,lineno=0,pos=0,saved=0;
    int fail=0;
    char msg[200];
#define REJECT(m) do{ if(rejected<20){ if(rejected) buf_str(&errs,","); buf_printf(&errs,"{\"line\":%lu,\"error\":\"",(unsigned long)lineno); json_esc(&errs,m); \
        buf_str(&errs,"\",\"text\":\""); char t80[84]; snprintf(t80,sizeof t80,"%.80s",line); json_esc(&errs,t80); buf_str(&errs,"\"}"); } rejected++; }while(0)
    while(pos<n&&!fail){
        const char*nl=(const char*)memchr(body+pos,'\n',n-pos);
        size_t ll=nl?(size_t)(nl-(body+pos)):n-pos;
        char*line=xmemdup0(body+pos,ll);
        lineno++;
        pos+=ll+(nl?1:0);
        cl->lines++;
        const char*p=line,*end=line+strlen(line);
        char*verb=NULL;
        char e0[64];
        int hv=(next_token(&p,end,&verb,e0,sizeof e0)==0);
        size_t vl=hv?strlen(verb):0;
        if(hv&&ieq(verb,vl,"MULTI")){
            if(cl->in_multi) REJECT("MULTI calls can not be nested");
            else {
                list_free(&cl->tx);
                cl->tx_err=0;
                cl->in_multi=1;
                ev_add(&evs,&nev,lineno,"MULTI","OK - transaction started. Commands are held in this client's buffer until EXEC.");
            }
        }
        else if(hv&&ieq(verb,vl,"DISCARD")){
            if(!cl->in_multi) REJECT("DISCARD without MULTI");
            else {
                client_clear_tx(cl);
                ev_add(&evs,&nev,lineno,"DISCARD","OK - transaction discarded, nothing was queued.");
            }
        }
        else if(hv&&ieq(verb,vl,"UNWATCH")){
            for(int k=0;k<cl->nwatch;k++) free(cl->wkeys[k]);
            cl->nwatch=0;
            ev_add(&evs,&nev,lineno,"UNWATCH","OK - no keys are watched.");
        }
        else if(hv&&ieq(verb,vl,"WATCH")){
            if(cl->in_multi) REJECT("WATCH inside MULTI is not allowed");
            else {
                if(ok.n){
                    if(engine_submit(e,ok.v,ok.n)!=0) fail=1;
                    else {
                        free(ok.v);
                        memset(&ok,0,sizeof ok);
                    }
                }
                /* queue first, so versions include earlier lines */
                char*k;
                int cnt=0,bad=0;
                Buf names={
                    0
                }
                ;
                while(!fail){
                    int rc=next_token(&p,end,&k,e0,sizeof e0);
                    if(rc!=0){
                        if(rc<0) bad=1;
                        break;
                    }
                    if(!k[0]||strlen(k)>MAX_KEY||has_ctrl(k,strlen(k))){
                        bad=1;
                        free(k);
                        break;
                    }
                    int dup=0;
                    for(int w=0;w<cl->nwatch;w++) if(!strcmp(cl->wkeys[w],k)) dup=1;
                    if(!dup&&cl->nwatch<16){
                        cl->wkeys[cl->nwatch]=k;
                        cl->wvers[cl->nwatch]=projected_ver(e,k);
                        cl->nwatch++;
                    }
                    else free(k);
                    cnt++;
                    if(names.n) buf_str(&names,", ");
                    buf_str(&names,cl->nwatch?cl->wkeys[cl->nwatch-1]:"");
                }
                if(bad||cnt==0) REJECT("WATCH needs one or more valid keys");
                else if(!fail){
                    snprintf(msg,sizeof msg,"OK - watching %d key(s). EXEC will abort if another client changes them first.",cl->nwatch);
                    ev_add(&evs,&nev,lineno,"WATCH",msg);
                }
                free(names.p);
            }
        }
        else if(hv&&ieq(verb,vl,"EXEC")){
            if(!cl->in_multi) REJECT("EXEC without MULTI");
            else if(cl->tx_err){
                client_clear_tx(cl);
                REJECT("EXECABORT Transaction discarded because of previous errors");
            }
            else if(cl->tx.n==0){
                client_clear_tx(cl);
                ev_add(&evs,&nev,lineno,"EXEC","OK - empty transaction, nothing queued.");
            }
            else {
                size_t cnt=cl->tx.n;
                char cb[24];
                snprintf(cb,sizeof cb,"%lu",(unsigned long)cnt);
                for(int w=0;w<cl->nwatch;w++){
                    char vb[24];
                    snprintf(vb,sizeof vb,"%llu",(unsigned long long)cl->wvers[w]);
                    list_push(&ok,ctl_cmd(C_WATCH,cl->wkeys[w],vb,me));
                }
                list_push(&ok,ctl_cmd(C_MULTI,"-",cb,me));
                for(size_t k=0;k<cnt;k++){
                    Cmd c2=cl->tx.v[k];
                    c2.tag=xstrdup(me);
                    list_push(&ok,c2);
                }
                list_push(&ok,ctl_cmd(C_EXEC,"-","-",me));
                free(cl->tx.v);
                cl->tx.v=NULL;
                cl->tx.n=cl->tx.cap=0;
                saved+=cnt;
                for(int w=0;w<cl->nwatch;w++) free(cl->wkeys[w]);
                cl->nwatch=0;
                cl->in_multi=0;
                cl->tx_err=0;
                snprintf(msg,sizeof msg,"OK - %lu command(s) queued as ONE atomic block (saved to disk together). They run together at RUN.",(unsigned long)cnt);
                ev_add(&evs,&nev,lineno,"EXEC",msg);
            }
        }
        else {
            Cmd cmd;
            char er[128];
            int r=parse_user_line(line,&cmd,er,sizeof er);
            if(r==0){
                if(cl->in_multi){
                    if(cmd.t==C_SAVE||cmd.t==C_BGSAVE||cmd.t==C_REWRITE){
                        cmd_free(&cmd);
                        cl->tx_err=1;
                        REJECT("SAVE, BGSAVE and BGREWRITEAOF are not allowed inside MULTI");
                    }
                    else {
                        list_push(&cl->tx,cmd);
                        snprintf(msg,sizeof msg,"QUEUED in the transaction buffer (%lu so far, not saved yet)",(unsigned long)cl->tx.n);
                        ev_add(&evs,&nev,lineno,"TXN",msg);
                    }
                }
                else {
                    cmd.tag=xstrdup(me);
                    list_push(&ok,cmd);
                    saved++;
                }
            }
            else if(r<0){
                if(cl->in_multi) cl->tx_err=1;
                REJECT(er);
            }
        }
        free(verb);
        free(line);
    }
    if(!fail&&ok.n&&engine_submit(e,ok.v,ok.n)!=0) fail=1;
    if(fail){
        list_free(&ok);
        free(errs.p);
        free(evs.p);
        CLK_UNLOCK();
        return -1;
    }
    free(ok.v);
    cl->queued+=saved;
    buf_printf(o,"{\"client\":\"%s\",\"saved\":%lu,\"rejected\":%lu,\"errors\":[",me,(unsigned long)saved,(unsigned long)rejected);
    if(errs.p) buf_add(o,errs.p,errs.n);
    buf_str(o,"],\"events\":[");
    if(evs.p) buf_add(o,evs.p,evs.n);
    buf_printf(o,"],\"tx\":{\"active\":%d,\"buffered\":%lu,\"watching\":[",cl->in_multi,(unsigned long)cl->tx.n);
    for(int k=0;k<cl->nwatch;k++){
        if(k) buf_str(o,",");
        buf_str(o,"\"");
        json_esc(o,cl->wkeys[k]);
        buf_str(o,"\"");
    }
    buf_str(o,"]}}");
    free(errs.p);
    free(evs.p);
    CLK_UNLOCK();
    return 0;
#undef REJECT
}
