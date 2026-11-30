//
// File-system system calls.
// Mostly argument checking, since we don't trust
// user code, and calls into file.c and fs.c.
//

#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "stat.h"
#include "spinlock.h"
#include "proc.h"
#include "fs.h"
#include "sleeplock.h"
#include "file.h"
#include "fcntl.h"

// Fetch the nth word-sized system call argument as a file descriptor
// and return both the descriptor and the corresponding struct file.
static int
argfd(int n, int *pfd, struct file **pf)
{
  int fd;
  struct file *f;

  argint(n, &fd);
  if (fd < 0 || fd >= NOFILE || (f = myproc()->ofile[fd]) == 0)
    return -1;
  if (pfd)
    *pfd = fd;
  if (pf)
    *pf = f;
  return 0;
}

// Allocate a file descriptor for the given file.
// Takes over file reference from caller on success.
static int
fdalloc(struct file *f)
{
  int fd;
  struct proc *p = myproc();

  for (fd = 0; fd < NOFILE; fd++) {
    if (p->ofile[fd] == 0) {
      p->ofile[fd] = f;
      return fd;
    }
  }
  return -1;
}

uint64
sys_dup(void)
{
  struct file *f;
  int fd;

  if (argfd(0, 0, &f) < 0)
    return -1;
  if ((fd = fdalloc(f)) < 0)
    return -1;
  filedup(f);
  return fd;
}

uint64
sys_read(void)
{
  struct file *f;
  int n;
  uint64 p;

  argaddr(1, &p);
  argint(2, &n);
  if (argfd(0, 0, &f) < 0)
    return -1;
  return fileread(f, p, n);
}

uint64
sys_write(void)
{
  struct file *f;
  int n;
  uint64 p;

  argaddr(1, &p);
  argint(2, &n);
  if (argfd(0, 0, &f) < 0)
    return -1;

  return filewrite(f, p, n);
}

uint64
sys_close(void)
{
  int fd;
  struct file *f;

  if (argfd(0, &fd, &f) < 0)
    return -1;
  myproc()->ofile[fd] = 0;
  fileclose(f);
  return 0;
}

uint64
sys_fstat(void)
{
  struct file *f;
  uint64 st; // user pointer to struct stat

  argaddr(1, &st);
  if (argfd(0, 0, &f) < 0)
    return -1;
  return filestat(f, st);
}

// Create the path new as a link to the same inode as old.
uint64
sys_link(void)
{
  char name[DIRSIZ], new[MAXPATH], old[MAXPATH];
  struct inode *dp, *ip;

  if (argstr(0, old, MAXPATH) < 0 || argstr(1, new, MAXPATH) < 0)
    return -1;

  begin_op();
  if ((ip = namei(old)) == 0) {
    end_op();
    return -1;
  }

  ilock(ip);
  if (ip->type == T_DIR) {
    iunlockput(ip);
    end_op();
    return -1;
  }

  if (ip->nlink >= NLINK_MAX) {
    iunlockput(ip);
    end_op();
    return -1;
  }

  ip->nlink++;
  iupdate(ip);
  iunlock(ip);

  if ((dp = nameiparent(new, name)) == 0)
    goto bad;
  ilock(dp);
  // dp may have been unlinked while we resolved it; linking into an
  // orphaned directory leaks ip (itrunc discards the record without
  // dropping ip->nlink).  create() has the same guard.
  if (dp->nlink == 0) {
    iunlockput(dp);
    goto bad;
  }
  if (dp->dev != ip->dev || dirlink(dp, name, ip->inum) < 0) {
    iunlockput(dp);
    goto bad;
  }
  iunlockput(dp);
  iput(ip);

  end_op();

  return 0;

bad:
  ilock(ip);
  ip->nlink--;
  iupdate(ip);
  iunlockput(ip);
  end_op();
  return -1;
}

// Is the directory dp empty except for "." and ".." ?
static int
isdirempty(struct inode *dp)
{
  int off;
  struct dirent de;

  for (off = 2 * sizeof(de); off < dp->size; off += sizeof(de)) {
    if (readi(dp, 0, (uint64)&de, off, sizeof(de)) != sizeof(de))
      panic("isdirempty: readi");
    if (de.inum != 0)
      return 0;
  }
  return 1;
}

