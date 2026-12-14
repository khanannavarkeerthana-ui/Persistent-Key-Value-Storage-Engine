/* HTTP SERVER: receives browser requests and routes them to the API handlers. */

/* ------------------------------------------------------------ HTTP server */

static void send_all(sock_t c,const char*p,size_t n){
    while(n){
        int w=send(c,p,(int)(n>(1u<<20)?(1u<<20):n),0);
        if(w<=0) return;
        p+=w;
        n-=(size_t)w;
    }
}

static void respond(sock_t c,int code,const char*ctype,const char*body,size_t n){
    char h[256];
    const char*txt=code==200?"OK":code==400?"Bad Request":code==403?"Forbidden":code==404?"Not Found":code==413?"Payload Too Large":"Internal Server Error";
    int hl=snprintf(h,sizeof h,"HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %lu\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n",code,txt,ctype,(unsigned long)n);
    send_all(c,h,(size_t)hl);
    send_all(c,body,n);
}

static void respond_json(sock_t c,int code,Buf*b){
    respond(c,code,"application/json; charset=utf-8",b->p?b->p:"",b->n);
}

static void respond_err(sock_t c,int code,const char*msg){
    Buf b={
        0
    }
    ;
    buf_str(&b,"{\"error\":\"");
    json_esc(&b,msg);
    buf_str(&b,"\"}");
    respond_json(c,code,&b);
    free(b.p);
}

static int cmp_entry(const void*a,const void*b){
    return strcmp((*(Entry*const*)a)->key,(*(Entry*const*)b)->key);
}

static void api_state(sock_t c,Engine*e,const char*cid){
    Buf b={
        0
    }
    ;
    buf_printf(&b,"{\"keys\":%lu,\"pending\":%lu,\"totalCommands\":%lu,\"executedOps\":%lu,\"lastApplied\":%llu,\"nextId\":%llu,\"recoveredBytes\":%lld,\"pendingList\":[",
    (unsigned long)e->tbl.count,(unsigned long)e->pending.n,(unsigned long)e->total_cmds,(unsigned long)e->stored_ops,
    (unsigned long long)e->last_applied,(unsigned long long)e->next_id,e->recovered_bytes);
    size_t lim=e->pending.n<200?e->pending.n:200;
    for(size_t i=0;i<lim;i++){
        Cmd*x=&e->pending.v[i];
        if(i) buf_str(&b,",");
        buf_printf(&b,"{\"id\":%llu,\"op\":\"%s\",\"key\":\"",(unsigned long long)x->id,opname(x->t));
        json_esc(&b,x->key);
        buf_str(&b,"\",\"value\":\"");
        json_esc(&b,x->val);
        buf_str(&b,"\",\"client\":\"");
        json_esc(&b,x->tag?x->tag:"");
        buf_str(&b,"\"}");
    }
    buf_str(&b,"],\"entries\":[");
    Entry**arr=xcalloc(e->tbl.count?e->tbl.count:1,sizeof(Entry*));
    size_t k=0;
    for(size_t i=0;i<e->tbl.cap;i++) for(Entry*en=e->tbl.b[i];en;en=en->next) arr[k++]=en;
    qsort(arr,k,sizeof(Entry*),cmp_entry);
    for(size_t i=0;i<k&&i<500;i++){
        if(i) buf_str(&b,",");
        buf_str(&b,"{\"key\":\"");
        json_esc(&b,arr[i]->key);
        buf_str(&b,"\",\"value\":\"");
        json_esc(&b,arr[i]->val);
        buf_str(&b,"\"}");
    }
    buf_str(&b,"]");
    free(arr);
    buf_printf(&b,",\"stats\":{\"runs\":%lu,\"txCommitted\":%lu,\"txAborted\":%lu},\"clients\":",e->runs,e->tx_committed,e->tx_aborted);
    CLK_LOCK();
    Client*me=(cid&&cid[0]&&client_id_ok(cid))?client_touch(cid):NULL;
    clients_json(&b);
    /* polling without an id never creates a client */
    if(me){
        buf_printf(&b,",\"me\":{\"id\":\"%s\",\"inTx\":%d,\"buffered\":%lu,\"watching\":[",me->id,me->in_multi,(unsigned long)me->tx.n);
        for(int k=0;k<me->nwatch;k++){
            if(k) buf_str(&b,",");
            buf_str(&b,"\"");
            json_esc(&b,me->wkeys[k]);
            buf_str(&b,"\"");
        }
        buf_str(&b,"]}}");
    }
    else buf_str(&b,",\"me\":null}");
    CLK_UNLOCK();
    respond_json(c,200,&b);
    free(b.p);
}

