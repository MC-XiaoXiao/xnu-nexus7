/* SPDX-License-Identifier: BSD-2-Clause */
/* Inspect the installed firmware and exec its unmodified launchd as PID 1. */
typedef unsigned int u32;
extern int n7_syscall(int, u32, u32, u32, u32, u32, u32);
#define PTR(x) ((u32)(x))
#define CALL(n,a,b,c,d,e,f) n7_syscall(n,(u32)(a),(u32)(b),(u32)(c),(u32)(d),(u32)(e),(u32)(f))
static int console;
static char line[256];
static unsigned used;
static void append(const char *s) { while (*s && used < sizeof(line)-2) line[used++]=*s++; }
static void number(int v) {
    char b[12]; unsigned n=0, a=(unsigned)v;
    if(v<0) { append("-"); a=0-a; }
    do { b[n++]=(char)('0'+a%10); a/=10; } while(a);
    while(n && used<sizeof(line)-2) line[used++]=b[--n];
}
static void begin(const char *s) { used=0; append("[userland] "); append(s); }
static void emit(void) { line[used++]='\n'; CALL(4,console,PTR(line),used,0,0,0); }
static void value(const char *key, int v) { begin(key); append("="); number(v); emit(); }
static int query(const char *name, int *v) {
    int translate[2]={0,3}, mib[16]; u32 size=sizeof(mib), n=0;
    while(name[n]) ++n;
    if(CALL(202,PTR(translate),2,PTR(mib),PTR(&size),PTR(name),n)) return 0;
    unsigned count=size/sizeof(int); size=sizeof(*v);
    return CALL(202,PTR(mib),count,PTR(v),PTR(&size),0,0)==0 && size==sizeof(*v);
}
static void header(const char *path) {
    u32 h[7]={0}; int fd=CALL(5,PTR(path),0,0,0,0,0);
    int n=fd<0 ? fd : CALL(3,fd,PTR(h),sizeof(h),0,0,0);
    if(fd>=0) CALL(6,fd,0,0,0,0,0);
    begin("image="); append(path); append(" bytes="); number(n);
    append(" macho="); number(n==28 && h[0]==0xfeedface);
    append(" cpu="); number(h[1]); append(" subtype="); number(h[2]&0xffffff);
    emit();
}
void start(void) {
    console=CALL(5,PTR("/dev/console"),2,0,0,0,0);
    int pid=CALL(20,0,0,0,0,0,0), sub=-1, cpu=-1;
    value("pid",pid); value("ppid",CALL(39,0,0,0,0,0,0));
    value("query_cpu",query("hw.cputype",&cpu)); value("cpu",cpu);
    value("query_subtype",query("hw.cpusubtype",&sub)); value("subtype",sub);
    header("/sbin/launchd"); header("/usr/lib/dyld");
    header("/usr/sbin/notifyd"); header("/usr/sbin/syslogd"); header("/usr/libexec/xpcd");
    if(pid==1) {
        u32 args[11]={PTR("/dev/disk0s2"),~0U,~0U,0xffff,~0U,~0U,0,4,0,0,1};
        value("remount_rw",CALL(167,PTR("hfs"),PTR("/"),0x10000,PTR(args),0,0));
        char *argv[]={"/sbin/launchd",0};
        char *env[]={"PATH=/usr/bin:/bin:/usr/sbin:/sbin",0};
        begin("exec=/sbin/launchd"); emit();
        value("exec_errno",CALL(59,PTR(argv[0]),PTR(argv),PTR(env),0,0,0));
    }
    /* Stay schedulable after failed exec until the hardware watchdog recovers. */
    for(;;) { int timeout[2]={1,0}; CALL(93,0,0,0,0,PTR(timeout),0); }
}
