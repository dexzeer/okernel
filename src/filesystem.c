#include "filesystem.h"
#include "serial.h"

// The VFS is a directory tree of nodes (see filesystem.h). Paths are parsed into
// a component list walked from the root; ':' and '/' are both separators inside
// the /k: grammar, so "/k:a:b/c" and "/k:a/b/c" name the same object. Legacy
// names ("/bin/hello", "bw.db") parse identically, so old callers and old disks
// keep working — a persisted key is just the compact slash form ("bin/hello").
static struct fs_node nodes[FS_MAX_FILES];

static int (*persist_sync_fn)(const char*) = 0;
static int (*persist_delete_fn)(const char*) = 0;
void fs_install_persist(int (*sync_fn)(const char*), int (*delete_fn)(const char*)) {
    persist_sync_fn = sync_fn;
    persist_delete_fn = delete_fn;
}

static int streq(const char* a, const char* b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}
static void scopy(char* d, const char* s, int cap) {
    int i = 0;
    while (s[i] && i < cap - 1) { d[i] = s[i]; i++; }
    d[i] = 0;
}

void fs_reset(void) {
    for (int i = 0; i < FS_MAX_FILES; i++) {
        nodes[i].used = 0;
        nodes[i].size = 0;
        nodes[i].type = FS_FILE;
        nodes[i].parent = -1;
        nodes[i].name[0] = 0;
        nodes[i].rpath[0] = 0;
    }
    nodes[0].used = 1;          // the root dir
    nodes[0].type = FS_DIR;
    nodes[0].parent = -1;
    nodes[0].name[0] = 0;
}

void fs_init(void) {
    fs_reset();
    serial_puts("[fs] initialized (tree root /k:)\n");
}

int fs_root(void) { return 0; }
int fs_capacity(void) { return FS_MAX_FILES; }
struct fs_node* fs_node_at(int id) {
    return (id >= 0 && id < FS_MAX_FILES && nodes[id].used) ? &nodes[id] : 0;
}

// Split a path into components. "/k:a:b/c" -> {a,b,c}; "/bin/hello" -> {bin,hello};
// "bw.db" -> {bw.db}; "/k:" -> {} (root).
static int split_path(const char* path, char comps[][FS_MAX_NAME], int maxc) {
    const char* p = path;
    if (p[0] == '/' && p[1] == 'k' && (p[2] == ':' || p[2] == '/' || p[2] == 0)) p += 2;
    else if (p[0] == '/') p += 1;
    int n = 0;
    while (*p) {
        while (*p == ':' || *p == '/') p++;
        if (!*p) break;
        int k = 0;
        while (*p && *p != ':' && *p != '/' && k < FS_MAX_NAME - 1) comps[n][k++] = *p++;
        comps[n][k] = 0;
        while (*p && *p != ':' && *p != '/') p++;   // swallow an over-long component
        if (k > 0 && n < maxc - 1) n++;
    }
    return n;
}

static int find_child(int dir, const char* name) {
    for (int i = 0; i < FS_MAX_FILES; i++)
        if (nodes[i].used && nodes[i].parent == dir && streq(nodes[i].name, name)) return i;
    return -1;
}

static int new_node(int parent, const char* name, int type, int size) {
    for (int i = 0; i < FS_MAX_FILES; i++) {
        if (nodes[i].used) continue;
        nodes[i].used = 1;
        nodes[i].type = (uint8_t)type;
        nodes[i].parent = (int16_t)parent;
        nodes[i].size = size;
        nodes[i].rpath[0] = 0;
        scopy(nodes[i].name, name, FS_MAX_NAME);
        return i;
    }
    return -1;
}

int fs_add_node(int parent, const char* name, int type) {
    return new_node(parent, name, type, 0);
}

// Rendered components of `id`, root-first into comps[]/types[]; returns count.
static int node_components(int id, char comps[][FS_MAX_NAME], uint8_t* types, int max) {
    int m = 0, cur = id;
    while (cur > 0 && m < max) {
        scopy(comps[m], nodes[cur].name, FS_MAX_NAME);
        types[m] = nodes[cur].type;
        cur = nodes[cur].parent;
        m++;
    }
    return m;   // comps[0] = leaf ... comps[m-1] = top
}

