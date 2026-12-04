#include "filesys/inode.h"

#include <debug.h>
#include <list.h>
#include <round.h>
#include <string.h>

#include "filesys/filesys.h"
#include "filesys/free-map.h"
#include "threads/malloc.h"
#include "threads/synch.h"

/* Identifies an inode. */
#define INODE_MAGIC 0x494e4f44
struct lock inode_list_lock;

/* On-disk inode.
   Must be exactly BLOCK_SECTOR_SIZE bytes long. */
struct inode_disk
{
  off_t length;   /* File size in bytes. */
  unsigned magic; /* Magic number. */

  block_sector_t direct[5];
  block_sector_t indirect;
  block_sector_t doubly_indirect;
  bool is_dir;

  uint32_t unused[118]; /* Not used. */
};

/* Returns the number of sectors to allocate for an inode SIZE
   bytes long. */
static inline size_t bytes_to_sectors(off_t size)
{
  return DIV_ROUND_UP(size, BLOCK_SECTOR_SIZE);
}

/* In-memory inode. */
struct inode
{
  struct list_elem elem;  /* Element in inode list. */
  block_sector_t sector;  /* Sector number of disk location. */
  int open_cnt;           /* Number of openers. */
  bool removed;           /* True if deleted, false otherwise. */
  int deny_write_cnt;     /* 0: writes ok, >0: deny writes. */
  struct inode_disk data; /* Inode content. */

  /* Inode-level synchronization */
  struct lock inode_lock;
  struct lock eof_lock;
  struct lock dir_lock;
};

bool alloc_sector_zeroed(block_sector_t *indexed_slot);
static void free_blocks(struct inode_disk *inode);
static block_sector_t get_sector(struct inode_disk *inode, size_t index, bool created);
bool alloc_block(struct inode_disk *inode, int idx);

bool alloc_sector_zeroed(block_sector_t *indexed_slot)
{
  static char zeroed[512];
  if (*indexed_slot != 0)
  {
    return true;
  }
  if (!free_map_allocate(1, indexed_slot))
  {
    return false;
  }
  block_write(fs_device, *indexed_slot, zeroed);
  return true;
}

static block_sector_t get_sector(struct inode_disk *inode, size_t index, bool created)
{
  block_sector_t pointers[128];
  block_sector_t *start_address;
  size_t levels[2];
  int level;

  if (index < 5)
  {
    start_address = &inode->direct[index];
    level = 0;
  }
  else if (index < 5 + 128)
  {
    start_address = &inode->indirect;
    levels[0] = index - 5;
    level = 1;
  }
  else if (index < 5 + 128 + 16384)
  {
    index -= 5 + 128;
    start_address = &inode->doubly_indirect;
    levels[0] = index / 128;
    levels[1] = index % 128;
    level = 2;
  }
  else
  {
    return 0;
  }

  if (*start_address == 0)
  {
    if (!created || !alloc_sector_zeroed(start_address))
    {
      return 0;
    }
  }

  block_sector_t sector = *start_address;
  for (int i = 0; i < level; i++)
  {
    block_read(fs_device, sector, pointers);
    if (pointers[levels[i]] == 0)
    {
      if (!created || !alloc_sector_zeroed(&pointers[levels[i]]))
      {
        return 0;
      }

      block_write(fs_device, sector, pointers);
    }
    sector = pointers[levels[i]];
  }
  return sector;
}

bool alloc_block(struct inode_disk *inode, int idx)
{
  block_sector_t ans = get_sector(inode, idx, true);
  return ans != 0;
}

/* Returns the block device sector that contains byte offset POS
   within INODE.
   Returns 0 if INODE does not contain data for a byte at offset
   POS. */
static block_sector_t byte_to_sector(struct inode *inode, off_t pos)
{
  ASSERT(inode != NULL);

  if (pos < 0 || pos >= inode->data.length)
  {
    return 0;
  }

  lock_acquire(&inode->inode_lock);
  block_sector_t sector = get_sector(&inode->data, pos / BLOCK_SECTOR_SIZE, false);
  lock_release(&inode->inode_lock);
  return sector;
}

/* List of open inodes, so that opening a single inode twice
   returns the same `struct inode'. */