uint64
sys_unlink(void)
{
  struct inode *ip, *dp;
  struct dirent de;
  char name[DIRSIZ], path[MAXPATH];
  uint off;

  if (argstr(0, path, MAXPATH) < 0)
    return -1;

  begin_op();
  if ((dp = nameiparent(path, name)) == 0) {
    end_op();
    return -1;
  }

  ilock(dp);

  // Cannot unlink "." or "..".
  if (namecmp(name, ".") == 0 || namecmp(name, "..") == 0)
    goto bad;

  if ((ip = dirlookup(dp, name, &off)) == 0)
    goto bad;
  ilock(ip);

  if (ip->nlink < 1)
    panic("unlink: nlink < 1");
  if (ip->type == T_DIR && !isdirempty(ip)) {
    iunlockput(ip);
    goto bad;
  }

  memset(&de, 0, sizeof(de));
  if (writei(dp, 0, (uint64)&de, off, sizeof(de)) != sizeof(de))
    panic("unlink: writei");
  if (ip->type == T_DIR) {
    dp->nlink--;
    iupdate(dp);
  }
  iunlockput(dp);

  ip->nlink--;
  iupdate(ip);
  iunlockput(ip);

  end_op();

  return 0;

bad:
  iunlockput(dp);
  end_op();
  return -1;
}

static struct inode *
create(char *path, short type, short major, short minor)
{
  struct inode *ip, *dp;
  char name[DIRSIZ];

  if ((dp = nameiparent(path, name)) == 0)
    return 0;

  ilock(dp);

  if (dp->nlink == 0) {
    iunlockput(dp);
    return 0;
  }

  // a new directory's ".." would push dp->nlink past its maximum
  if (type == T_DIR && dp->nlink >= NLINK_MAX) {
    iunlockput(dp);
    return 0;
  }

  if ((ip = dirlookup(dp, name, 0)) != 0) {
    iunlockput(dp);
    ilock(ip);
    if (type == T_FILE && (ip->type == T_FILE || ip->type == T_DEVICE))
      return ip;
    iunlockput(ip);
    return 0;
  }

  if ((ip = ialloc(dp->dev, type)) == 0) {
    iunlockput(dp);
    return 0;
  }

  ilock(ip);
  ip->major = major;
  ip->minor = minor;
  ip->nlink = 1;
  iupdate(ip);

  if (type == T_DIR) { // Create . and .. entries.
    // No ip->nlink++ for ".": avoid cyclic ref count.
    if (dirlink(ip, ".", ip->inum) < 0 || dirlink(ip, "..", dp->inum) < 0)
      goto fail;
  }

  if (dirlink(dp, name, ip->inum) < 0)
    goto fail;

  if (type == T_DIR) {
    // now that success is guaranteed:
    dp->nlink++; // for ".."
    iupdate(dp);
  }

  iunlockput(dp);

  return ip;

fail:
  // something went wrong. de-allocate ip.
  ip->nlink = 0;
  iupdate(ip);
  iunlockput(ip);
  iunlockput(dp);
  return 0;
}

uint64
sys_open(void)
{
  char path[MAXPATH];
  int fd, omode;
  struct file *f;
  struct inode *ip;
  int n;

  argint(1, &omode);
  if ((n = argstr(0, path, MAXPATH)) < 0)
    return -1;

  begin_op();

  if (omode & O_CREATE) {
    ip = create(path, T_FILE, 0, 0);
    if (ip == 0) {
      end_op();
      return -1;
    }
  } else {
    if ((ip = namei(path)) == 0) {
      end_op();
      return -1;
    }
    ilock(ip);
    if (ip->type == T_DIR && omode != O_RDONLY) {
      iunlockput(ip);
      end_op();
      return -1;
    }
  }

  if (ip->type == T_DEVICE && (ip->major < 0 || ip->major >= NDEV)) {
    iunlockput(ip);
    end_op();
    return -1;
  }

  if ((f = filealloc()) == 0 || (fd = fdalloc(f)) < 0) {
    if (f)
      fileclose(f);
    iunlockput(ip);
    end_op();
    return -1;
  }

  if (ip->type == T_DEVICE) {
    f->type = FD_DEVICE;
    f->major = ip->major;
  } else {
    f->type = FD_INODE;
    f->off = 0;
  }
  f->ip = ip;
  f->readable = !(omode & O_WRONLY);
  f->writable = (omode & O_WRONLY) || (omode & O_RDWR);
  f->append = (omode & O_APPEND) != 0; // PA5 TASK 1 - denote whether the file was opened with O_APPEND

  if ((omode & O_TRUNC) && ip->type == T_FILE) {
    itrunc(ip);
  }

  iunlock(ip);
  end_op();

  return fd;
}

uint64
sys_mkdir(void)
{
  char path[MAXPATH];
  struct inode *ip;

  begin_op();
  if (argstr(0, path, MAXPATH) < 0 || (ip = create(path, T_DIR, 0, 0)) == 0) {
    end_op();
    return -1;
  }
  iunlockput(ip);
  end_op();
  return 0;
}

uint64
sys_mknod(void)
{
  struct inode *ip;
  char path[MAXPATH];
  int major, minor;

  begin_op();
  argint(1, &major);
  argint(2, &minor);
  if ((argstr(0, path, MAXPATH)) < 0 ||
      (ip = create(path, T_DEVICE, major, minor)) == 0) {
    end_op();
    return -1;
  }
  iunlockput(ip);
  end_op();
  return 0;
}

