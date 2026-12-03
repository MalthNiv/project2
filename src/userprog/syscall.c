#include "userprog/syscall.h"

#include <stdio.h>
#include <syscall-nr.h>
#include <string.h>
#include <bitmap.h>

#include "lib/debug.h"

#include "devices/input.h"
#include "devices/shutdown.h"
#include "threads/interrupt.h"
#include "threads/thread.h"
#include "threads/vaddr.h"
#include "threads/malloc.h"
#include "userprog/pagedir.h"
#include "userprog/process.h"
#include "filesys/directory.h"
#include "filesys/file.h"
#include "filesys/inode.h"
#include "filesys/filesys.h"

// #include "vm/frame.h"
// #include "vm/page.h"
// #include "vm/swap.h"

struct lock lock_file;

static void syscall_handler(struct intr_frame *);
void check_addr(void *start, void *end, int fd, struct intr_frame *f, bool is_fd);
bool fd_dir(int fd);
void handle_halt(void);
void handle_exit(struct intr_frame *f);
void handle_exec(struct intr_frame *f);
void handle_wait(struct intr_frame *f);
void handle_create(struct intr_frame *f);
void handle_remove(struct intr_frame *f);
void handle_open(struct intr_frame *f);
void handle_filesize(struct intr_frame *f);
void handle_read(struct intr_frame *f);
void handle_write(struct intr_frame *f);
void handle_seek(struct intr_frame *f);
void handle_tell(struct intr_frame *f);
void handle_close(struct intr_frame *f);
void handle_chdir(struct intr_frame *f);
void handle_mkdir(struct intr_frame *f);
void handle_readdir(struct intr_frame *f);
void handle_isdir(struct intr_frame *f);
void handle_inumber(struct intr_frame *f);

void syscall_init(void)
{
  lock_init(&lock_file);
  intr_register_int(0x30, 3, INTR_ON, syscall_handler, "syscall");
}

static void syscall_handler(struct intr_frame *f UNUSED)
{
  // thread_current()->saved_esp = f->esp;
  check_addr(f->esp, (char *)f->esp + 3, 0, f, false);

  int sys_num = *((int *)f->esp);

  switch (sys_num)
  {
  case SYS_HALT:
    handle_halt();
    break;
  case SYS_EXIT:
    handle_exit(f);
    break;
  case SYS_EXEC:
    handle_exec(f);
    break;
  case SYS_WAIT:
    handle_wait(f);
    break;
  case SYS_CREATE:
    handle_create(f);
    break;
  case SYS_REMOVE:
    handle_remove(f);
    break;
  case SYS_OPEN:
    handle_open(f);
    break;
  case SYS_FILESIZE:
    handle_filesize(f);
    break;
  case SYS_READ:
    handle_read(f);
    break;
  case SYS_WRITE:
    handle_write(f);
    break;
  case SYS_SEEK:
    handle_seek(f);
    break;
  case SYS_TELL:
    handle_tell(f);
    break;
  case SYS_CLOSE:
    handle_close(f);
    break;
  case SYS_CHDIR:
    handle_chdir(f);
    break;
  case SYS_MKDIR:
    handle_mkdir(f);
    break;
  case SYS_READDIR:
    handle_readdir(f);
    break;
  case SYS_ISDIR:
    handle_isdir(f);
    break;
  case SYS_INUMBER:
    handle_inumber(f);
    break;
  default:
    bad_exit(f);
  }
}

void check_addr(void *start, void *end, int fd, struct intr_frame *f, bool is_fd)
{
  if (is_fd) // Check if it's a valid fd
  {
    if (fd < 2 || fd >= 130 || thread_current()->fd_table[fd - 2] == NULL)
    {
      bad_exit(f);
    }
  }
  else // Check a pointer
  {
    if (!start || !end || !is_user_vaddr(start) || !is_user_vaddr(end) ||
        start > end)
    {
      bad_exit(f);
    }

    // Checking if each page has an spte
    void *start_page = pg_round_down(start);
    void *end_page = pg_round_down(end);

    while (start_page <= end_page)
    {
      if (!is_user_vaddr(start_page) || pagedir_get_page(thread_current()->pagedir, start_page) == NULL)
      {
        bad_exit(f);
      }
      start_page = (char *)start_page + PGSIZE;
    }
  }
}

bool fd_dir(int fd)
{
  return thread_current()->fd_table[fd - 2]->is_dir;
}

struct file_descriptor *create_fd(int fd, bool is_dir, void *file_or_dir)
{
  struct file_descriptor *file_desc = malloc(sizeof(struct file_descriptor));