static void api_disk(sock_t c,Engine*e){
    /* raw file contents, so the UI can show disk vs RAM */
    Buf b={
        0
    }
    ;
    buf_str(&b,"{\"commandsTxt\":\"");
    FILE*f=fopen(e->cpath,"rb");
    size_t total=0;
    char t[4096];
    size_t r;
    if(f){
        Buf raw={
            0
        }
        ;
        while((r=fread(t,1,sizeof t,f))>0){
            total+=r;
            if(raw.n<20000) buf_add(&raw,t,r);
        }
        fclose(f);
        if(raw.p){
            json_esc(&b,raw.p);
        }
        free(raw.p);
    }
    long long dsz=-1;
    FILE*df=fopen(e->dpath,"rb");
    if(df){
        fseek(df,0,SEEK_END);
        dsz=ftell(df);
        fclose(df);
    }
    buf_printf(&b,"\",\"commandsBytes\":%lu,\"storeBytes\":%lld,\"dumpBytes\":%lld}",(unsigned long)total,e->ssize,dsz);
    respond_json(c,200,&b);
    free(b.p);
}

static void api_get(sock_t c,Engine*e,const char*query){
    const char*q=strstr(query,"key=");
    char*key=q?dec(q+4,strlen(q+4)):NULL;
    if(!key||!*key){
        free(key);
        respond_err(c,400,"missing key");
        return;
    }
    Entry*en=table_find(&e->tbl,key);
    Buf b={
        0
    }
    ;
    if(en){
        buf_str(&b,"{\"found\":true,\"value\":\"");
        json_esc(&b,en->val);
        buf_str(&b,"\"}");
    }
    else buf_str(&b,"{\"found\":false}");
    respond_json(c,200,&b);
    free(b.p);
    free(key);
}

static void api_commands(sock_t c,Engine*e,const char*cid,char*body,size_t n){
    Buf o={
        0
    }
    ;
    if(session_commands(e,cid,body,n,&o)!=0){
        free(o.p);
        respond_err(c,500,e->err);
        return;
    }
    respond_json(c,200,&o);
    free(o.p);
}

static void api_run(sock_t c,Engine*e,const char*cid){
    Buf res={
        0
    }
    ;
    size_t ex=0;
    unsigned long c0=e->tx_committed,a0=e->tx_aborted;
    if(engine_run(e,&res,&ex)!=0){
        free(res.p);
        respond_err(c,500,e->err);
        return;
    }
    {
        CLK_LOCK();
        Client*cl=client_touch(cid);
        cl->runs++;
        CLK_UNLOCK();
    }
    Buf b={
        0
    }
    ;
    buf_printf(&b,"{\"executed\":%lu,\"tx\":{\"committed\":%lu,\"aborted\":%lu},\"results\":[",(unsigned long)ex,e->tx_committed-c0,e->tx_aborted-a0);
    if(res.p) buf_add(&b,res.p,res.n);
    buf_str(&b,"]}");
    respond_json(c,200,&b);
    free(b.p);
    free(res.p);
}

