/* PARSER: validates JSON and converts user command text into a Cmd structure. */

/* ============================================================ PARSING ====
* 1. JSON parser (recursive descent): validates a document and rewrites it
*    in compact form. Grammar: value = object | array | string | number | true | false | null
* 2. Command tokenizer + grammar:
*      PUT    key value|{json}|[json]     GET  key [field.path]
*      DELETE key                         SCAN prefix|*
*      FIND   field.path value
*    Words are separated by spaces; use "double quotes" for keys/values with spaces.
*/
typedef struct {
    const char*s;
    size_t n,i;
    int depth;
    const char*err;
    Buf*out;
}
JP;

static void jws(JP*j){
    while(j->i<j->n&&(j->s[j->i]==' '||j->s[j->i]=='\t'||j->s[j->i]=='\n'||j->s[j->i]=='\r')) j->i++;
}

static int jval(JP*j);

static int jstr(JP*j){
    size_t st=j->i;
    j->i++;
    while(j->i<j->n){
        unsigned char c=(unsigned char)j->s[j->i];
        if(c=='"'){
            j->i++;
            buf_add(j->out,j->s+st,j->i-st);
            return 0;
        }
        if(c<0x20){
            j->err="control character inside string";
            return -1;
        }
        if(c=='\\'){
            j->i++;
            if(j->i>=j->n){
                j->err="bad escape";
                return -1;
            }
            char e=j->s[j->i];
            if(e&&strchr("\"\\/bfnrt",e)) j->i++;
            else if(e=='u'){
                j->i++;
                for(int k=0;k<4;k++){
                    if(j->i>=j->n||hexv(j->s[j->i])<0){
                        j->err="bad \\u escape";
                        return -1;
                    }
                    j->i++;
                }
            }
            else {
                j->err="bad escape";
                return -1;
            }
        }
        else j->i++;
    }
    j->err="string is not closed";
    return -1;
}

static int jnum(JP*j){
    size_t st=j->i;
    const char*s=j->s;
    size_t n=j->n;
    if(j->i<n&&s[j->i]=='-') j->i++;
    if(j->i>=n||!isdigit((unsigned char)s[j->i])){
        j->err="bad number";
        return -1;
    }
    if(s[j->i]=='0') j->i++;
    else while(j->i<n&&isdigit((unsigned char)s[j->i])) j->i++;
    if(j->i<n&&s[j->i]=='.'){
        j->i++;
        if(j->i>=n||!isdigit((unsigned char)s[j->i])){
            j->err="bad number";
            return -1;
        }
        while(j->i<n&&isdigit((unsigned char)s[j->i])) j->i++;
    }
    if(j->i<n&&(s[j->i]=='e'||s[j->i]=='E')){
        j->i++;
        if(j->i<n&&(s[j->i]=='+'||s[j->i]=='-')) j->i++;
        if(j->i>=n||!isdigit((unsigned char)s[j->i])){
            j->err="bad number";
            return -1;
        }
        while(j->i<n&&isdigit((unsigned char)s[j->i])) j->i++;
    }
    if(j->i<n&&(isalnum((unsigned char)s[j->i])||s[j->i]=='.')){
        j->err="bad number";
        return -1;
    }
    buf_add(j->out,s+st,j->i-st);
    return 0;
}

static int jval(JP*j){
    jws(j);
    if(j->i>=j->n){
        j->err="unexpected end";
        return -1;
    }
    char c=j->s[j->i];
    if(++j->depth>32){
        j->err="nested too deeply";
        return -1;
    }
    int r=-1;
    if(c=='"') r=jstr(j);
    else if(c=='{'||c=='['){
        char close=c=='{'?'}':']';
        buf_add(j->out,&c,1);
        j->i++;
        jws(j);
        if(j->i<j->n&&j->s[j->i]==close){
            buf_add(j->out,&close,1);
            j->i++;
            r=0;
        }
        else for(;;){
            jws(j);
            if(close=='}'){
                if(j->i>=j->n||j->s[j->i]!='"'){
                    j->err="object key must be a \"string\"";
                    break;
                }
                if(jstr(j)!=0) break;
                jws(j);
                if(j->i>=j->n||j->s[j->i]!=':'){
                    j->err="expected ':' after key";
                    break;
                }
                buf_str(j->out,":");
                j->i++;
            }
            if(jval(j)!=0) break;
            jws(j);
            if(j->i<j->n&&j->s[j->i]==','){
                buf_str(j->out,",");
                j->i++;
                continue;
            }
            if(j->i<j->n&&j->s[j->i]==close){
                buf_add(j->out,&close,1);
                j->i++;
                r=0;
                break;
            }
            j->err=close=='}'?"expected ',' or '}'":"expected ',' or ']'";
            break;
        }
    }
    else if(c=='-'||isdigit((unsigned char)c)) r=jnum(j);
    else {
        const char*w[3]={
            "true","false","null"
        }
        ;
        r=-1;
        j->err="unexpected character";
        for(int k=0;k<3;k++){
            size_t l=strlen(w[k]);
            if(j->n-j->i>=l&&!memcmp(j->s+j->i,w[k],l)){
                buf_str(j->out,w[k]);
                j->i+=l;
                r=0;
                break;
            }
        }
    }
    j->depth--;
    return r;
}