static struct list open_inodes;

/* Initializes the inode module. */
void inode_init(void)
{
  list_init(&open_inodes);
  lock_init(&inode_list_lock);
}

/* Initializes an inode with LENGTH bytes of data and
   writes the new inode to sector SECTOR on the file system
   device.
   Returns true if successful.
   Returns false if memory or disk allocation fails. */
bool inode_create(block_sector_t sector, off_t length, bool is_dir)
{
  struct inode_disk *disk_inode = NULL;
  bool success = false;
  bool alloc_fail = false;

  ASSERT(length >= 0);

  /* If this assertion fails, the inode structure is not exactly
     one sector in size, and you should fix that. */
  ASSERT(sizeof *disk_inode == BLOCK_SECTOR_SIZE);

  disk_inode = calloc(1, sizeof *disk_inode);
  if (disk_inode != NULL)
  {
    size_t sectors = bytes_to_sectors(length);
    disk_inode->length = length;
    disk_inode->magic = INODE_MAGIC;
    disk_inode->is_dir = is_dir;

    size_t i;

    for (i = 0; i < sectors; i++)
    {
      if (!alloc_block(disk_inode, i))
      {
        alloc_fail = true;
        break;
      }
    }

    if (!alloc_fail)
    {
      block_write(fs_device, sector, disk_inode);
      success = true;
    }
    else
    {
      free_blocks(disk_inode);
    }
    free(disk_inode);
  }
  return success;
}

/* Reads an inode from SECTOR
   and returns a `struct inode' that contains it.
   Returns a null pointer if memory allocation fails. */
struct inode *inode_open(block_sector_t sector)
{
  struct list_elem *e;
  struct inode *inode;

  /* Check whether this inode is already open. */
  lock_acquire(&inode_list_lock);

  for (e = list_begin(&open_inodes); e != list_end(&open_inodes);
       e = list_next(e))
  {
    inode = list_entry(e, struct inode, elem);
    if (inode->sector == sector)
    {
      inode->open_cnt++;
      lock_release(&inode_list_lock);
      return inode;
    }
  }

  /* Allocate memory. */
  inode = malloc(sizeof *inode);
  if (inode == NULL)
  {
    lock_release(&inode_list_lock);
    return NULL;
  }

  /* Initialize. */
  inode->sector = sector;
  inode->open_cnt = 1;
  inode->deny_write_cnt = 0;
  inode->removed = false;
  lock_init(&inode->inode_lock);
  lock_init(&inode->eof_lock);
  lock_init(&inode->dir_lock);

  block_read(fs_device, inode->sector, &inode->data);

  list_push_front(&open_inodes, &inode->elem);
  lock_release(&inode_list_lock);

  return inode;
}

/* Reopens and returns INODE. */
struct inode *inode_reopen(struct inode *inode)
{
  if (inode != NULL)
  {
    lock_acquire(&inode_list_lock);
    inode->open_cnt++;
    lock_release(&inode_list_lock);
  }
  return inode;
}

/* Returns INODE's inode number. */
block_sector_t inode_get_inumber(const struct inode *inode)
{
  return inode->sector;
}

static void free_blocks(struct inode_disk *inode)
{
  block_sector_t first[128];
  block_sector_t second[128];

  for (int i = 0; i < 5; i++)
  {
    if (inode->direct[i] != 0)
    {
      free_map_release(inode->direct[i], 1);
    }
  }
  if (inode->indirect != 0)
  {
    block_read(fs_device, inode->indirect, first);
    for (int i = 0; i < 128; i++)
    {
      if (first[i] != 0)
      {
        free_map_release(first[i], 1);
      }
    }
    free_map_release(inode->indirect, 1);
  }

  if (inode->doubly_indirect != 0)
  {
    block_read(fs_device, inode->doubly_indirect, first);
    for (int i = 0; i < 128; i++)
    {
      if (first[i] != 0)
      {
        block_read(fs_device, first[i], second);
        for (int j = 0; j < 128; j++)
        {
          if (second[j] != 0)
          {
            free_map_release(second[j], 1);
          }
        }
        free_map_release(first[i], 1);
      }
    }
    free_map_release(inode->doubly_indirect, 1);
  }
}

