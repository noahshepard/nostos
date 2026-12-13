#include "fs/path.h"

#include "fs/fs_init.h"
#include "fs/vfs.h"
#include "printf.h"
#include "utils.h"

// Paths and mount points (Quest 5).

// The root of the tree; path_init() holds its reference forever.
static struct vnode* root;

void path_init(void) {
    // Root of the tree: myfs, or FAT if there is no myfs.
    if (vfs_root(myfs_mnt ? myfs_mnt : fat_mnt, &root) != 0) {
        printf("path: cannot load the root directory\r\n");
        root = nullptr;
        return;
    }
    if (myfs_mnt == nullptr) {
        return;
    }

    // Mount FAT on /fat; fatdir's reference is kept as long as it's mounted.
    struct vnode* fatdir;
    if (vfs_dirlookup(root, "fat", &fatdir) != 0) {
        printf("path: no /fat to mount FAT on\r\n");
        return;
    }
    fatdir->mounted_here = fat_mnt;
    fat_mnt->covered = fatdir;
}

// Looks up one name in a directory, crossing mount points in both directions.
//
//   dir:     the directory to look in
//   name:    a single name (no '/'); may be "." or ".."
//   out:     set to the vnode found, with a new reference
//   returns: 0, or a negative error from vfs_dirlookup() / vfs_root()
static int next_label(struct vnode* dir, const char* name, struct vnode** out) {
    // ".." from a mounted root: look it up in the directory it covers.
    if (strcmp(name, "..") == 0 && dir->ino == dir->mnt->root_ino &&
        dir->mnt->covered != nullptr) {
        dir = dir->mnt->covered;
    }

    struct vnode* v;
    int err = vfs_dirlookup(dir, name, &v);
    if (err != 0) {
        return err;
    }

    // A mount point: continue from the mounted file system's root.
    if (v->mounted_here != nullptr) {
        struct vnode* r;
        err = vfs_root(v->mounted_here, &r);
        vfs_put(v);
        if (err != 0) {
            return err;
        }
        v = r;
    }
    *out = v;
    return 0;
}

// Walks a path one name at a time, starting at `start` or the root.
//
//   start:       the directory a relative path starts from (nullptr = root)
//   path:        the path to walk
//   want_parent: if true, stop before the last name instead of looking it up
//   out:         set to the vnode reached, with a new reference
//   last:        if want_parent, set to the last name ("" if there is none);
//                VFS_NAME_MAX + 1 bytes
//   returns:     0, or -ENOENT / -ENOTDIR / -ENAMETOOLONG / another error
static int walk(struct vnode* start, const char* path, bool want_parent,
                struct vnode** out, char* last) {
    if (path[0] == '\0') {
        return -ENOENT;
    }
    if (strlen(path) >= VFS_PATH_MAX) {
        return -ENAMETOOLONG;
    }

    struct vnode* cur = (start == nullptr || path[0] == '/') ? root : start;
    if (cur == nullptr) {
        return -ENOENT;  // path_init() found no file system
    }
    vfs_ref(cur);

    if (want_parent) {
        last[0] = '\0';
    }

    char name[VFS_NAME_MAX + 1];
    const char* p = path;
    for (;;) {
        while (*p == '/') {
            p++;
        }
        if (*p == '\0') {
            break;  // no more names ("/" or a trailing slash)
        }

        const char* end = p;
        while (*end != '\0' && *end != '/') {
            end++;
        }
        uint64 len = end - p;
        if (len > VFS_NAME_MAX) {
            vfs_put(cur);
            return -ENAMETOOLONG;
        }
        memmove(name, p, len);
        name[len] = '\0';
        p = end;

        if (want_parent) {
            // Last name (only slashes follow): hand it back unlooked-up.
            const char* q = p;
            while (*q == '/') {
                q++;
            }
            if (*q == '\0') {
                memmove(last, name, len + 1);
                break;
            }
        }

        struct vnode* next;
        int err = next_label(cur, name, &next);
        vfs_put(cur);
        if (err != 0) {
            return err;
        }
        cur = next;
    }

    *out = cur;
    return 0;
}

int path_lookup(struct vnode* start, const char* path, struct vnode** out) {
    return walk(start, path, false, out, nullptr);
}

int path_parent(struct vnode* start, const char* path, struct vnode** dir,
                char* name) {
    struct vnode* d;
    int err = walk(start, path, true, &d, name);
    if (err != 0) {
        return err;
    }
    if (name[0] == '\0' || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        vfs_put(d);
        return -EINVAL;
    }
    *dir = d;
    return 0;
}

int path_create(struct vnode* start, const char* path, enum vtype type,
                struct vnode** out, bool* created) {
    if (created != nullptr) {
        *created = false;
    }

    // The file is already there.
    int err = path_lookup(start, path, out);
    if (err != -ENOENT) {
        return err;
    }

    struct vnode* dir;
    char name[VFS_NAME_MAX + 1];
    err = path_parent(start, path, &dir, name);
    if (err != 0) {
        return err;  // e.g. -ENOENT: a directory along the way is missing
    }

    err = vfs_create(dir, name, type, out);
    if (err == 0) {
        if (created != nullptr) {
            *created = true;
        }
    } else if (err == -EEXIST) {
        err = next_label(dir, name, out);
    }
    vfs_put(dir);
    return err;
}

int path_of(struct vnode* v, char* buf, uint64 size) {
    if (size < 2) {
        return -ERANGE;
    }
    struct vnode* cur = v;
    vfs_ref(cur);
    uint64 pos = size - 1;
    buf[pos] = '\0';

    int err = 0;
    while (cur != root) {
        if (cur->mnt->root_ino == cur->ino && cur->mnt->covered != nullptr) {
            struct vnode* t = cur->mnt->covered;
            vfs_ref(t);
            vfs_put(cur);
            cur = t;
        }

        struct vnode* parent;
        err = next_label(cur, "..", &parent);
        if (err != 0) break;

        struct vfs_dirent d;
        uint64 ck = 0;
        bool found = false;
        while ((err = vfs_readdir(parent, &ck, &d)) > 0) {
            if (d.ino == cur->ino) {
                found = true;
                break;
            }
        }
        vfs_put(cur);
        cur = parent;
        if (!found) {
            err = (err < 0) ? err : -ENOENT;
            break;
        }
        if (d.namelen + 1 > pos) {
            err = -ERANGE;
            break;
        }
        pos -= d.namelen;
        memcpy(buf + pos, d.name, d.namelen);
        buf[--pos] = '/';
    }
    vfs_put(cur);
    if (err < 0) return err;

    if (buf[pos] == '\0') {
        buf[--pos] = '/';
    }
    memmove(buf, buf + pos, size - pos);
    return 0;
}