  if (!file_desc)
  {
    return NULL;
  }

  file_desc->fd = fd;
  file_desc->is_dir = is_dir;

  if (is_dir)
  {
    file_desc->file = NULL;
    file_desc->dir = file_or_dir;
  }
  else
  {
    file_desc->file = file_or_dir;
    file_desc->dir = NULL;
  }

  return file_desc;
}

// /* Stack growth */
// bool check_and_grow(void *addr, void *esp, struct intr_frame *f)
// {

//   if (!is_user_vaddr(addr))
//   {
//     return false;
//   }
//   // Make sure stack is <= 8 MB
//   void *max_size = (void *)((char *)PHYS_BASE - (2048 * PGSIZE));

//   if (addr < max_size)
//   {
//     return false;
//   }

//   // Uses 32-byte check because of the PUSHA instruction mentioned in project details
//   void *border = (void *)((char *)esp - 32);
//   if (addr < border)
//   {
//     return false;
//   }

//   struct spt_entry *spte = spte_init(pg_round_down(addr), true, 0, 0, 0, NULL);
//   if (!spte)
//   {
//     return false;
//   }

//   spte->file_backed = false;
//   spte->swapped = false;
//   spte->all_zero = true;
//   hash_insert(&thread_current()->spt, &spte->hash_elem);

//   struct ft_entry *frame = frame_alloc(thread_current(), spte, true);
//   if (!frame)
//   {
//     bad_exit(f);
//   }
//   memset(frame->kvaddr, 0, PGSIZE);

//   bool set = pagedir_set_page(thread_current()->pagedir, spte->uaddr, frame->kvaddr,
//                               spte->writable);

//   if (!set)
//   {
//     free_frame(spte);
//     bad_exit(f);
//   }

//   spte->is_loaded = true;
//   lock_acquire(&frame_lock);
//   frame->locked = false;
//   lock_release(&frame_lock);
//   return true;
// }

/* Exit with -1 whenever necessary */
void bad_exit(struct intr_frame *f)
{
  f->eax = -1;

  if (thread_current()->my_status != NULL)
  {
    thread_current()->my_status->exit_status = -1;
  }

  printf("%s: exit(%d)\n", thread_current()->name, -1);
  thread_exit();
}

void handle_halt(void) { shutdown_power_off(); }

void handle_exit(struct intr_frame *f)
{
  // Get exit status
  char *esp = (char *)f->esp + 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  int status = *((int *)esp);

  // Status for zombies
  struct thread *cur = thread_current();
  if (cur->my_status != NULL)
  {
    cur->my_status->exit_status = status;
  }

  printf("%s: exit(%d)\n", cur->name, status);
  thread_exit();
}

void handle_exec(struct intr_frame *f)
{
  // Get command line
  char *esp = (char *)f->esp + 4;

  check_addr(esp, (char *)esp + 3, 0, f, false);
  char *cmd_line = *((char **)esp);

  char *end = cmd_line;

  while (true)
  {
    check_addr(end, end, 0, f, false);

    if (*end == '\0')
    {
      break;
    }
    end++;
  }

  f->eax = process_execute(cmd_line);
}

void handle_wait(struct intr_frame *f)
{
  // Get pid
  char *esp = (char *)f->esp + 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  tid_t pid = *((tid_t *)esp);

  f->eax = process_wait(pid);
}

void handle_create(struct intr_frame *f)
{
  // Get file name
  char *esp = (char *)f->esp + 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  char *filename = *((char **)esp);

  char *end = filename;
  while (true)
  {
    check_addr(end, end, 0, f, false);

    if (*end == '\0')
    {
      break;
    }
    end++;
  }

  // Get size
  esp += 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  unsigned size = *((unsigned *)esp);

  if (size > INT32_MAX)
  {
    bad_exit(f);
  }

  // Synchronized file create
  lock_acquire(&lock_file);
  f->eax = filesys_create(filename, size);
  lock_release(&lock_file);
}

void handle_remove(struct intr_frame *f)
{
  char *esp = (char *)f->esp + 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  char *filename = *((char **)esp);

  char *end = filename;
  while (true)
  {
    check_addr(end, end, 0, f, false);

    if (*end == '\0')
    {
      break;
    }
    end++;
  }

  lock_acquire(&lock_file);
  f->eax = filesys_remove(filename);
  lock_release(&lock_file);
}

