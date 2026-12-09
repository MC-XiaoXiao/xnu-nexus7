/* SPDX-License-Identifier: BSD-2-Clause */
#include <stdio.h>
#include "../../xnu/iokit/Drivers/KernelBuiltIn/BrcmWLAN/BrcmSDIOProtocol.h"
int main(int argc,char **argv) {
    if(argc!=2)return 2;FILE *f=fopen(argv[1],"rb");if(!f)return 2;
    unsigned char text[16385],out[16384];unsigned n=fread(text,1,sizeof(text),f);bool error=ferror(f)!=0;fclose(f);
    unsigned length;if(error || n>16384 || !BrcmSDIO::nvram(text,n,out,sizeof(out),length))return 1;
    return fwrite(out,1,length,stdout)==length?0:1;
}
