#ifndef USERPROG_SYSCALL_H
#define USERPROG_SYSCALL_H

#include "threads/synch.h"
#include "threads/interrupt.h"

void syscall_init(void);
bool check_and_grow(void *addr, void *esp, struct intr_frame *f);
struct file_descriptor* create_fd(int fd, bool is_dir, void* file_or_dir);
void bad_exit(struct intr_frame *f);

extern struct lock lock_file;

#endif /* userprog/syscall.h */