static int json_compact(const char*s,size_t n,Buf*out,char*err,size_t es){
    JP j;
    j.s=s;
    j.n=n;
    j.i=0;
    j.depth=0;
    j.err=NULL;
    j.out=out;
    if(jval(&j)!=0){
        snprintf(err,es,"invalid JSON: %s (at character %lu of the value)",j.err?j.err:"error",(unsigned long)j.i+1);
        return -1;
    }
    jws(&j);
    if(j.i<n){
        snprintf(err,es,"invalid JSON: extra text after the document (at character %lu of the value)",(unsigned long)j.i+1);
        return -1;
    }
    return 0;
}
/* Navigation inside a stored (already validated, compact) document */

static const char *jskip(const char*p){
    if(*p=='"'){
        p++;
        while(*p!='"'){
            if(*p=='\\') p++;
            p++;
        }
        return p+1;
    }
    if(*p=='{'||*p=='['){
        char close=*p=='{'?'}':']';
        p++;
        if(*p==close) return p+1;
        for(;;){
            if(close=='}'){
                p=jskip(p);
                p++;
            }
            p=jskip(p);
            if(*p==','){
                p++;
                continue;
            }
            return p+1;
        }
    }
    while(*p&&*p!=','&&*p!='}'&&*p!=']') p++;
    return p;
}

static const char *jpath(const char*doc,const char*path){
    /* "address.city", "skills.0" -> start of value or NULL */
    const char*p=doc,*seg=path;
    while(*seg){
        size_t sl=strcspn(seg,".");
        if(sl==0) return NULL;
        if(*p=='{'){
            p++;
            if(*p=='}') return NULL;
            for(;;){
                const char*ks=p+1,*ke=ks;
                while(*ke!='"'){
                    if(*ke=='\\') ke++;
                    ke++;
                }
                const char*vs=ke+2;
                if((size_t)(ke-ks)==sl&&!memcmp(ks,seg,sl)){
                    p=vs;
                    break;
                }
                p=jskip(vs);
                if(*p==','){
                    p++;
                    continue;
                }
                return NULL;
            }
        }
        else if(*p=='['){
            if(sl>9) return NULL;
            long idx=0;
            for(size_t k=0;k<sl;k++){
                if(!isdigit((unsigned char)seg[k])) return NULL;
                idx=idx*10+(seg[k]-'0');
            }
            p++;
            if(*p==']') return NULL;
            long i=0;
            for(;;){
                if(i==idx) break;
                p=jskip(p);
                if(*p==','){
                    p++;
                    i++;
                    continue;
                }
                return NULL;
            }
        }
        else return NULL;
        seg+=sl;
        if(*seg=='.') seg++;
    }
    return p;
}

static void jscalar(const char*v,Buf*b){
    /* text used when comparing: strings without quotes, numbers/true/false/null as written */
    if(*v=='"'){
        const char*e=jskip(v);
        buf_add(b,v+1,(size_t)(e-v)-2);
    }
    else if(*v!='{'&&*v!='['){
        const char*e=jskip(v);
        buf_add(b,v,(size_t)(e-v));
    }
}

static int is_json_number(const char*s){
    Buf t={
        0
    }
    ;
    JP j;
    j.s=s;
    j.n=strlen(s);
    j.i=0;
    j.depth=0;
    j.err=NULL;
    j.out=&t;
    int ok=j.n>0&&jnum(&j)==0&&j.i==j.n;
    free(t.p);
    return ok;
}

static void json_quote(Buf*b,const char*s){
    buf_str(b,"\"");
    for(;*s;s++){
        unsigned char c=(unsigned char)*s;
        if(c=='"'||c=='\\'){
            char t[2]={
                '\\',(char)c
            }
            ;
            buf_add(b,t,2);
        }
        else if(c<0x20){
            char t[8];
            snprintf(t,sizeof t,"\\u%04x",c);
            buf_str(b,t);
        }
        else buf_add(b,(const char*)&c,1);
    }
    buf_str(b,"\"");
}
/* ---- tokenizer */

