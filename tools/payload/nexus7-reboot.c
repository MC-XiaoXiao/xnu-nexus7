/* Static root-only command, usable from the serial bash launchd service. */
typedef unsigned int u32;
extern int n7_syscall(int,u32,u32,u32,u32,u32,u32);
void start(void) {
    n7_syscall(36,0,0,0,0,0,0); /* sync */
    int error=n7_syscall(55,0,0,0,0,0,0); /* RB_AUTOBOOT: terminate writers and unmount before reset */
    n7_syscall(1,error<0?(u32)-error:1,0,0,0,0,0);
    for(;;){}
}