void handle_open(struct intr_frame *f)
{
  // Get file/directory name
  char *esp = (char *)f->esp + 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  char *filename = *((char **)esp);

  char *end = filename;
  while (true)
  {
    check_addr(end, end, 0, f, false);

    if (*end == '\0')
    {
      break;
    }
    end++;
  }

  // Determine if it's a file or directory
  struct file *file = NULL;
  struct dir *dir = NULL;
  bool is_dir = false;

  lock_acquire(&lock_file);
  struct inode *inode = get_final_file(filename);

  if (inode == NULL)
  {
    f->eax = -1;
    lock_release(&lock_file);
    return;
  }

  if (inode_is_dir(inode))
  {
    dir = dir_open(inode);

    is_dir = true;

    if (!dir)
    {
      f->eax = -1;
      lock_release(&lock_file);
      return;
    }
  }
  else
  {
    file = file_open(inode);

    is_dir = false;

    if (!file)
    {
      f->eax = -1;
      lock_release(&lock_file);
      return;
    }
  }
  lock_release(&lock_file);

  struct thread *cur = thread_current();
  int fd = bitmap_scan_and_flip(cur->fd_slots, 0, 1, false);

  if (fd == (int)BITMAP_ERROR)
  {
    if (is_dir)
    {
      lock_acquire(&lock_file);
      dir_close(dir);
      lock_release(&lock_file);
    }
    else
    {
      lock_acquire(&lock_file);
      file_close(file);
      lock_release(&lock_file);
    }

    f->eax = -1;
    return;
  }

  // Allocating the file a file descriptor
  struct file_descriptor *file_desc;
  if (is_dir)
  {
    file_desc = create_fd(fd, is_dir, dir);
  }
  else
  {
    file_desc = create_fd(fd, is_dir, file);
  }

  if (!file_desc)
  {
    bitmap_reset(thread_current()->fd_slots, fd);

    if (is_dir)
    {
      dir_close(dir);
    }
    else
    {
      lock_acquire(&lock_file);
      file_close(file);
      lock_release(&lock_file);
    }

    f->eax = -1;
    return;
  }

  cur->fd_table[fd] = file_desc;
  f->eax = fd + 2;
}

void handle_filesize(struct intr_frame *f)
{
  // Get file descriptor
  char *esp = (char *)f->esp + 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  int fd = *((int *)esp);
  check_addr(NULL, NULL, fd, f, true);

  if (fd_dir(fd))
  {
    f->eax = -1;
    return;
  }

  // Synchronized file access
  lock_acquire(&lock_file);
  f->eax = file_length(thread_current()->fd_table[fd - 2]->file);
  lock_release(&lock_file);
}

void handle_read(struct intr_frame *f)
{
  // Get file descriptor
  char *esp = (char *)f->esp + 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  int fd = *((int *)esp);

  // Get buffer
  esp += 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  uint8_t *buffer = *((uint8_t **)esp);

  // Get size
  esp += 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  unsigned size = *((unsigned *)esp);

  // Check size bytes of buffer
  if (size > 0)
  {
    check_addr(buffer, (char *)buffer + size - 1, 0, f, false);
  }

  // Handle reading from input
  if (fd == 0)
  {
    for (unsigned i = 0; i < size; i++)
    {
      buffer[i] = input_getc();
    }
    f->eax = size;
    return;
  }
  check_addr(NULL, NULL, fd, f, true); // delayed checked because we needed fd == 0

  if (fd_dir(fd))
  {
    f->eax = -1;
    return;
  }

  // if (!pin_buffer_pages(buffer, size, true))
  // {
  //   bad_exit(f);
  // }

  // Synchronized file access
  lock_acquire(&lock_file);
  f->eax = file_read(thread_current()->fd_table[fd - 2]->file, buffer, size);
  lock_release(&lock_file);

  // if (!unpin_buffer_pages(buffer, size))
  // {
  //   bad_exit(f);
  // }
}

void handle_write(struct intr_frame *f)
{
  // Get file descriptor
  char *esp = (char *)f->esp + 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  int fd = *((int *)esp);

  // Get buffer
  esp += 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  char *buffer = *((char **)esp);

  // Get size
  esp += 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  unsigned size = *((unsigned *)esp);

  // Check size bytes of buffer
  if (size > 0)
  {
    check_addr(buffer, (char *)buffer + size - 1, 0, f, false);
  }

  // Handle writing to console
  if (fd == 1)
  {
    unsigned original = size;
    while (size > 300) // split into chunks of 300 as per method details
    {
      putbuf(buffer, 300);
      size -= 300;
      buffer += 300;
    }
    putbuf(buffer, size);
    f->eax = original;
    return;
  }
  check_addr(NULL, NULL, fd, f, true); // delayed fd check

  if (fd_dir(fd))
  {
    f->eax = -1;
    return;
  }

  // if (!pin_buffer_pages(buffer, size, false))
  // {
  //   bad_exit(f);
  // }

  // Synchronized file access
  lock_acquire(&lock_file);
  f->eax = file_write(thread_current()->fd_table[fd - 2]->file, buffer, size);
  lock_release(&lock_file);

  // if (!unpin_buffer_pages(buffer, size))
  // {
  //   bad_exit(f);
  // }
}