uint64
sys_chdir(void)
{
  char path[MAXPATH];
  struct inode *ip;
  struct proc *p = myproc();

  begin_op();
  if (argstr(0, path, MAXPATH) < 0 || (ip = namei(path)) == 0) {
    end_op();
    return -1;
  }
  ilock(ip);
  if (ip->type != T_DIR) {
    iunlockput(ip);
    end_op();
    return -1;
  }
  iunlock(ip);
  iput(p->cwd);
  end_op();
  p->cwd = ip;
  return 0;
}

uint64
sys_exec(void)
{
  char path[MAXPATH], *argv[MAXARG];
  int i;
  uint64 uargv, uarg;

  argaddr(1, &uargv);
  if (argstr(0, path, MAXPATH) < 0) {
    return -1;
  }
  memset(argv, 0, sizeof(argv));
  for (i = 0;; i++) {
    if (i >= NELEM(argv)) {
      goto bad;
    }
    if (fetchaddr(uargv + sizeof(uint64) * i, (uint64 *)&uarg) < 0) {
      goto bad;
    }
    if (uarg == 0) {
      argv[i] = 0;
      break;
    }
    argv[i] = kalloc();
    if (argv[i] == 0)
      goto bad;
    if (fetchstr(uarg, argv[i], PGSIZE) < 0)
      goto bad;
  }

  int ret = kexec(path, argv);

  for (i = 0; i < NELEM(argv) && argv[i] != 0; i++)
    kfree(argv[i]);

  return ret;

bad:
  for (i = 0; i < NELEM(argv) && argv[i] != 0; i++)
    kfree(argv[i]);
  return -1;
}

uint64
sys_pipe(void)
{
  uint64 fdarray; // user pointer to array of two integers
  struct file *rf, *wf;
  int fd0, fd1;
  struct proc *p = myproc();

  argaddr(0, &fdarray);
  if (pipealloc(&rf, &wf) < 0)
    return -1;
  fd0 = -1;
  if ((fd0 = fdalloc(rf)) < 0 || (fd1 = fdalloc(wf)) < 0) {
    if (fd0 >= 0)
      p->ofile[fd0] = 0;
    fileclose(rf);
    fileclose(wf);
    return -1;
  }
  if (copyout(p->pagetable, p->sz, fdarray, (char *)&fd0, sizeof(fd0)) < 0 ||
      copyout(p->pagetable, p->sz, fdarray + sizeof(fd0), (char *)&fd1,
              sizeof(fd1)) < 0) {
    p->ofile[fd0] = 0;
    p->ofile[fd1] = 0;
    fileclose(rf);
    fileclose(wf);
    return -1;
  }
  return 0;
}

// ---------------------------------------------------------------- PA5 TASK 2

extern struct sleeplock renamelock; // defined in fs.c

// Write one directory entry at offset off in dp (dp must be locked).
// inum == 0 writes an empty (deleted) entry.
static void
setdirent(struct inode *dp, uint off, char *name, uint inum)
{
  struct dirent de;

  memset(&de, 0, sizeof(de));
  if (inum != 0) {
    de.inum = inum;
    strncpy(de.name, name, DIRSIZ);
  }
  if (writei(dp, 0, (uint64)&de, off, sizeof(de)) != sizeof(de))
    panic("rename: writei");
}

// Is directory a the same as, or an ancestor of, directory d?
// Walks ".." from d up to the root, holding one inode lock at a time
// (like namex). The caller holds renamelock, so no directory can move
// during the walk, and holds NO other inode locks.
static int
isancestor(struct inode *a, struct inode *d)
{
  struct inode *cur, *next;

  cur = idup(d);
  for (;;) {
    if (cur->inum == a->inum) {
      iput(cur);
      return 1;
    }
    if (cur->inum == ROOTINO) {
      iput(cur);
      return 0;
    }
    ilock(cur);
    next = dirlookup(cur, "..", 0);
    iunlockput(cur);
    if (next == 0)
      return 0;
    cur = next;
  }
}

static int
isdotname(char *name)
{
  return namecmp(name, ".") == 0 || namecmp(name, "..") == 0;
}

