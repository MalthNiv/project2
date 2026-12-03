#ifndef USERPROG_SYSCALL_H
#define USERPROG_SYSCALL_H

#include "threads/synch.h"
#include "threads/interrupt.h"

extern struct lock lock_file;

void syscall_init(void);
struct file_descriptor *create_fd(int fd, bool is_dir, void *file_or_dir);
void bad_exit(struct intr_frame *f);

#endif /* userprog/syscall.h */