int fs_path_of(int id, char* out, int cap) {
    if (id < 0 || id >= FS_MAX_FILES || !nodes[id].used) return -1;
    if (id == 0) { scopy(out, "/k:", cap); return 4; }
    char comps[FS_MAX_FILES][FS_MAX_NAME]; uint8_t types[FS_MAX_FILES];
    int m = node_components(id, comps, types, FS_MAX_FILES);
    int o = 0;
    if (o < cap - 1) out[o++] = '/';
    if (o < cap - 1) out[o++] = 'k';
    if (o < cap - 1) out[o++] = ':';
    for (int j = 0; j < m; j++) {           // j=0 top .. j=m-1 leaf
        int idx = m - 1 - j;
        if (j > 0 && o < cap - 1) out[o++] = (j == m - 1 && types[0] == FS_FILE) ? '/' : ':';
        for (int k = 0; comps[idx][k] && o < cap - 1; k++) out[o++] = comps[idx][k];
    }
    out[o] = 0;
    return o;
}

// Compact persisted key: "a/b/c" (folders joined by '/', leaf included). Root -> "".
static int node_key(int id, char* out, int cap) {
    if (id <= 0) { out[0] = 0; return 0; }
    char comps[FS_MAX_FILES][FS_MAX_NAME]; uint8_t types[FS_MAX_FILES];
    int m = node_components(id, comps, types, FS_MAX_FILES);
    int o = 0;
    for (int j = 0; j < m; j++) {
        int idx = m - 1 - j;
        if (j > 0 && o < cap - 1) out[o++] = '/';
        for (int k = 0; comps[idx][k] && o < cap - 1; k++) out[o++] = comps[idx][k];
    }
    out[o] = 0;
    return o;
}

static void persist_sync_node(int id) {
    if (!persist_sync_fn || id <= 0) return;
    char key[FS_PATH_MAX];
    node_key(id, key, sizeof key);
    if (key[0]) persist_sync_fn(key);
}
static void persist_delete_node(int id) {
    if (!persist_delete_fn || id <= 0) return;
    char key[FS_PATH_MAX];
    node_key(id, key, sizeof key);
    if (key[0]) persist_delete_fn(key);
}

// Create (or find) the dir chain comps[0..n-1]. `create` = make missing dirs.
static int mkdirs(char comps[][FS_MAX_NAME], int n, int create) {
    int cur = 0;
    for (int i = 0; i < n; i++) {
        int c = find_child(cur, comps[i]);
        if (c < 0) {
            if (!create) return -1;
            c = new_node(cur, comps[i], FS_DIR, 0);
            if (c < 0) return -1;
            // auto-created parents are NOT persisted: they are rebuilt from the
            // file paths on the next mount, so they don't burn table slots.
        } else if (nodes[c].type != FS_DIR) {
            return -1;   // a file is in the way of a folder
        }
        cur = c;
    }
    return cur;
}

int fs_resolve(const char* path, int create_dirs) {
    char comps[FS_MAX_FILES][FS_MAX_NAME];
    int n = split_path(path, comps, FS_MAX_FILES);
    if (n == 0) return 0;
    int parent = mkdirs(comps, n - 1, create_dirs);
    if (parent < 0) return -1;
    return find_child(parent, comps[n - 1]);
}

int fs_mkdir(const char* path) {
    char comps[FS_MAX_FILES][FS_MAX_NAME];
    int n = split_path(path, comps, FS_MAX_FILES);
    if (n == 0) return 0;
    int parent = mkdirs(comps, n - 1, 1);
    if (parent < 0) return -1;
    int c = find_child(parent, comps[n - 1]);
    if (c >= 0) return 0;
    c = new_node(parent, comps[n - 1], FS_DIR, 0);
    if (c < 0) return -1;
    persist_sync_node(c);
    return 1;
}

int fs_is_dir(const char* path) {
    int id = fs_resolve(path, 0);
    return id >= 0 && nodes[id].type == FS_DIR;
}

int fdirent(int dir, int idx, char* name, int cap, int* type, int* size) {
    if (dir < 0 || dir >= FS_MAX_FILES || !nodes[dir].used || nodes[dir].type != FS_DIR) return 0;
    int count = 0;
    for (int i = 0; i < FS_MAX_FILES; i++) {
        if (!nodes[i].used || nodes[i].parent != dir || i == 0) continue;
        if (count == idx) {
            if (name && cap > 0) scopy(name, nodes[i].name, cap);
            if (type) *type = nodes[i].type;
            if (size) *size = nodes[i].size;
            return 1;
        }
        count++;
    }
    return 0;
}