// int rename(const char *old, const char *new)
// Returns 0 on success, -1 on error; on error nothing has changed.
//
// Lock order:
//   1. renamelock (before begin_op, so a rename waiting for it never
//      holds a slot in the log)
//   2. the two parent directories, ancestor before descendant
//      (same rule as namex/create/unlink: parent before child)
//   3. the source inode, then the target inode
uint64
sys_rename(void)
{
  char old[MAXPATH], new[MAXPATH], oname[DIRSIZ], nname[DIRSIZ];
  struct inode *odp, *ndp, *ip, *tp, *ip2, *tp2, *pp;
  uint ooff, noff, poff;
  int r, isdir, tisdir, nfirst;

  if (argstr(0, old, MAXPATH) < 0 || argstr(1, new, MAXPATH) < 0)
    return -1;

  acquiresleep(&renamelock);
  begin_op(); // ONE transaction for the whole rename

again:
  r = -1;
  odp = ndp = ip = tp = 0;

  // ---- phase 1: look up names, holding at most one inode lock ----
  odp = nameiparent(old, oname);
  ndp = nameiparent(new, nname);
  if (odp == 0 || ndp == 0)
    goto out;
  if (isdotname(oname) || isdotname(nname))
    goto out;
  if (odp->dev != ndp->dev)
    goto out;

  ilock(odp);
  ip = dirlookup(odp, oname, 0);
  iunlock(odp);
  if (ip == 0)
    goto out; // old doesn't exist

  ilock(ndp);
  tp = dirlookup(ndp, nname, 0); // may be 0
  iunlock(ndp);

  if (tp == ip) { // same name, or two hard links to one inode
    r = 0;
    goto out;
  }

  // Types don't change while we hold references.
  ilock(ip);
  isdir = (ip->type == T_DIR);
  iunlock(ip);
  tisdir = 0;
  if (tp) {
    ilock(tp);
    tisdir = (tp->type == T_DIR);
    iunlock(tp);
    if (tisdir != isdir)
      goto out; // file <-> directory
  }

  // Moving a directory into its own subtree would cut a cycle off from /.
  if (isdir && isancestor(ip, ndp))
    goto out;
  // Target is an ancestor of the source, e.g. rename("d/e/f", "d").
  // (Locking it would also break ancestor-before-descendant order.)
  if (tisdir && isancestor(tp, odp))
    goto out;

  // ---- phase 2: lock the parents, ancestor first ----
  nfirst = (odp != ndp) && isancestor(ndp, odp);
  if (odp == ndp) {
    ilock(odp);
  } else if (nfirst) {
    ilock(ndp);
    ilock(odp);
  } else {
    ilock(odp);
    ilock(ndp);
  }

  // A parent may have been unlinked since we resolved it.
  if (odp->nlink == 0 || ndp->nlink == 0)
    goto unlock_parents;

  // Repeat the lookups under the locks: a concurrent unlink/create may
  // have changed either entry since phase 1. If so, start over.
  ip2 = dirlookup(odp, oname, &ooff);
  tp2 = dirlookup(ndp, nname, &noff);
  if (ip2 != ip || tp2 != tp) {
    if (ip2)
      iput(ip2);
    if (tp2)
      iput(tp2);
    iunlock(odp);
    if (ndp != odp)
      iunlock(ndp);
    iput(ip);
    if (tp)
      iput(tp);
    iput(odp);
    iput(ndp);
    goto again;
  }
  iput(ip2); // drop the extra references; we still hold ip and tp
  if (tp2)
    iput(tp2);

  // ---- phase 3: lock the children, check the rest ----
  ilock(ip);
  if (tp)
    ilock(tp);
  if (tisdir && !isdirempty(tp))
    goto unlock_all;
  if (isdir && odp != ndp && ndp->nlink >= NLINK_MAX)
    goto unlock_all;

  // ---- phase 4: modify (every check has passed) ----
  // Add before remove: dirlink is the only step that can fail.
  if (tp == 0) {
    if (dirlink(ndp, nname, ip->inum) < 0)
      goto unlock_all;
  } else {
    setdirent(ndp, noff, nname, ip->inum); // overwrite target in place
  }
  setdirent(odp, ooff, 0, 0); // remove the old name

  if (tp) {
    tp->nlink--; // replaced inode loses one link
    iupdate(tp);
    if (tisdir) { // its ".." no longer points at ndp
      ndp->nlink--;
      iupdate(ndp);
    }
  }

  if (isdir && odp != ndp) {
    // Point the moved directory's ".." at its new parent.
    if ((pp = dirlookup(ip, "..", &poff)) == 0)
      panic("rename: no ..");
    iput(pp); // pp is odp; we only needed the offset
    setdirent(ip, poff, "..", ndp->inum);
    odp->nlink--;
    iupdate(odp);
    ndp->nlink++;
    iupdate(ndp);
  }
  r = 0;

unlock_all:
  if (tp)
    iunlock(tp);
  iunlock(ip);
unlock_parents:
  iunlock(odp);
  if (ndp != odp)
    iunlock(ndp);
out:
  // iput before end_op: if tp lost its last link and nobody has it
  // open, freeing it happens inside this same transaction.
  if (tp)
    iput(tp);
  if (ip)
    iput(ip);
  if (odp)
    iput(odp);
  if (ndp)
    iput(ndp);
  end_op();
  releasesleep(&renamelock);
  return r;
}