/* Closes INODE and writes it to disk. (Does it?  Check code.)
   If this was the last reference to INODE, frees its memory.
   If INODE was also a removed inode, frees its blocks. */
void inode_close(struct inode *inode)
{
  /* Ignore null pointer. */
  if (inode == NULL)
    return;

  lock_acquire(&inode_list_lock);
  /* Release resources if this was the last opener. */
  if (--inode->open_cnt == 0)
  {
    /* Remove from inode list and release lock. */
    list_remove(&inode->elem);
    bool removed = inode->removed;

    lock_release(&inode_list_lock);

    /* Deallocate blocks if removed. */
    if (removed)
    {
      free_blocks(&inode->data);
      free_map_release(inode->sector, 1);
    }

    free(inode);
  }
  else
  {
    lock_release(&inode_list_lock);
  }
}

/* Marks INODE to be deleted when it is closed by the last caller who
   has it open. */
void inode_remove(struct inode *inode)
{
  ASSERT(inode != NULL);

  lock_acquire(&inode_list_lock);
  inode->removed = true;
  lock_release(&inode_list_lock);
}

/* Reads SIZE bytes from INODE into BUFFER, starting at position OFFSET.
   Returns the number of bytes actually read, which may be less
   than SIZE if an error occurs or end of file is reached. */
off_t inode_read_at(struct inode *inode, void *buffer_, off_t size,
                    off_t offset)
{
  uint8_t *buffer = buffer_;
  off_t bytes_read = 0;
  uint8_t *bounce = NULL;

  // reading past EOF returns 0 bytes
  if (offset < 0 || offset >= inode_length(inode))
  {
    return 0;
  }

  while (size > 0)
  {
    /* Disk sector to read, deal with reading sparse files too. */
    lock_acquire(&inode->inode_lock);

    off_t inode_left = inode->data.length - offset;
    if (inode_left <= 0)
    {
      lock_release(&inode->inode_lock);
      break;
    }

    block_sector_t sector_idx = get_sector(&inode->data, offset / BLOCK_SECTOR_SIZE, false);
    lock_release(&inode->inode_lock);

    /* Bytes left in inode, bytes left in sector, lesser of the two. */
    int sector_ofs = offset % BLOCK_SECTOR_SIZE;
    int sector_left = BLOCK_SECTOR_SIZE - sector_ofs;
    int min_left = inode_left < sector_left ? inode_left : sector_left;

    /* Number of bytes to actually copy out of this sector. */
    int chunk_size = size < min_left ? size : min_left;
    if (chunk_size <= 0)
      break;

    if (sector_idx == 0)
    {
      memset(buffer + bytes_read, 0, chunk_size);
    }
    else if (sector_ofs == 0 && chunk_size == BLOCK_SECTOR_SIZE)
    {
      /* Read full sector directly into caller's buffer. */
      block_read(fs_device, sector_idx, buffer + bytes_read);
    }
    else
    {
      /* Read sector into bounce buffer, then partially copy
         into caller's buffer. */
      if (bounce == NULL)
      {
        bounce = malloc(BLOCK_SECTOR_SIZE);
        if (bounce == NULL)
          break;
      }
      block_read(fs_device, sector_idx, bounce);
      memcpy(buffer + bytes_read, bounce + sector_ofs, chunk_size);
    }

    /* Advance. */
    size -= chunk_size;
    offset += chunk_size;
    bytes_read += chunk_size;
  }
  free(bounce);

  return bytes_read;
}

/* Writes SIZE bytes from BUFFER into INODE, starting at OFFSET.
   Returns the number of bytes actually written, which may be
   less than SIZE if end of file is reached or an error occurs. */