static int ieq(const char*a,size_t n,const char*w){
    if(strlen(w)!=n) return 0;
    for(size_t i=0;i<n;i++) if(toupper((unsigned char)a[i])!=w[i]) return 0;
    return 1;
}

static int has_ctrl(const char*s,size_t n){
    for(size_t i=0;i<n;i++){
        unsigned char c=(unsigned char)s[i];
        if(c<0x20||c==0x7f) return 1;
    }
    return 0;
}
/* returns 0 = token read, 1 = nothing left, -1 = error */

static int next_token(const char**pp,const char*end,char**tok,char*err,size_t es){
    const char*p=*pp;
    while(p<end&&isspace((unsigned char)*p)) p++;
    if(p>=end){
        *pp=p;
        return 1;
    }
    Buf b={
        0
    }
    ;
    if(*p=='"'){
        const char*q=p+1;
        int closed=0;
        while(q<end){
            if(*q=='\\'){
                if(q+1>=end||(q[1]!='"'&&q[1]!='\\')){
                    snprintf(err,es,"bad escape inside quotes (use \\\" or \\\\)");
                    free(b.p);
                    return -1;
                }
                buf_add(&b,q+1,1);
                q+=2;
            }
            else if(*q=='"'){
                closed=1;
                q++;
                break;
            }
            else {
                buf_add(&b,q,1);
                q++;
            }
        }
        if(!closed){
            snprintf(err,es,"missing closing quote");
            free(b.p);
            return -1;
        }
        if(q<end&&!isspace((unsigned char)*q)){
            snprintf(err,es,"unexpected text right after closing quote");
            free(b.p);
            return -1;
        }
        p=q;
    }
    else {
        const char*q=p;
        while(q<end&&!isspace((unsigned char)*q)) q++;
        buf_add(&b,p,(size_t)(q-p));
        p=q;
    }
    *tok=b.p?b.p:xstrdup("");
    *pp=p;
    return 0;
}
/* Parse one line typed by the user. 0 = ok, 1 = blank line, -1 = error (message in err) */