static void api_lab(sock_t c,const char*body){
    int cl=8,ops=500;
    const char*q=strstr(body,"clients=");
    if(q) cl=atoi(q+8);
    q=strstr(body,"ops=");
    if(q) ops=atoi(q+4);
    Buf o={
        0
    }
    ;
    if(lab_run(cl,ops,&o)!=0){
        free(o.p);
        respond_err(c,400,"the lab is already running, try again in a moment");
        return;
    }
    respond_json(c,200,&o);
    free(o.p);
}

static void serve_index(sock_t c){
    FILE*f=fopen("web/index.html","rb");
    if(!f){
        const char*m="web/index.html not found. Start durablekv.exe from inside the project folder (use run.bat).";
        respond(c,500,"text/plain",m,strlen(m));
        return;
    }
    Buf d={
        0
    }
    ;
    char t[8192];
    size_t r;
    while((r=fread(t,1,sizeof t,f))>0) buf_add(&d,t,r);
    fclose(f);
    respond(c,200,"text/html; charset=utf-8",d.p,d.n);
    free(d.p);
}

static void handle_client(sock_t c,Engine*e){
    Buf req={
        0
    }
    ;
    char tmp[8192];
    size_t hend=0;
    long cl=0;
    int has_kv=0;
    char cid[20];
    cid[0]=0;
    for(;;){
        int r=recv(c,tmp,sizeof tmp,0);
        if(r<=0) break;
        buf_add(&req,tmp,(size_t)r);
        if(!hend){
            char*h=strstr(req.p,"\r\n\r\n");
            if(h){
                hend=(size_t)(h-req.p)+4;
                char*lo=xmemdup0(req.p,hend);
                for(char*q=lo;*q;q++) *q=(char)tolower((unsigned char)*q);
                char*x=strstr(lo,"content-length:");
                if(x) cl=atol(x+15);
                has_kv=strstr(lo,"\r\nx-kv:")!=NULL;
                char*xc=strstr(lo,"\r\nx-client:");
                if(xc){
                    xc+=11;
                    while(*xc==' ') xc++;
                    size_t k=0;
                    while(*xc&&*xc!='\r'&&k<15) cid[k++]=*xc++;
                    cid[k]=0;
                }
                free(lo);
                if(cl<0||cl>MAX_BODY){
                    respond_err(c,413,"request too large");
                    free(req.p);
                    return;
                }
            }
            else if(req.n>65536) break;
        }
        if(hend && req.n>=hend+(size_t)cl) break;
    }
    if(!hend||req.n<hend+(size_t)cl){
        free(req.p);
        return;
    }
    char method[8]={
        0
    }
    ,path[1024]={
        0
    }
    ;
    if(sscanf(req.p,"%7s %1023s",method,path)!=2){
        respond_err(c,400,"bad request");
        free(req.p);
        return;
    }
    char*body=xmemdup0(req.p+hend,(size_t)cl);
    char*query=strchr(path,'?');
    if(query) *query++=0;
    else query=(char*)"";
    int post=!strcmp(method,"POST");
    if(post && !has_kv){
        respond_err(c,403,"missing X-KV header");
    }
    else {
        if(!cid[0]){
            const char*qq=strstr(query,"client=");
            if(qq){
                size_t k=0;
                qq+=7;
                while(*qq&&*qq!='&'&&k<15) cid[k++]=(char)tolower((unsigned char)*qq++);
                cid[k]=0;
            }
        }
        /* GET requests only READ, so any number of them may run at the same time (shared lock). POST requests change data (exclusive lock). */
        if(!strcmp(method,"GET")&&!strcmp(path,"/")) serve_index(c);
        else if(!strcmp(method,"GET")&&!strcmp(path,"/api/hello")){
            Buf o={
                0
            }
            ;
            CLK_LOCK();
            Client*cl2=client_touch(cid);
            buf_printf(&o,"{\"id\":\"%s\"}",cl2->id);
            CLK_UNLOCK();
            respond_json(c,200,&o);
            free(o.p);
        }
        else if(!strcmp(method,"GET")&&!strcmp(path,"/api/state")){
            RLOCK();
            api_state(c,e,cid);
            RUNLOCK();
        }
        else if(!strcmp(method,"GET")&&!strcmp(path,"/api/get")){
            RLOCK();
            api_get(c,e,query);
            RUNLOCK();
        }
        else if(!strcmp(method,"GET")&&!strcmp(path,"/api/disk")){
            RLOCK();
            api_disk(c,e);
            RUNLOCK();
        }
        else if(post&&!strcmp(path,"/api/commands")){
            LOCK();
            api_commands(c,e,cid,body,(size_t)cl);
            UNLOCK();
        }
        else if(post&&!strcmp(path,"/api/run")){
            LOCK();
            api_run(c,e,cid);
            UNLOCK();
        }
        else if(post&&!strcmp(path,"/api/lab")) api_lab(c,body);
        else respond_err(c,404,"not found");
    }
    free(body);
    free(req.p);
}
typedef struct {
    sock_t c;
    Engine*e;
}
Job;
#ifdef _WIN32

