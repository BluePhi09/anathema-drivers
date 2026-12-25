/* The part of the kernel's headers sandbox.c uses, for tests/kext_test.c on the host: declarations only as far as they
 * matter there, values from public xnu headers. */
#ifndef FAKEKERN_H
#define FAKEKERN_H
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

typedef int boolean_t, kern_return_t;
#define KERN_SUCCESS 0
#define KERN_FAILURE 5
typedef struct task *task_t;
typedef uint64_t vm_size_t_;
#define vm_size_t vm_size_t_
typedef uint64_t user_addr_t;
typedef struct kmod_info { const char *name; } kmod_info_t;
struct proc;
struct vnode;
typedef struct vnode *vnode_t;
typedef uint64_t ino64_t;
typedef struct { int32_t val[2]; } fk_fsid_t;
#define fsid_t fk_fsid_t
#define sigset_t uint32_t
#undef SIGKILL
#undef sigmask
#define SIGKILL 9
#define sigmask(n) (1u << ((n) - 1))

typedef struct { int held; } lck_mtx_t, lck_spin_t;
typedef struct { int x; } lck_grp_t;
#define LCK_GRP_ATTR_NULL 0
#define LCK_ATTR_NULL 0
lck_grp_t *lck_grp_alloc_init(const char *, int);
lck_mtx_t *lck_mtx_alloc_init(lck_grp_t *, int);
lck_spin_t *lck_spin_alloc_init(lck_grp_t *, int);
void lck_mtx_lock(lck_mtx_t *);
void lck_mtx_unlock(lck_mtx_t *);
void lck_spin_lock(lck_spin_t *);
void lck_spin_unlock(lck_spin_t *);

typedef struct fcred *kauth_cred_t;
typedef struct vfs_context *vfs_context_t;
vfs_context_t vfs_context_current(void);

enum { VNON, VREG, VDIR, VBLK, VCHR, VLNK, VSOCK, VFIFO };
typedef struct fmount *mount_t;
#define MFSNAMELEN 16
struct vfsstatfs { char f_mntonname[1024]; };
struct componentname { char *cn_nameptr; int cn_namelen; };
struct vnode_attr {
    uint64_t active, supported;
    uint32_t va_flags, va_mode, va_type;
    uint64_t va_nlink, va_dirlinkcount, va_extflags;
    char rest[300];
};
enum { FK_va_flags = 1, FK_va_mode = 2, FK_va_type = 4, FK_va_nlink = 8, FK_va_dirlinkcount = 16, FK_va_extflags = 32 };
#define VATTR_INIT(v) ((v)->active = (v)->supported = 0)
#define VATTR_WANTED(v, a) ((v)->active |= FK_##a)
#define VATTR_IS_SUPPORTED(v, a) (((v)->supported & FK_##a) != 0)
#define VATTR_IS_ACTIVE(v, a) (((v)->active & FK_##a) != 0)
#define VNODE_LOOKUP_NOFOLLOW 1
int vnode_lookup(const char *path, int flags, struct vnode **vpp, vfs_context_t ctx);
int vnode_getattr(struct vnode *vp, struct vnode_attr *va, vfs_context_t ctx);
int vnode_put(struct vnode *vp);
int vnode_vtype(struct vnode *vp);
mount_t vnode_mount(struct vnode *vp);
dev_t vnode_specrdev(struct vnode *vp);
int vn_getpath(struct vnode *vp, char *buf, int *len);
int VNOP_IOCTL(struct vnode *vp, unsigned long cmd, void *data, int flag, vfs_context_t ctx);
uint64_t vfs_flags(mount_t mp);
struct vfsstatfs *vfs_statfs(mount_t mp);
void vfs_name(mount_t mp, char *buf);
typedef char *caddr_t_;
#define caddr_t caddr_t_
#define MNT_LOCAL 0x1000
#define MNT_ROOTFS 0x4000
#define MNT_UNION 0x20
#define MNT_REMOVABLE 0x200
#define MNT_SNAPSHOT 0x40000000
#undef major
#undef minor
#define major(d) ((int)((uint32_t)(d) >> 24))
#define minor(d) ((int)((d) & 0xffffff))
#undef UF_DATAVAULT
#undef SF_RESTRICTED
#undef SF_NOUNLINK
#define UF_DATAVAULT 0x80
#define SF_RESTRICTED 0x80000
#define SF_NOUNLINK 0x100000
uint32_t proc_platform(struct proc *p);

struct sysctl_req { char *out; size_t cap, len; };
struct sysctl_oid { int (*handler)(struct sysctl_oid *, void *, int, struct sysctl_req *); };
int fk_out(struct sysctl_req *req, const void *p, size_t n);
#define SYSCTL_OUT(req, p, n) fk_out(req, p, n)
#define SYSCTL_HANDLER_ARGS (struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
#define SYSCTL_DECL(n) extern int fk_decl##n
#define OID_AUTO 0
#define CTLFLAG_RD 1
#define CTLFLAG_RW 3
#define CTLFLAG_LOCKED 4
#define CTLTYPE_STRING 8
#define CTLTYPE_OPAQUE 16
#define SYSCTL_NODE(p, o, n, f, h, d) struct sysctl_oid sysctl_##p##_##n
#define SYSCTL_STRING(p, o, n, f, a, l, d) struct sysctl_oid sysctl_##p##_##n
#define SYSCTL_INT(p, o, n, f, a, v, d) struct sysctl_oid sysctl_##p##_##n
#define SYSCTL_PROC(p, o, n, f, a, v, h, t, d) struct sysctl_oid sysctl_##p##_##n = { h }
void sysctl_register_oid(struct sysctl_oid *);
#endif
