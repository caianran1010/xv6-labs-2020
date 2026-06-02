// Buffer cache.
//
// The buffer cache is a linked list of buf structures holding
// cached copies of disk block contents.  Caching disk blocks
// in memory reduces the number of disk reads and also provides
// a synchronization point for disk blocks used by multiple processes.
//
// Interface:
// * To get a buffer for a particular disk block, call bread.
// * After changing buffer data, call bwrite to write it to disk.
// * When done with the buffer, call brelse.
// * Do not use the buffer after calling brelse.
// * Only one process at a time can use a buffer,
//     so do not keep them longer than necessary.


#include "types.h"
#include "param.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "riscv.h"
#include "defs.h"
#include "fs.h"
#include "buf.h"
#define NBUCKET 13

struct {
  struct spinlock lock;
  struct buf buf[NBUF];

  struct {
    struct spinlock lock;
    struct buf head;
  } bucket[NBUCKET];
} bcache;

static int
hash(uint dev, uint blockno)
{
  return blockno % NBUCKET;
}

void
binit(void)
{
  struct buf *b;

  initlock(&bcache.lock, "bcache");

  for(int i = 0; i < NBUCKET; i++){
    char name[32];
    snprintf(name, sizeof(name), "bcache.bucket%d", i);
    initlock(&bcache.bucket[i].lock, name);
    bcache.bucket[i].head.prev = &bcache.bucket[i].head;
    bcache.bucket[i].head.next = &bcache.bucket[i].head;
  }

  for(b = bcache.buf; b < bcache.buf+NBUF; b++){
    initsleeplock(&b->lock, "buffer");

    int i = hash(0, b - bcache.buf);
    b->next = bcache.bucket[i].head.next;
    b->prev = &bcache.bucket[i].head;
    bcache.bucket[i].head.next->prev = b;
    bcache.bucket[i].head.next = b;
  }
}

// Look through buffer cache for block on device dev.
// If not found, allocate a buffer.
// In either case, return locked buffer.
static struct buf*
bget(uint dev, uint blockno)
{
  struct buf *b;
  int i = hash(dev, blockno);

  acquire(&bcache.bucket[i].lock);

  for(b = bcache.bucket[i].head.next; b != &bcache.bucket[i].head; b = b->next){
    if(b->dev == dev && b->blockno == blockno){
      b->refcnt++;
      release(&bcache.bucket[i].lock);
      acquiresleep(&b->lock);
      return b;
    }
  }

  for(b = bcache.bucket[i].head.prev; b != &bcache.bucket[i].head; b = b->prev){
    if(b->refcnt == 0) {
      b->dev = dev;
      b->blockno = blockno;
      b->valid = 0;
      b->refcnt = 1;
      release(&bcache.bucket[i].lock);
      acquiresleep(&b->lock);
      return b;
    }
  }

  release(&bcache.bucket[i].lock);

  for(int j = 0; j < NBUCKET; j++){
    if(j == i)
      continue;

    acquire(&bcache.bucket[j].lock);

    for(b = bcache.bucket[j].head.prev; b != &bcache.bucket[j].head; b = b->prev){
      if(b->refcnt == 0){
        b->next->prev = b->prev;
        b->prev->next = b->next;

        release(&bcache.bucket[j].lock);

        acquire(&bcache.bucket[i].lock);

        b->next = bcache.bucket[i].head.next;
        b->prev = &bcache.bucket[i].head;
        bcache.bucket[i].head.next->prev = b;
        bcache.bucket[i].head.next = b;

        b->dev = dev;
        b->blockno = blockno;
        b->valid = 0;
        b->refcnt = 1;

        release(&bcache.bucket[i].lock);
        acquiresleep(&b->lock);
        return b;
      }
    }

    release(&bcache.bucket[j].lock);
  }

  panic("bget: no buffers");
}

// Return a locked buf with the contents of the indicated block.
struct buf*
bread(uint dev, uint blockno)
{
  struct buf *b;

  b = bget(dev, blockno);
  if(!b->valid) {
    virtio_disk_rw(b, 0);
    b->valid = 1;
  }
  return b;
}

// Write b's contents to disk.  Must be locked.
void
bwrite(struct buf *b)
{
  if(!holdingsleep(&b->lock))
    panic("bwrite");
  virtio_disk_rw(b, 1);
}

// Release a locked buffer.
// Move to the head of the most-recently-used list.
void
brelse(struct buf *b)
{
  if(!holdingsleep(&b->lock))
    panic("brelse");

  releasesleep(&b->lock);

  int i = hash(b->dev, b->blockno);

  acquire(&bcache.bucket[i].lock);
  b->refcnt--;
  if (b->refcnt == 0) {
    b->next->prev = b->prev;
    b->prev->next = b->next;
    b->next = bcache.bucket[i].head.next;
    b->prev = &bcache.bucket[i].head;
    bcache.bucket[i].head.next->prev = b;
    bcache.bucket[i].head.next = b;
  }
  release(&bcache.bucket[i].lock);
}

void
bpin(struct buf *b) {
  int i = hash(b->dev, b->blockno);
  acquire(&bcache.bucket[i].lock);
  b->refcnt++;
  release(&bcache.bucket[i].lock);
}

void
bunpin(struct buf *b) {
  int i = hash(b->dev, b->blockno);
  acquire(&bcache.bucket[i].lock);
  b->refcnt--;
  release(&bcache.bucket[i].lock);
}


