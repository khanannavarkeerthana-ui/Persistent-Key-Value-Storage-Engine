/* SHARED UTILITIES: dynamic buffers, memory helpers, CRC32 and text encoding. */

/* ------------------------------------------------------------------ utils */

static void *xrealloc(void*p,size_t n){
    p=realloc(p,n);
    if(!p){
        fprintf(stderr,"out of memory\n");
        exit(1);
    }
    return p;
}

static void *xcalloc(size_t a,size_t b){
    void*p=calloc(a,b);
    if(!p){
        fprintf(stderr,"out of memory\n");
        exit(1);
    }
    return p;
}

static char *xmemdup0(const char*s,size_t n){
    char*p=xrealloc(NULL,n+1);
    memcpy(p,s,n);
    p[n]=0;
    return p;
}

static char *xstrdup(const char*s){
    return xmemdup0(s,strlen(s));
}
typedef struct {
    char *p;
    size_t n, cap;
}
Buf;

static void buf_add(Buf*b,const char*s,size_t n){
    if(b->n+n+1>b->cap){
        size_t nc=b->cap?b->cap:256;
        while(nc<b->n+n+1) nc*=2;
        b->p=xrealloc(b->p,nc);
        b->cap=nc;
    }
    if(n) memcpy(b->p+b->n,s,n);
    b->n+=n;
    b->p[b->n]=0;
}

static void buf_str(Buf*b,const char*s){
    buf_add(b,s,strlen(s));
}

static void buf_printf(Buf*b,const char*fmt,...){
    char t[160];
    va_list ap;
    va_start(ap,fmt);
    int n=vsnprintf(t,sizeof t,fmt,ap);
    va_end(ap);
    if(n>0) buf_add(b,t,(size_t)(n<(int)sizeof t?n:(int)sizeof t-1));
}

static uint32_t crc_tab[256];

static void crc_init(void){
    for(uint32_t i=0;i<256;i++){
        uint32_t c=i;
        for(int k=0;k<8;k++) c=(c&1)?0xEDB88320u^(c>>1):c>>1;
        crc_tab[i]=c;
    }
}

static uint32_t crc32b(const char*p,size_t n){
    uint32_t c=0xFFFFFFFFu;
    for(size_t i=0;i<n;i++) c=crc_tab[(c^(unsigned char)p[i])&0xFF]^(c>>8);
    return c^0xFFFFFFFFu;
}

static void enc(Buf*b,const char*s){
    static const char*hx="0123456789ABCDEF";
    for(;*s;s++){
        unsigned char c=(unsigned char)*s;
        if(isalnum(c)||c=='.'||c=='_'||c=='-'||c=='~') buf_add(b,(const char*)&c,1);
        else {
            char t[3]={
                '%',hx[c>>4],hx[c&15]
            }
            ;
            buf_add(b,t,3);
        }
    }
}

static int hexv(int c){
    if(c>='0'&&c<='9')return c-'0';
    if(c>='a'&&c<='f')return c-'a'+10;
    if(c>='A'&&c<='F')return c-'A'+10;
    return -1;
}

static char *dec(const char*s,size_t n){
    /* NULL on bad escape or NUL byte */
    char*o=xrealloc(NULL,n+1);
    size_t k=0;
    for(size_t i=0;i<n;i++){
        if(s[i]=='%'){
            if(i+2>=n){
                free(o);
                return NULL;
            }
            int h=hexv(s[i+1]),l=hexv(s[i+2]);
            if(h<0||l<0||(h==0&&l==0)){
                free(o);
                return NULL;
            }
            o[k++]=(char)(h*16+l);
            i+=2;
        }
        else o[k++]=s[i];
    }
    o[k]=0;
    return o;
}

static void json_esc(Buf*b,const char*s){
    for(;*s;s++){
        unsigned char c=(unsigned char)*s;
        if(c=='"') buf_str(b,"\\\"");
        else if(c=='\\') buf_str(b,"\\\\");
        else if(c<0x20){
            char t[8];
            snprintf(t,sizeof t,"\\u%04x",c);
            buf_str(b,t);
        }
        else buf_add(b,(const char*)&c,1);
    }
}
