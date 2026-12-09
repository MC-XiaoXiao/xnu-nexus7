/* Install newly generated material once. Existing files are never replaced. */
typedef long ssize_t;
extern void *dlopen(const char *,int);
extern void *dlsym(void *,const char *);
extern int printf(const char *,...);
static void clear(void *p,unsigned n){volatile unsigned char *b=p;while(n--)*b++=0;}
static int same(const char *a,const char *b){while(*a && *a==*b){++a;++b;}return *a==*b;}
int main(int argc,char **argv) {
    if(argc!=2 || (!same(argv[1],"keys") && !same(argv[1],"entropy")))return 1;
    int keys=same(argv[1],"keys");unsigned expected=keys?216:64;
    void *system=dlopen("/usr/lib/libSystem.B.dylib",2);
    int (*openFile)(const char *,int,...)=system?dlsym(system,"open"):0;
    ssize_t (*readBytes)(int,void *,unsigned long)=system?dlsym(system,"read"):0;
    ssize_t (*writeBytes)(int,const void *,unsigned long)=system?dlsym(system,"write"):0;
    int (*flush)(int)=system?dlsym(system,"fsync"):0;
    int (*closeFile)(int)=system?dlsym(system,"close"):0;
    int (*removeFile)(const char *)=system?dlsym(system,"unlink"):0;
    unsigned (*effectiveUID)(void)=system?dlsym(system,"geteuid"):0;
    if(!openFile || !readBytes || !writeBytes || !flush || !closeFile || !removeFile || !effectiveUID || effectiveUID()!=0)return 1;
    unsigned char material[216],extra;unsigned received=0;
    while(received<expected) {
        ssize_t n=readBytes(0,material+received,expected-received);
        if(n<=0){clear(material,sizeof(material));return 1;}received+=(unsigned)n;
    }
    if(readBytes(0,&extra,1)!=0){clear(material,sizeof(material));return 1;}
    const unsigned char header[8]={'N','7','K','S',1,0,0,0};unsigned bad=0;
    if(keys) {
        for(unsigned i=0;i<8;++i)bad|=material[i]^header[i];
        unsigned nonzero=0;for(unsigned i=8;i<24;++i)nonzero|=material[i];bad|=!nonzero;
        for(unsigned i=0;i<6;++i) {
            nonzero=0;for(unsigned j=0;j<32;++j)nonzero|=material[24+i*32+j];bad|=!nonzero;
            for(unsigned j=0;j<i;++j) {
                unsigned diff=0;for(unsigned k=0;k<32;++k)diff|=material[24+i*32+k]^material[24+j*32+k];
                bad|=!diff;
            }
        }
    } else {
        unsigned nonzero=0;for(unsigned i=0;i<expected;++i)nonzero|=material[i];bad|=!nonzero;
    }
    if(bad){clear(material,sizeof(material));return 1;}
    const char *path=keys?"/private/var/db/nexus7-keystore-v1":"/private/var/db/nexus7-entropy-v1";
    // Darwin O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW. Never truncate an existing key.
    int fd=openFile(path,0x0b01,0600);if(fd<0){clear(material,sizeof(material));return 2;}
    unsigned written=0;int success=1;
    while(written<expected) {
        ssize_t n=writeBytes(fd,material+written,expected-written);
        if(n<=0){success=0;break;}written+=(unsigned)n;
    }
    if(success && flush(fd))success=0;
    if(closeFile(fd))success=0;
    clear(material,sizeof(material));
    if(!success){removeFile(path);return 1;}
    printf("N7_KEYSTORE_PROVISION kind=%s created=1 bytes=%u\n",keys?"keys":"entropy",expected);return 0;
}