off_t inode_write_at(struct inode *inode, const void *buffer_, off_t size, off_t offset)
{
  const uint8_t *buffer = buffer_;
  off_t bytes_written = 0;
  uint8_t *bounce = NULL;
  bool changed = false;
  off_t old_len = inode_length(inode);

  lock_acquire(&inode->inode_lock);
  if (inode->deny_write_cnt || offset < 0 || size <= 0)
  {
    lock_release(&inode->inode_lock);
    return 0;
  }
  lock_release(&inode->inode_lock);

  bool at_eof = offset + size > inode_length(inode);
  if (at_eof)
  {
    lock_acquire(&inode->eof_lock);

    if (offset + size <= inode_length(inode))
    {
      lock_release(&inode->eof_lock);
      at_eof = false;
    }
  }

  while (size > 0)
  {
    /* Sector to write, starting byte offset within sector. */
    lock_acquire(&inode->inode_lock);
    block_sector_t sector_idx = get_sector(&inode->data, offset / BLOCK_SECTOR_SIZE, false);
    lock_release(&inode->inode_lock);

    if (sector_idx == 0)
    {
      changed = true;

      lock_acquire(&inode->inode_lock);
      sector_idx = get_sector(&inode->data, offset / BLOCK_SECTOR_SIZE, true);
      lock_release(&inode->inode_lock);

      if (sector_idx == 0)
      {
        break;
      }
    }

    int sector_ofs = offset % BLOCK_SECTOR_SIZE;

    /* Bytes left in inode, bytes left in sector, lesser of the two. */
    int sector_left = BLOCK_SECTOR_SIZE - sector_ofs;
    int min_left = size < sector_left ? size : sector_left;

    /* Number of bytes to actually write into this sector. */
    int chunk_size = size < min_left ? size : min_left;
    if (chunk_size <= 0)
    {
      break;
    }

    if (sector_ofs == 0 && chunk_size == BLOCK_SECTOR_SIZE)
    {
      /* Write full sector directly to disk. */
      block_write(fs_device, sector_idx, buffer + bytes_written);
    }
    else
    {
      /* We need a bounce buffer. */
      if (bounce == NULL)
      {
        bounce = malloc(BLOCK_SECTOR_SIZE);
        if (bounce == NULL)
        {
          break;
        }
      }

      /* If the sector contains data before or after the chunk
         we're writing, then we need to read in the sector
         first.  Otherwise we start with a sector of all zeros. */
      if (sector_ofs > 0 || chunk_size < sector_left)
        block_read(fs_device, sector_idx, bounce);
      else
        memset(bounce, 0, BLOCK_SECTOR_SIZE);

      memcpy(bounce + sector_ofs, buffer + bytes_written, chunk_size);
      block_write(fs_device, sector_idx, bounce);
    }

    /* Advance. */
    size -= chunk_size;
    offset += chunk_size;
    bytes_written += chunk_size;

    /* Update inode length */
    if (offset > inode_length(inode))
    {
      lock_acquire(&inode->inode_lock);
      inode->data.length = offset;
      lock_release(&inode->inode_lock);
    }
  }

  // File persistence
  if (changed || inode_length(inode) != old_len)
  {
    block_write(fs_device, inode->sector, &inode->data);
  }

  if (at_eof)
  {
    lock_release(&inode->eof_lock);
  }

  free(bounce);
  return bytes_written;
}

/* Disables writes to INODE.
   May be called at most once per inode opener. */
void inode_deny_write(struct inode *inode)
{
  lock_acquire(&inode->inode_lock);
  inode->deny_write_cnt++;
  lock_release(&inode->inode_lock);

  ASSERT(inode->deny_write_cnt <= inode->open_cnt);
}

/* Re-enables writes to INODE.
   Must be called once by each inode opener who has called
   inode_deny_write() on the inode, before closing the inode. */
void inode_allow_write(struct inode *inode)
{
  ASSERT(inode->deny_write_cnt > 0);
  ASSERT(inode->deny_write_cnt <= inode->open_cnt);

  lock_acquire(&inode->inode_lock);
  inode->deny_write_cnt--;
  lock_release(&inode->inode_lock);
}

/* Returns the length, in bytes, of INODE's data. */
off_t inode_length(struct inode *inode)
{
  lock_acquire(&inode->inode_lock);
  off_t len = inode->data.length;
  lock_release(&inode->inode_lock);
  return len;
}

int get_open_cnt(struct inode *inode)
{
  lock_acquire(&inode_list_lock);
  off_t cnt = inode->open_cnt;
  lock_release(&inode_list_lock);
  return cnt;
}

bool inode_is_dir(struct inode *inode)
{
  return inode->data.is_dir;
}