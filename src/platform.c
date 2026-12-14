/* PLATFORM LAYER: Windows/Linux file, socket, thread and lock helpers. */

/*
* durablekv.c - Persistent key-value store with deferred command execution.
*
*   commands.txt : every entered command, saved immediately (NOT executed)
*   store.txt    : commands that were executed (append-only committed log)
*
* Each line:  id <TAB> OP <TAB> key <TAB> value <TAB> crc32 <NEWLINE>
* key/value are percent-encoded, so they never contain TAB or NEWLINE.
* A line only counts if it ends with NEWLINE and its CRC matches, so a
* half-written (torn) last line is detected and dropped on startup.
*
* Duplicate-execution protection: command ids only go up. store.txt keeps
* the id of every executed command. Pending = ids in commands.txt that are
* larger than the highest id in store.txt.
*/
#ifndef _WIN32
#define _DEFAULT_SOURCE
#define _XOPEN_SOURCE 700
#endif

#ifdef __MINGW32__
#define __USE_MINGW_ANSI_STDIO 1
#endif
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#ifdef _WIN32
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #include <io.h>
  #include <direct.h>
  #include <process.h>
typedef SOCKET sock_t;
  #define SOCK_BAD INVALID_SOCKET
  #define closesock closesocket
  #define kv_open  _open
  #define kv_close _close
  #define kv_write _write
  #define F_APPEND (_O_WRONLY|_O_APPEND|_O_CREAT|_O_BINARY)
  #define F_TRUNC  (_O_WRONLY|_O_BINARY)
  #define F_MODE   (_S_IREAD|_S_IWRITE)
  #define F_NEW    (_O_WRONLY|_O_CREAT|_O_TRUNC|_O_BINARY)

static int  kv_replace(const char*from,const char*to){
    return MoveFileExA(from,to,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)?0:-1;
}

static int  kv_sync(int fd){
    return _commit(fd);
}
/* FlushFileBuffers */

static int  kv_trunc(int fd,long long n){
    return (int)_chsize_s(fd,(__int64)n);
}

static void kv_mkdir(const char*p){
    _mkdir(p);
}

static double now_sec(void){
    LARGE_INTEGER f,c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart/(double)f.QuadPart;
}

static void kv_sleep_ms(int ms){
    Sleep((DWORD)ms);
}
/* Engine lock: many readers OR one writer (Slim Reader/Writer lock). Small extra locks for the client table and the lab. */
static SRWLOCK g_rw;
  #define LOCK()    AcquireSRWLockExclusive(&g_rw)
  #define UNLOCK()  ReleaseSRWLockExclusive(&g_rw)
  #define RLOCK()   AcquireSRWLockShared(&g_rw)
  #define RUNLOCK() ReleaseSRWLockShared(&g_rw)
static CRITICAL_SECTION g_clk, g_lab;
  #define CLK_LOCK()   EnterCriticalSection(&g_clk)
  #define CLK_UNLOCK() LeaveCriticalSection(&g_clk)
  #define LAB_LOCK()   EnterCriticalSection(&g_lab)
  #define LAB_UNLOCK() LeaveCriticalSection(&g_lab)

static void init_locks(void){
    InitializeSRWLock(&g_rw);
    InitializeCriticalSection(&g_clk);
    InitializeCriticalSection(&g_lab);
}

static void yield_cpu(void){
    SwitchToThread();
}

static void sleep_ms(int ms){
    Sleep((DWORD)ms);
}
typedef void (*thread_fn)(void*);
typedef struct {
    thread_fn f;
    void*a;
}
ThrArg;

static DWORD WINAPI thr_tramp(LPVOID p){
    ThrArg t=*(ThrArg*)p;
    free(p);
    t.f(t.a);
    return 0;
}

static int start_thread(thread_fn f,void*a){
    ThrArg*t=(ThrArg*)malloc(sizeof *t);
    if(!t) return -1;
    t->f=f;
    t->a=a;
    HANDLE h=CreateThread(NULL,0,thr_tramp,t,0,NULL);
    if(!h){
        free(t);
        return -1;
    }
    CloseHandle(h);
    return 0;
}
#else
  #include <unistd.h>
  #include <time.h>
  #include <pthread.h>
  #include <sched.h>
  #include <sys/time.h>
  #include <sys/socket.h>
  #include <netinet/in.h>
  #include <arpa/inet.h>
typedef int sock_t;
  #define SOCK_BAD (-1)
  #define closesock close
  #define kv_open  open
  #define kv_close close
  #define kv_write write
  #define F_APPEND (O_WRONLY|O_APPEND|O_CREAT)
  #define F_TRUNC  (O_WRONLY)
  #define F_MODE   0644
  #define F_NEW    (O_WRONLY|O_CREAT|O_TRUNC)

static int  kv_replace(const char*from,const char*to){
    return rename(from,to);
}

static int  kv_sync(int fd){
    return fsync(fd);
}

static int  kv_trunc(int fd,long long n){
    return ftruncate(fd,(off_t)n);
}

static void kv_mkdir(const char*p){
    mkdir(p,0755);
}

static double now_sec(void){
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return t.tv_sec+t.tv_nsec/1e9;
}

static void kv_sleep_ms(int ms){
    usleep((useconds_t)ms*1000);
}
/* Engine lock: many readers OR one writer (POSIX read-write lock). Small extra locks for the client table and the lab. */
static pthread_rwlock_t g_rw = PTHREAD_RWLOCK_INITIALIZER;
  #define LOCK()    pthread_rwlock_wrlock(&g_rw)
  #define UNLOCK()  pthread_rwlock_unlock(&g_rw)
  #define RLOCK()   pthread_rwlock_rdlock(&g_rw)
  #define RUNLOCK() pthread_rwlock_unlock(&g_rw)
static pthread_mutex_t g_clk = PTHREAD_MUTEX_INITIALIZER, g_lab = PTHREAD_MUTEX_INITIALIZER;
  #define CLK_LOCK()   pthread_mutex_lock(&g_clk)
  #define CLK_UNLOCK() pthread_mutex_unlock(&g_clk)
  #define LAB_LOCK()   pthread_mutex_lock(&g_lab)
  #define LAB_UNLOCK() pthread_mutex_unlock(&g_lab)

static void init_locks(void){
}

static void yield_cpu(void){
    sched_yield();
}

static void sleep_ms(int ms){
    usleep((useconds_t)ms*1000);
}
typedef void (*thread_fn)(void*);
typedef struct {
    thread_fn f;
    void*a;
}
ThrArg;

static void *thr_tramp(void*p){
    ThrArg t=*(ThrArg*)p;
    free(p);
    t.f(t.a);
    return NULL;
}

static int start_thread(thread_fn f,void*a){
    ThrArg*t=(ThrArg*)malloc(sizeof *t);
    if(!t) return -1;
    t->f=f;
    t->a=a;
    pthread_t th;
    if(pthread_create(&th,NULL,thr_tramp,t)!=0){
        free(t);
        return -1;
    }
    pthread_detach(th);
    return 0;
}
#endif
#define MAX_KEY   256
#define MAX_VALUE 4096
#define MAX_BODY  (32*1024*1024)
