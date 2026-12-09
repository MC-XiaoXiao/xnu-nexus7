/* Rename the HFS catalog root and its thread together using libhfs. */
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <zlib.h>
#include <hfs/hfsplus.h>
#include <hfs/hfslib.h>
#include <dmg/dmgfile.h>
#include "abstractfile.h"
char endianness;
static void new_attribute(Volume *v,uint32_t id,const unsigned char *data,size_t size) {
    HFSPlusAttrKey key={0};key.fileID=id;ASCIIToUnicode("com.apple.decmpfs",&key.name);
    key.keyLength=12+2*key.name.length;
    size_t record_size=(sizeof(HFSPlusAttrData)+size+1)&~(size_t)1;
    HFSPlusAttrData *record=calloc(1,record_size);assert(record);
    record->recordType=kHFSPlusAttrInlineData;record->size=size;
    memcpy(record->data,data,size);FLIPENDIAN(record->recordType);FLIPENDIAN(record->size);
    assert(addToBTree(v->attrTree,(BTKey *)&key,record_size,(unsigned char *)record));free(record);
}
static void compression_probe(Volume *v,const char *path,size_t size,int raw) {
    FILE *tmp;AbstractFile *input;
    assert(newFile(path,v));
    HFSPlusCatalogFile *f=(HFSPlusCatalogFile *)getRecordFromPath(path,v,NULL,NULL);
    assert(f&&f->recordType==kHFSPlusFileRecord);
    f->permissions.ownerFlags|=UF_COMPRESSED;
    f->flags|=kHFSHasAttributesMask;
    if (raw) {
        unsigned char attr[16+65]={0};
        assert(size==64);memcpy(attr,"fpmc",4);attr[4]=3;attr[8]=64;attr[16]=0xff;
        for(size_t i=0;i<size;i++) attr[17+i]='A'+i%23;
        io_func *io=openRawFile(f->fileID,&f->dataFork,(HFSPlusCatalogRecord *)f,v);
        assert(io&&allocate((RawFile *)io->data,0));CLOSE(io);
        new_attribute(v,f->fileID,attr,sizeof(attr));
    } else {
        unsigned char *seed=calloc(1,16+compressBound(size)),*bytes=malloc(size);assert(seed&&bytes);
        memcpy(seed,"fpmc",4);seed[4]=3;
        for(unsigned i=0;i<8;i++) seed[8+i]=(uint64_t)size>>(i*8);
        for(size_t i=0;i<size;i++) bytes[i]='A'+i%23;
        uLongf packed=compressBound(size);assert(compress(seed+16,&packed,bytes,size)==Z_OK);
        new_attribute(v,f->fileID,seed,16+packed);free(seed);free(bytes);
        tmp=tmpfile();assert(tmp);
        for(size_t i=0;i<size;i++) assert(fputc('A'+i%23,tmp)!=EOF);
        rewind(tmp);input=createAbstractFileFromFile(tmp);assert(input);
        writeToHFSFile(f,input,v);input->close(input);
    }
    assert(updateCatalog(v,(HFSPlusCatalogRecord *)f));free(f);
}
int main(int argc,char **argv) {
    assert(argc==3 && strlen(argv[2])>0 && strlen(argv[2])<128);
    unsigned short endian=1;endianness=*(unsigned char*)&endian;
    AbstractFile *file=createAbstractFileFromFile(fopen(argv[1],"r+b"));assert(file);
    io_func *io=openDmgFilePartition(file,-1);assert(io);
    Volume *v=openVolume(io);assert(v);
    HFSPlusCatalogKey tk={0},old={0},newkey={0};int exact=0;
    tk.parentID=kHFSRootFolderID;tk.keyLength=6;
    HFSPlusCatalogThread *t=search(v->catalogTree,(BTKey*)&tk,&exact,NULL,NULL);
    assert(t&&exact&&t->recordType==kHFSPlusFolderThreadRecord);
    old.parentID=t->parentID;old.nodeName=t->nodeName;old.keyLength=6+2*old.nodeName.length;
    HFSPlusCatalogFolder *root=search(v->catalogTree,(BTKey*)&old,&exact,NULL,NULL);
    assert(root&&exact&&root->folderID==kHFSRootFolderID&&old.parentID==1);
    newkey.parentID=old.parentID;ASCIIToUnicode(argv[2],&newkey.nodeName);
    newkey.keyLength=6+2*newkey.nodeName.length;
    assert(removeFromBTree(v->catalogTree,(BTKey*)&old));
    assert(removeFromBTree(v->catalogTree,(BTKey*)&tk));
    flipCatalogFolder(root);
    assert(addToBTree(v->catalogTree,(BTKey*)&newkey,sizeof(*root),(unsigned char*)root));
    /* Threads are variable length; do not reuse the old allocation. */
    HFSPlusCatalogThread thread={0};thread.recordType=kHFSPlusFolderThreadRecord;
    thread.parentID=1;thread.nodeName=newkey.nodeName;
    unsigned length=10+2*thread.nodeName.length;
    flipCatalogThread(&thread,1);
    assert(addToBTree(v->catalogTree,(BTKey*)&tk,length,(unsigned char*)&thread));
    free(root);free(t);
    compression_probe(v,"/private/var/tmp/nexus7-inline-zlib",1024,0);
    compression_probe(v,"/private/var/tmp/nexus7-inline-raw",64,1);
    compression_probe(v,"/private/var/tmp/nexus7-resource-zlib",147456,0);
    closeVolume(v);CLOSE(io);
    printf("HFS volume label: %s\n",argv[2]);return 0;
}
