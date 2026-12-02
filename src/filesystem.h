#ifndef FILESYSTEM_H
#define FILESYSTEM_H

#include <stdint.h>

// The VFS is a real directory tree: every object is a node with a basename, a
// type (file/dir) and a parent dir id (the root is node 0). Paths use KAnarchy's
// own grammar: "/k:" root, ':' between folders, '/' before the file:
//   /k:            root          /k:docs            folder
//   /k:docs/work   nested file   /k:docs:work/notes.txt   file in nested folder
// Internally folder separators ':' and '/' are interchangeable (a path is just a
// component list walked from the root). The public API keeps the old string
// signatures (fs_read(path), fs_write(path), ...) so callers are unchanged; the
// resolver builds the tree from those path strings, creating parent dirs.
#define FS_MAX_FILES 32
#define FS_MAX_NAME  32
// 32KB matches the PFS per-file cap (OKPFS1 runs are 64 sectors).
#define FS_MAX_SIZE 32768
#define FS_PATH_MAX 128

enum { FS_FILE = 0, FS_DIR = 1 };

struct fs_node {
    char name[FS_MAX_NAME];   // basename only
    uint8_t type;             // FS_FILE | FS_DIR
    int16_t parent;           // node id of the parent dir (-1 for the root)
    int size;                 // bytes (files)
    uint8_t data[FS_MAX_SIZE];
    int used;
    char rpath[FS_PATH_MAX];  // scratch: rendered path (fs_get_name / fs_path_of)
};

void fs_init(void);
// Persistence hooks operate on a node's compact slash path ("a/b/c"); pfs keys
// by that string. sync = write one node through; delete = remove it.
void fs_install_persist(int (*sync_fn)(const char* path),
                        int (*delete_fn)(const char* path));

// ---- path tree ---------------------------------------------------------
int  fs_root(void);                                        // 0
int  fs_resolve(const char* path, int create_dirs);        // node id (root=0) or -1
int  fs_path_of(int id, char* out, int cap);               // "/k:a:b/name" (UI grammar)
int  fs_mkdir(const char* path);                           // 1 ok, 0 exists, -1 full
int  fs_is_dir(const char* path);                          // 1 if a dir, 0 else
// Enumerate the children of `dir` (idx from 0). Returns 1 and fills the entry, 0 at end.
int  fdirent(int dir, int idx, char* name, int cap, int* type, int* size);

// ---- legacy API (signatures unchanged; now path-resolving) -------------
int fs_create(const char* name);
int fs_write(const char* name, const uint8_t* data, int len);
int fs_append(const char* name, const uint8_t* data, int len);
int fs_read(const char* name, uint8_t* buf, int max_len);
int fs_exists(const char* name);
int fs_delete(const char* name);
int fs_get_count(void);                    // number of used FILE nodes (no dirs, no root)
const char* fs_get_name(int index);        // rendered "/k:..." of the index-th file
int fs_get_size(const char* name);

// ---- node access (pfs hydrate + the file manager) ----------------------
int  fs_capacity(void);
struct fs_node* fs_node_at(int id);        // NULL if unused/out of range
int  fs_add_node(int parent, const char* name, int type);   // low-level create
void fs_reset(void);                       // clear all nodes (mount rebuild)

#endif
