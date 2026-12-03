#include "filesys/filesys.h"

#include <debug.h>
#include <stdio.h>
#include <string.h>

#include "filesys/directory.h"
#include "filesys/file.h"
#include "filesys/free-map.h"
#include "filesys/inode.h"
#include "threads/malloc.h"
#include "threads/thread.h"

/* Partition that contains the file system. */
struct block *fs_device;

static void do_format(void);

/* Initializes the file system module.
   If FORMAT is true, reformats the file system. */
void filesys_init(bool format)
{
  fs_device = block_get_role(BLOCK_FILESYS);
  if (fs_device == NULL)
    PANIC("No file system device found, can't initialize file system.");

  inode_init();
  dir_init();
  free_map_init();
  

  if (format)
    do_format();

  free_map_open();
}

/* Shuts down the file system module, writing any unwritten data
   to disk. */
void filesys_done(void) { free_map_close(); }

/* Creates a file named NAME with the given INITIAL_SIZE.
   Returns true if successful, false otherwise.
   Fails if a file named NAME already exists,
   or if internal memory allocation fails. */
bool filesys_create(const char *name, off_t initial_size)
{
  if (!name || strlen(name) == 0 || initial_size < 0 ||
      name[strlen(name) - 1] == '/')
  {
    return false;
  }

  char filename[NAME_MAX + 1];
  struct dir *dir = get_parent_dir(name, filename);

  if (!dir)
  {
    return false;
  }

  // User shouldn't be able to create . and ..
  if (strlen(filename) == 0 || strcmp(filename, ".") == 0 ||
      strcmp(filename, "..") == 0)
  {
    dir_close(dir);
    return false;
  }

  // check if the filename already exists.
  struct inode *exists = NULL;
  if (dir_lookup(dir, filename, &exists))
  {
    inode_close(exists);
    dir_close(dir);
    return false;
  }

  block_sector_t inode_sector = 0;

  // Allocate an inode for the file
  if (!free_map_allocate(1, &inode_sector))
  {
    dir_close(dir);
    return false;
  }

  if (!inode_create(inode_sector, initial_size, false))
  {
    free_map_release(inode_sector, 1);
    dir_close(dir);
    return false;
  }

  // Add file to the directory
  bool success = dir_add(dir, filename, inode_sector);

  if (!success)
  {
    struct inode *inode = inode_open(inode_sector);

    if (inode != NULL)
    {
      inode_remove(inode);
      inode_close(inode);
    }
  }

  dir_close(dir);

  return success;
}

/* Opens the file with the given NAME.
   Returns the new file if successful or a null pointer
   otherwise.
   Fails if no file named NAME exists,
   or if an internal memory allocation fails. */
struct file *filesys_open(const char *name)
{
  if (!name || strlen(name) == 0)
  {
    return NULL;
  }

  struct inode *inode = get_final_file(name);
  if (!inode)
  {
    return NULL;
  }

  // restricting this function to only opening files since it only return files
  // if (inode_is_dir(inode))
  // {
  //   inode_close(inode);
  //   return NULL;
  // }

  struct file *file = file_open(inode);
  return file;
}

/* Deletes the file named NAME.
   Returns true if successful, false on failure.
   Fails if no file named NAME exists,
   or if an internal memory allocation fails. */
bool filesys_remove(const char *name)
{
  if (!name || strlen(name) == 0)
  {
    return false;
  }

  char filename[NAME_MAX + 1];
  struct dir *dir = get_parent_dir(name, filename);

  if (!dir)
  {
    return false;
  }

  // User shouldn't be able to remove . and ..
  if (strlen(filename) == 0 || strcmp(filename, ".") == 0 ||
      strcmp(filename, "..") == 0)
  {
    dir_close(dir);
    return false;
  }

  // trailing slash has to be a directory
  if (name[strlen(name) - 1] == '/')
  {
    struct inode *inode = NULL;
    if (!dir_lookup(dir, filename, &inode))
    {
      dir_close(dir);
      return false;
    }

    bool is_dir = inode_is_dir(inode);
    inode_close(inode);

    if (!is_dir)
    {
      dir_close(dir);
      return false;
    }
  }

  bool success = dir_remove(dir, filename);
  dir_close(dir);

  return success;
}

bool filesys_chdir(const char *name)
{
  if (!name || strlen(name) == 0)
  {
    return false;
  }

  struct inode *inode = get_final_file(name);

  if (!inode)
  {
    return false;
  }

  if (!inode_is_dir(inode))
  {
    inode_close(inode);
    return false;
  }

  struct dir *new_dir = dir_open(inode);

  if (!new_dir)
  {
    return false;
  }

  struct dir *old_dir = thread_current()->curr_dir;
  thread_current()->curr_dir = new_dir;


  dir_close(old_dir);
  

  return true;
}