static DWORD WINAPI worker(LPVOID p){
    Job*j=(Job*)p;
    handle_client(j->c,j->e);
    closesock(j->c);
    free(j);
    return 0;
}
#else

static void *worker(void*p){
    Job*j=(Job*)p;
    handle_client(j->c,j->e);
    closesock(j->c);
    free(j);
    return NULL;
}
#endif

static int serve(Engine*e,int port,int open_browser){
#ifdef _WIN32
    WSADATA w;
    if(WSAStartup(MAKEWORD(2,2),&w)!=0){
        fprintf(stderr,"WSAStartup failed\n");
        return 1;
    }
#endif
    sock_t s=SOCK_BAD;
    int tries;
    for(tries=0;tries<20;tries++,port++){
        s=socket(AF_INET,SOCK_STREAM,0);
        if(s==SOCK_BAD){
            fprintf(stderr,"socket() failed\n");
            return 1;
        }
#ifdef _WIN32
        int ex=1;
        setsockopt(s,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,(const char*)&ex,sizeof ex);
#else
        int ru=1;
        setsockopt(s,SOL_SOCKET,SO_REUSEADDR,&ru,sizeof ru);
#endif
        struct sockaddr_in a;
        memset(&a,0,sizeof a);
        a.sin_family=AF_INET;
        a.sin_port=htons((unsigned short)port);
        a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        /* this PC only */
        if(bind(s,(struct sockaddr*)&a,sizeof a)==0&&listen(s,32)==0) break;
        closesock(s);
        s=SOCK_BAD;
        printf("Port %d is busy, trying %d ...\n",port,port+1);
    }
    if(s==SOCK_BAD){
        fprintf(stderr,"No free port found. Close other programs or use --port N\n");
        return 1;
    }
    printf("\nKV Store is running:  http://localhost:%d\nKeep this window open. Press Ctrl+C to stop.\n",port);
#ifdef _WIN32
    if(open_browser){
        char cmd[128];
        snprintf(cmd,sizeof cmd,"start \"\" http://localhost:%d",port);
        system(cmd);
    }
#else
    (void)open_browser;
#endif
    for(;;){
        sock_t c=accept(s,NULL,NULL);
        if(c==SOCK_BAD) continue;
#ifdef _WIN32
        DWORD to=10000;
        setsockopt(c,SOL_SOCKET,SO_RCVTIMEO,(const char*)&to,sizeof to);
#else
        struct timeval to={
            10,0
        }
        ;
        setsockopt(c,SOL_SOCKET,SO_RCVTIMEO,&to,sizeof to);
#endif
        Job*j=xcalloc(1,sizeof *j);
        j->c=c;
        j->e=e;
#ifdef _WIN32
        HANDLE h=CreateThread(NULL,0,worker,j,0,NULL);
        if(h) CloseHandle(h);
        else {
            closesock(c);
            free(j);
        }
#else
        pthread_t t;
        if(pthread_create(&t,NULL,worker,j)==0) pthread_detach(t);
        else {
            closesock(c);
            free(j);
        }
#endif
    }
}
