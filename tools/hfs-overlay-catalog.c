/* Reconcile offline overlay file IDs after an unclean kernel shutdown.
 * Only empty, supplied overlay paths may be reassigned. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <hfs/hfsplus.h>
#include <hfs/hfslib.h>
#include <dmg/dmgfile.h>
#include "abstractfile.h"
char endianness;
static uint32_t scan(Volume*v,uint32_t children_of,unsigned*children){
 BTree*t=v->catalogTree;uint32_t node=t->headerRec->firstLeafNode,max=0;unsigned visited=0;
 *children=0;
 while(node){assert(++visited<=t->headerRec->totalNodes);BTNodeDescriptor*d=readBTNodeDescriptor(node,t);assert(d&&d->kind==-1);
  for(unsigned j=0;j<d->numRecords;j++){
   off_t off=getRecordOffset(j,node,t);HFSPlusCatalogKey*k=(void*)READ_KEY(t,off,t->io);assert(k);
   HFSPlusCatalogRecord*r=(void*)READ_DATA(t,off+k->keyLength+2,t->io);assert(r);
   uint32_t id=r->recordType==1?((HFSPlusCatalogFolder*)r)->folderID:r->recordType==2?((HFSPlusCatalogFile*)r)->fileID:k->parentID;
   if(id>max)max=id;
   if(k->parentID==children_of&&k->nodeName.length)(*children)++;
   free(k);free(r);
  }node=d->fLink;free(d);
 }return max;
}
int main(int argc,char**argv){
 assert(argc>=2);unsigned short endian=1;endianness=*(char*)&endian;
 AbstractFile*f=createAbstractFileFromFile(fopen(argv[1],"r+b"));assert(f);io_func*io=openDmgFilePartition(f,-1);assert(io);Volume*v=openVolume(io);assert(v);
 unsigned children;uint32_t max=scan(v,0,&children);assert(max<0xffff0000U);
 if(v->volumeHeader->nextCatalogID<=max){printf("Advance next CNID %u -> %u\n",v->volumeHeader->nextCatalogID,max+1);v->volumeHeader->nextCatalogID=max+1;}
 for(int i=2;i<argc;i++){
  HFSPlusCatalogKey key={0};HFSPlusCatalogFile*file=(void*)getRecordFromPath3(argv[i],v,NULL,&key,1,0,kHFSRootFolderID);
  if(!file)continue;
  assert(file->recordType==kHFSPlusFileRecord);
  HFSPlusCatalogKey tk={0};tk.parentID=file->fileID;tk.keyLength=6;int exact;
  HFSPlusCatalogThread*thread=search(v->catalogTree,(BTKey*)&tk,&exact,NULL,NULL);assert(thread&&exact);
  if(thread->recordType==kHFSPlusFileThreadRecord&&thread->parentID==key.parentID&&thread->nodeName.length==key.nodeName.length&&!memcmp(thread->nodeName.unicode,key.nodeName.unicode,2*key.nodeName.length)){free(thread);free(file);continue;}
  assert(file->dataFork.logicalSize==0&&file->dataFork.totalBlocks==0&&file->resourceFork.logicalSize==0&&file->resourceFork.totalBlocks==0);
  /* The failed old xpwn update can leave a file record at the collided
   * deleted-directory key. Restore only an empty orphan in HFS private CNID18. */
  HFSPlusCatalogKey oldkey={0};oldkey.parentID=thread->parentID;oldkey.nodeName=thread->nodeName;oldkey.keyLength=6+2*oldkey.nodeName.length;
  HFSPlusCatalogRecord*old=search(v->catalogTree,(BTKey*)&oldkey,&exact,NULL,NULL);assert(old&&exact);
  if(thread->recordType==kHFSPlusFolderThreadRecord&&old->recordType==kHFSPlusFileRecord){
   HFSPlusCatalogFile*bad=(void*)old;assert(oldkey.parentID==18&&bad->fileID==file->fileID&&!bad->dataFork.logicalSize&&!bad->dataFork.totalBlocks&&!bad->resourceFork.logicalSize&&!bad->resourceFork.totalBlocks);
   scan(v,file->fileID,&children);assert(!children);
   HFSPlusCatalogFolder folder={0};folder.recordType=kHFSPlusFolderRecord;folder.folderID=file->fileID;folder.createDate=bad->createDate;folder.contentModDate=bad->contentModDate;folder.attributeModDate=bad->attributeModDate;folder.permissions=bad->permissions;folder.permissions.fileMode=040700;
   assert(removeFromBTree(v->catalogTree,(BTKey*)&oldkey));flipCatalogFolder(&folder);assert(addToBTree(v->catalogTree,(BTKey*)&oldkey,sizeof(folder),(void*)&folder));
   printf("Restore empty private orphan folder CNID %u\n",file->fileID);
  }
  free(old);
  uint32_t previous=file->fileID;file->fileID=v->volumeHeader->nextCatalogID++;
  assert(removeFromBTree(v->catalogTree,(BTKey*)&key));HFSPlusCatalogFile disk=*file;flipCatalogFile(&disk);assert(addToBTree(v->catalogTree,(BTKey*)&key,sizeof(disk),(void*)&disk));
  HFSPlusCatalogThread fresh={0};fresh.recordType=kHFSPlusFileThreadRecord;fresh.parentID=key.parentID;fresh.nodeName=key.nodeName;unsigned length=10+2*fresh.nodeName.length;flipCatalogThread(&fresh,1);
  tk.parentID=file->fileID;assert(addToBTree(v->catalogTree,(BTKey*)&tk,length,(void*)&fresh));
  printf("Reassign empty overlay %s CNID %u -> %u\n",argv[i],previous,file->fileID);free(thread);free(file);
 }
 assert(updateVolume(v));closeVolume(v);CLOSE(io);return 0;
}