bool filesys_mkdir(const char *name)
{
  if (!name || name[0] == '\0')
  {
    return false;
  }

  block_sector_t inode_sector = 0;

  char filename[NAME_MAX + 1];
  struct dir *dir = get_parent_dir(name, filename);

  if (!dir)
  {
    return false;
  }

  // User shouldn't be able to make . and ..
  if (strlen(filename) == 0 || strcmp(filename, ".") == 0 ||
      strcmp(filename, "..") == 0)
  {
    dir_close(dir);
    return false;
  }

  // Directory of this name shouldn't already exist
  struct inode *exists = NULL;

  if (dir_lookup(dir, filename, &exists))
  {
    inode_close(exists);
    dir_close(dir);
    return false;
  }

  // Allocate an inode for the directory
  if (!free_map_allocate(1, &inode_sector))
  {
    dir_close(dir);
    return false;
  }

  // if (!inode_create(inode_sector, 0, true))
  // {
  //   free_map_release(inode_sector, 1);
  //   dir_close(dir);
  //   return false;
  // }

  // Create and add the directory
  block_sector_t parent = inode_get_inumber(dir_get_inode(dir));

  if (!dir_create(inode_sector, 2, parent))
  {
    dir_close(dir);
    return false;
  }
  bool success = dir_add(dir, filename, inode_sector);

  if (!success)
  {
    struct inode *inode = inode_open(inode_sector);

    if (inode != NULL)
    {
      inode_remove(inode);
      inode_close(inode);
    }
  }

  dir_close(dir);

  return success;
}

struct inode *get_final_file(const char *path)
{
  if (!path || strlen(path) == 0)
  {
    return NULL;
  }

  // check if it's the root directory
  const char *start = path;

  while (*start == '/')
  {
    start++;
  }

  if (*start == '\0')
  {
    return inode_open(ROOT_DIR_SECTOR);
  }

  // opening normal file inode
  struct inode *file_inode = NULL;
  char filename[NAME_MAX + 1];
  struct dir *parent = get_parent_dir(path, filename);

  if (!parent)
  {
    return NULL;
  }

  if (!dir_lookup(parent, filename, &file_inode))
  {
    dir_close(parent);
    return NULL;
  }

  dir_close(parent);

  // trailing slash check
  if (path[strlen(path) - 1] == '/' && !inode_is_dir(file_inode))
  {
    inode_close(file_inode);
    return NULL;
  }

  return file_inode;
}

struct dir *get_parent_dir(const char *path, char name[NAME_MAX + 1])
{
  if (!path || strlen(path) == 0)
  {
    return NULL;
  }
  struct dir *start = NULL;
  if (path[0] == '/' ||
      !thread_current()->curr_dir) // start at root directory (absolute path)
  {
    start = dir_open_root();
  }
  else // start at cwd (relative path)
  {
    start = dir_reopen(thread_current()->curr_dir);
  }

  if (!start)
  {
    return NULL;
  }
  // Parse the path
  char *path_cpy = malloc(strlen(path) + 1);
  if (path_cpy == NULL)
  {
    dir_close(start);
    return NULL;
  }
  strlcpy(path_cpy, path, strlen(path) + 1);

  char *savepos;
  char *first = strtok_r(path_cpy, "/", &savepos);
  char *temp = first;
  char *next = strtok_r(NULL, "/", &savepos);

  while (next != NULL)
  {
    // greater than max name size
    if (strlen(temp) > NAME_MAX)
    {
      dir_close(start);
      free(path_cpy);
      return NULL;
    }

    // see if temp exists within the directory
    struct inode *inode = NULL;

    if (!dir_lookup(start, temp, &inode))
    {
      dir_close(start);
      free(path_cpy);
      return NULL;
    }

    // check if it's a directory
    if (!inode_is_dir(inode))
    {
      inode_close(inode);
      free(path_cpy);
      dir_close(start);
      return NULL;
    }

    // it's a directory so open and advance
    struct dir *next_dir = dir_open(inode);

    if (next_dir == NULL)
    {
      dir_close(start);
      free(path_cpy);
      return NULL;
    }

    dir_close(start);

    start = next_dir;
    temp = next;
    next = strtok_r(NULL, "/", &savepos);
  }

  if (temp == NULL || strlen(temp) > NAME_MAX)
  {
    dir_close(start);
    free(path_cpy);
    return NULL;
  }

  strlcpy(name, temp, NAME_MAX + 1);
  free(path_cpy);
  return start;
}

/* Formats the file system. */
static void do_format(void)
{
  printf("Formatting file system...");
  free_map_create();
  if (!dir_create(ROOT_DIR_SECTOR, 16, ROOT_DIR_SECTOR))
    PANIC("root directory creation failed");
  free_map_close();
  printf("done.\n");
}