static int parse_user_line(const char*s,Cmd*out,char*err,size_t es){
    const char*p=s;
    while(*p&&isspace((unsigned char)*p)) p++;
    const char*end=p+strlen(p);
    while(end>p&&isspace((unsigned char)end[-1])) end--;
    if(p==end) return 1;
    char *verb=NULL,*key=NULL,*val=NULL,*extra=NULL;
    int rc;
    CType t;
    rc=next_token(&p,end,&verb,err,es);
    if(rc!=0) goto bad;
    size_t vl=strlen(verb);
    if(ieq(verb,vl,"SET")) t=C_PUT;
    else if(ieq(verb,vl,"GET")) t=C_GET;
    else if(ieq(verb,vl,"DEL")) t=C_DEL;
    else if(ieq(verb,vl,"EXISTS")) t=C_EXISTS;
    else if(ieq(verb,vl,"KEYS")) t=C_SCAN;
    else if(ieq(verb,vl,"FIND")) t=C_FIND;
    else if(ieq(verb,vl,"SAVE")) t=C_SAVE;
    else if(ieq(verb,vl,"BGSAVE")) t=C_BGSAVE;
    else if(ieq(verb,vl,"BGREWRITEAOF")) t=C_REWRITE;
    else if(ieq(verb,vl,"INCR")) t=C_INCR;
    else if(ieq(verb,vl,"DECR")) t=C_DECR;
    else if(ieq(verb,vl,"APPEND")) t=C_APPEND;
    else if(ieq(verb,vl,"STRLEN")) t=C_STRLEN;
    else if(ieq(verb,vl,"DBSIZE")) t=C_DBSIZE;
    else if(ieq(verb,vl,"FLUSHALL")) t=C_FLUSHALL;
    else if(ieq(verb,vl,"HSET")) t=C_HSET;
    else if(ieq(verb,vl,"HGET")) t=C_HGET;
    else if(ieq(verb,vl,"HDEL")) t=C_HDEL;
    else if(ieq(verb,vl,"HGETALL")) t=C_HGETALL;
    else if(ieq(verb,vl,"HEXISTS")) t=C_HEXISTS;
    else if(ieq(verb,vl,"HLEN")) t=C_HLEN;
    else if(ieq(verb,vl,"HKEYS")) t=C_HKEYS;
    else if(ieq(verb,vl,"HVALS")) t=C_HVALS;
    else if(ieq(verb,vl,"MSET")) t=C_MSET;
    else if(ieq(verb,vl,"MGET")) t=C_MGET;
    else if(ieq(verb,vl,"SETNX")) t=C_SETNX;
    else {
        const char*hint=ieq(verb,vl,"PUT")?" Did you mean SET?":ieq(verb,vl,"DELETE")?" Did you mean DEL?":ieq(verb,vl,"SCAN")?" Did you mean KEYS?":"";
        snprintf(err,es,"invalid command '%.20s'.%s",verb,hint);
        goto bad;
    }
    if(t==C_MSET||t==C_MGET){
        /* MSET k v [k v ...]   MGET k [k ...] */
        Buf ob={
            0
        }
        ;
        size_t cnt=0;
        char*tok=NULL;
        buf_str(&ob,t==C_MSET?"{":"[");
        for(;;){
            rc=next_token(&p,end,&tok,err,es);
            if(rc<0){
                free(ob.p);
                goto bad;
            }
            if(rc==1) break;
            int is_key=(t==C_MGET)||(cnt%2==0);
            const char*m=NULL;
            if(has_ctrl(tok,strlen(tok))) m="control characters are not allowed";
            else if(tok[0]==0) m=is_key?"key must not be empty":"value must not be empty";
            else if(strlen(tok)>(is_key?(size_t)MAX_KEY:(size_t)MAX_VALUE)) m=is_key?"key is too long":"value is too long";
            if(m){
                snprintf(err,es,"%s",m);
                free(tok);
                free(ob.p);
                goto bad;
            }
            if(t==C_MSET){
                if(cnt%2==0){
                    if(cnt) buf_str(&ob,",");
                    json_quote(&ob,tok);
                    buf_str(&ob,":");
                }
                else if(tok[0]=='{'||tok[0]=='['){
                    Buf cb={
                        0
                    }
                    ;
                    if(json_compact(tok,strlen(tok),&cb,err,es)!=0){
                        free(cb.p);
                        free(tok);
                        free(ob.p);
                        goto bad;
                    }
                    buf_str(&ob,cb.p);
                    free(cb.p);
                }
                else json_quote(&ob,tok);
            }
            else {
                if(cnt) buf_str(&ob,",");
                json_quote(&ob,tok);
            }
            free(tok);
            cnt++;
        }
        if(t==C_MSET&&(cnt==0||cnt%2)){
            snprintf(err,es,"MSET needs key value pairs: MSET key value [key value ...]");
            free(ob.p);
            goto bad;
        }
        if(t==C_MGET&&cnt==0){
            snprintf(err,es,"MGET needs at least one key: MGET key [key ...]");
            free(ob.p);
            goto bad;
        }
        if(ob.n>60000){
            snprintf(err,es,"too much data in one command");
            free(ob.p);
            goto bad;
        }
        buf_str(&ob,t==C_MSET?"}":"]");
        out->id=0;
        out->tag=NULL;
        out->t=t;
        out->key=xstrdup("-");
        out->val=ob.p;
        free(verb);
        free(extra);
        return 0;
    }
    if(t==C_SAVE||t==C_BGSAVE||t==C_REWRITE||t==C_DBSIZE||t==C_FLUSHALL){
        /* persistence commands: no arguments */
        rc=next_token(&p,end,&extra,err,es);
        if(rc==0){
            snprintf(err,es,"%s takes no arguments",opname(t));
            goto bad;
        }
        if(rc<0) goto bad;
        out->id=0;
        out->tag=NULL;
        out->t=t;
        out->key=xstrdup("-");
        out->val=xstrdup("");
        free(verb);
        free(extra);
        return 0;
    }
    rc=next_token(&p,end,&key,err,es);
    if(rc<0) goto bad;
    if(rc==1||key[0]==0){
        snprintf(err,es,t==C_SCAN?"KEYS needs a pattern (example: KEYS user:*)":t==C_FIND?"FIND needs a field name":"missing key");
        goto bad;
    }
    if(strlen(key)>MAX_KEY){
        snprintf(err,es,"key longer than %d bytes",MAX_KEY);
        goto bad;
    }
    if(t==C_HSET||t==C_HDEL){
        /* HSET key f v [f v ...]   HDEL key f [f ...] */
        Buf ob={
            0
        }
        ;
        size_t cnt=0;
        char*tok=NULL;
        buf_str(&ob,t==C_HSET?"{":"[");
        for(;;){
            rc=next_token(&p,end,&tok,err,es);
            if(rc<0){
                free(ob.p);
                goto bad;
            }
            if(rc==1) break;
            int is_field=(t==C_HDEL)||(cnt%2==0);
            if(is_field&&tok[0]==0){
                snprintf(err,es,"field name must not be empty");
                free(tok);
                free(ob.p);
                goto bad;
            }
            if(t==C_HSET){
                if(cnt%2==0){
                    if(cnt) buf_str(&ob,",");
                    json_quote(&ob,tok);
                    buf_str(&ob,":");
                }
                else if(is_json_number(tok)) buf_str(&ob,tok);
                else json_quote(&ob,tok);
            }
            else {
                if(cnt) buf_str(&ob,",");
                json_quote(&ob,tok);
            }
            free(tok);
            cnt++;
        }
        if(t==C_HSET&&(cnt==0||cnt%2)){
            snprintf(err,es,"HSET needs field/value pairs: HSET key field value [field value ...]");
            free(ob.p);
            goto bad;
        }
        if(t==C_HDEL&&cnt==0){
            snprintf(err,es,"HDEL needs at least one field: HDEL key field [field ...]");
            free(ob.p);
            goto bad;
        }
        buf_str(&ob,t==C_HSET?"}":"]");
        val=ob.p;
        if(strlen(val)>MAX_VALUE){
            snprintf(err,es,"too much data (limit %d bytes)",MAX_VALUE);
            goto bad;
        }
    }
    else if(t==C_HGET||t==C_HEXISTS){
        /* HGET key field */
        rc=next_token(&p,end,&val,err,es);
        if(rc<0) goto bad;
        if(rc==1||val[0]==0){
            snprintf(err,es,"%s needs a field name: %s key field",opname(t),opname(t));
            goto bad;
        }
        rc=next_token(&p,end,&extra,err,es);
        if(rc==0){
            snprintf(err,es,"too many arguments (%s key field)",opname(t));
            goto bad;
        }
        if(rc<0) goto bad;
    }
    else if(t==C_PUT||t==C_FIND||t==C_APPEND||t==C_SETNX){
        const char*r=p;
        while(r<end&&isspace((unsigned char)*r)) r++;
        if(r==end){
            snprintf(err,es,t==C_PUT?"SET needs a value":t==C_SETNX?"SETNX needs a value":t==C_APPEND?"APPEND needs a value":"FIND needs a value to compare");
            goto bad;
        }
        if((t==C_PUT||t==C_SETNX)&&(*r=='{'||*r=='[')){
            /* JSON document: validate + compact */
            Buf cb={
                0
            }
            ;
            if(json_compact(r,(size_t)(end-r),&cb,err,es)!=0){
                free(cb.p);
                goto bad;
            }
            val=cb.p;
        }
        else if(*r=='"'){
            /* quoted string value */
            rc=next_token(&r,end,&val,err,es);
            if(rc!=0){
                if(rc==1) snprintf(err,es,"missing value");
                goto bad;
            }
            rc=next_token(&r,end,&extra,err,es);
            if(rc==0){
                snprintf(err,es,"unexpected text after the quoted value (put the whole value in one pair of quotes)");
                goto bad;
            }
            if(rc<0) goto bad;
            if(val[0]==0){
                snprintf(err,es,"value must not be empty");
                goto bad;
            }
        }
        else val=xmemdup0(r,(size_t)(end-r));
        /* plain text: rest of the line */
        if((t==C_PUT||t==C_SETNX)&&(val[0]=='{'||val[0]=='[')){
            /* values that look like JSON must BE valid JSON */
            Buf cb={
                0
            }
            ;
            if(json_compact(val,strlen(val),&cb,err,es)!=0){
                free(cb.p);
                goto bad;
            }
            free(val);
            val=cb.p;
        }
        if(strlen(val)>MAX_VALUE){
            snprintf(err,es,"value longer than %d bytes",MAX_VALUE);
            goto bad;
        }
    }
    else if(t==C_GET){
        rc=next_token(&p,end,&val,err,es);
        if(rc<0) goto bad;
        if(rc==1) val=xstrdup("");
        rc=next_token(&p,end,&extra,err,es);
        if(rc==0){
            snprintf(err,es,"too many arguments (GET key [field.path])");
            goto bad;
        }
        if(rc<0) goto bad;
    }
    else {
        rc=next_token(&p,end,&extra,err,es);
        if(rc==0){
            snprintf(err,es,"too many arguments");
            goto bad;
        }
        if(rc<0) goto bad;
        val=xstrdup("");
    }
    if(has_ctrl(key,strlen(key))||has_ctrl(val,strlen(val))){
        snprintf(err,es,"control characters are not allowed");
        goto bad;
    }
    out->id=0;
    out->tag=NULL;
    out->t=t;
    out->key=key;
    out->val=val;
    free(verb);
    free(extra);
    return 0;
    bad:
    free(verb);
    free(key);
    free(val);
    free(extra);
    return -1;
}