void handle_seek(struct intr_frame *f)
{
  // Get file descriptor
  char *esp = (char *)f->esp + 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  int fd = *((int *)esp);
  check_addr(NULL, NULL, fd, f, true);

  // Get size
  esp += 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  unsigned pos = *((unsigned *)esp);

  if (fd_dir(fd))
  {
    return;
  }

  // Synchronized file access
  lock_acquire(&lock_file);
  file_seek(thread_current()->fd_table[fd - 2]->file, pos);
  lock_release(&lock_file);
}

void handle_tell(struct intr_frame *f)
{
  // Get file descriptor
  char *esp = (char *)f->esp + 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  int fd = *((int *)esp);
  check_addr(NULL, NULL, fd, f, true);

  if (fd_dir(fd))
  {
    f->eax = -1;
    return;
  }

  // Synchronized file access
  lock_acquire(&lock_file);
  off_t res = file_tell(thread_current()->fd_table[fd - 2]->file);
  lock_release(&lock_file);
  f->eax = res;
}

void handle_close(struct intr_frame *f)
{
  // Get file descriptor
  char *esp = (char *)f->esp + 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  int fd = *((int *)esp);
  check_addr(NULL, NULL, fd, f, true);

  // Synchronized file/directory access
  struct file_descriptor *file_desc = thread_current()->fd_table[fd - 2];

  if (fd_dir(fd))
  {
    lock_acquire(&lock_file);
    dir_close(file_desc->dir);
    lock_release(&lock_file);
  }
  else
  {
    lock_acquire(&lock_file);
    file_close(file_desc->file);
    lock_release(&lock_file);
  }

  free(file_desc);
  thread_current()->fd_table[fd - 2] = NULL;
  bitmap_reset(thread_current()->fd_slots, fd - 2);
}

void handle_chdir(struct intr_frame *f)
{
  char *esp = (char *)f->esp + 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  char *directory = *((char **)esp);

  char *end = directory;
  while (true)
  {
    check_addr(end, end, 0, f, false);

    if (*end == '\0')
    {
      break;
    }
    end++;
  }

  // Synchronized file access
  lock_acquire(&lock_file);
  f->eax = filesys_chdir(directory);
  lock_release(&lock_file);
}

void handle_mkdir(struct intr_frame *f)
{
  char *esp = (char *)f->esp + 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  char *directory = *((char **)esp);

  char *end = directory;
  while (true)
  {
    check_addr(end, end, 0, f, false);

    if (*end == '\0')
    {
      break;
    }
    end++;
  }

  // Synchronized file access
  lock_acquire(&lock_file);
  f->eax = filesys_mkdir(directory);
  lock_release(&lock_file);
}

void handle_isdir(struct intr_frame *f)
{
  char *esp = (char *)f->esp + 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  int fd = *(int *)(esp);
  check_addr(NULL, NULL, fd, f, true);

  f->eax = fd_dir(fd);
}

void handle_readdir(struct intr_frame *f)
{
  // Get the file descriptor
  char *esp = (char *)f->esp + 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  int fd = *((int *)esp);
  check_addr(NULL, NULL, fd, f, true);

  // Verify output buffer
  esp += 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  char *name = *((char **)esp);
  check_addr(name, name + NAME_MAX, 0, f, false);

  // Verify it's a directory
  if (!fd_dir(fd))
  {
    f->eax = false;
    return;
  }

  lock_acquire(&lock_file);
  f->eax = dir_readdir(thread_current()->fd_table[fd - 2]->dir, name);
  lock_release(&lock_file);
}

void handle_inumber(struct intr_frame *f)
{
  char *esp = (char *)f->esp + 4;
  check_addr(esp, (char *)esp + 3, 0, f, false);
  int fd = *((int *)esp);
  check_addr(NULL, NULL, fd, f, true);

  struct file_descriptor *file_desc = thread_current()->fd_table[fd - 2];

  lock_acquire(&lock_file);

  if (file_desc->is_dir)
  {
    f->eax = inode_get_inumber(dir_get_inode(file_desc->dir));
  }
  else
  {
    f->eax = inode_get_inumber(file_get_inode(file_desc->file));
  }

  lock_release(&lock_file);
}