int fs_create(const char* name) {
    char comps[FS_MAX_FILES][FS_MAX_NAME];
    int n = split_path(name, comps, FS_MAX_FILES);
    if (n == 0) return 0;
    int parent = mkdirs(comps, n - 1, 1);
    if (parent < 0) return -1;
    int c = find_child(parent, comps[n - 1]);
    if (c >= 0) return 0;
    c = new_node(parent, comps[n - 1], FS_FILE, 0);
    if (c < 0) return -1;
    persist_sync_node(c);
    return 1;
}

int fs_write(const char* name, const uint8_t* data, int len) {
    char comps[FS_MAX_FILES][FS_MAX_NAME];
    int n = split_path(name, comps, FS_MAX_FILES);
    if (n == 0) return -1;
    int parent = mkdirs(comps, n - 1, 1);
    if (parent < 0) return -1;
    int c = find_child(parent, comps[n - 1]);
    if (c < 0) {
        c = new_node(parent, comps[n - 1], FS_FILE, 0);
        if (c < 0) return -1;
    }
    if (nodes[c].type == FS_DIR) return -1;
    if (len > FS_MAX_SIZE) len = FS_MAX_SIZE;
    for (int i = 0; i < len; i++) nodes[c].data[i] = data[i];
    nodes[c].size = len;
    persist_sync_node(c);
    return len;
}

int fs_append(const char* name, const uint8_t* data, int len) {
    char comps[FS_MAX_FILES][FS_MAX_NAME];
    int n = split_path(name, comps, FS_MAX_FILES);
    if (n == 0) return -1;
    int parent = mkdirs(comps, n - 1, 1);
    if (parent < 0) return -1;
    int c = find_child(parent, comps[n - 1]);
    if (c < 0) {
        c = new_node(parent, comps[n - 1], FS_FILE, 0);
        if (c < 0) return -1;
    }
    if (nodes[c].type == FS_DIR) return -1;
    int rem = FS_MAX_SIZE - nodes[c].size;
    if (len > rem) len = rem;
    for (int i = 0; i < len; i++) nodes[c].data[nodes[c].size + i] = data[i];
    nodes[c].size += len;
    persist_sync_node(c);
    return len;
}

int fs_read(const char* name, uint8_t* buf, int max_len) {
    int id = fs_resolve(name, 0);
    if (id < 0 || nodes[id].type != FS_FILE) return -1;
    int len = nodes[id].size;
    if (len > max_len) len = max_len;
    for (int i = 0; i < len; i++) buf[i] = nodes[id].data[i];
    return len;
}

int fs_exists(const char* name) { return fs_resolve(name, 0) >= 0; }

int fs_delete(const char* name) {
    int id = fs_resolve(name, 0);
    if (id <= 0) return 0;
    if (nodes[id].type == FS_DIR) {
        for (int i = 0; i < FS_MAX_FILES; i++)
            if (nodes[i].used && nodes[i].parent == id) return 0;   // not empty
    }
    persist_delete_node(id);
    nodes[id].used = 0;
    nodes[id].size = 0;
    nodes[id].name[0] = 0;
    nodes[id].parent = -1;
    nodes[id].rpath[0] = 0;
    return 1;
}

int fs_get_count(void) {
    int c = 0;
    for (int i = 0; i < FS_MAX_FILES; i++)
        if (nodes[i].used && i != 0 && nodes[i].type == FS_FILE) c++;
    return c;
}

const char* fs_get_name(int index) {
    int count = 0;
    for (int i = 0; i < FS_MAX_FILES; i++) {
        if (!nodes[i].used || i == 0 || nodes[i].type != FS_FILE) continue;
        if (count == index) { fs_path_of(i, nodes[i].rpath, FS_PATH_MAX); return nodes[i].rpath; }
        count++;
    }
    return 0;
}

int fs_get_size(const char* name) {
    int id = fs_resolve(name, 0);
    if (id < 0 || nodes[id].type != FS_FILE) return -1;
    return nodes[id].size;
}
