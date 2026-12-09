/* launchd owns this PID; exec retains it as the interactive bash job. */
typedef unsigned int u32;
extern int n7_syscall(int,u32,u32,u32,u32,u32,u32);
#define PTR(p) ((u32)(p))
#define CALL(n,a,b,c,d) n7_syscall(n,(u32)(a),(u32)(b),(u32)(c),(u32)(d),0,0)
void start(void) {
    CALL(147,0,0,0,0); /* setsid; launchd may already have made us a leader */
    int fd=CALL(5,PTR("/dev/console"),2,0,0);
    if(fd>=0) {
        CALL(90,fd,0,0,0);CALL(90,fd,1,0,0);CALL(90,fd,2,0,0);
        CALL(54,fd,0x20007461,0,0); /* TIOCSCTTY, then bash sets its tty pgrp */
        if(fd>2)CALL(6,fd,0,0,0);
    }
    /* Interactive bash ignores SIGTERM by default. Load our explicit exit
     * trap so launchd need not wait for its shutdown SIGKILL timeout. */
    char *argv[]={"/bin/bash","--noprofile","--rcfile",
                  "/usr/libexec/nexus7-console.bashrc","-i",0};
    char *env[]={"PATH=/usr/bin:/bin:/usr/sbin:/sbin","HOME=/var/root",
                 "SHELL=/bin/bash","__USE_SYSTEM_LAUNCHD=1","TERM=vt100","PS1=nexus7# ","HISTFILE=/dev/null",0};
    static const char ready[]="[nexus7-shell] exec /bin/bash\n";
    CALL(4,1,PTR(ready),sizeof(ready)-1,0);
    int r=CALL(59,PTR(argv[0]),PTR(argv),PTR(env),0);
    CALL(1,r<0?-r:1,0,0,0);for(;;){}
}
