/*
 * rtw89_os.h: what Realtek's rtw89 (linux/, unmodified as far as possible) needs from an operating system, under the
 * names it uses. Written for this project from the way rtw89 uses each name; no Linux header was read.
 *
 * Locking: one lock per kext, the card lock (rtw_os_lock), is held whenever code in linux/ runs, and is given up only
 * while a thread sleeps (msleep, a completion, a mutex). So linux/ runs as on one CPU without preemption: spin locks,
 * RCU sections and atomics need nothing more. The code never sleeps inside one of those, which is Linux's rule too.
 *
 * The rtw_os_* functions at the end are the whole surface to the real system: rtw89_xnu.cpp in the kext, test/rtw89 on
 * the host. The rest is here and in rtw89_lnx.c, the same for both.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef RTW89_OS_H
#define RTW89_OS_H

#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>

/* ---- types ---- */
typedef uint8_t u8, __u8; typedef uint16_t u16, __u16; typedef uint32_t u32, __u32; typedef uint64_t u64;
typedef int8_t s8, __s8; typedef int16_t s16; typedef int32_t s32, __s32; typedef int64_t s64;
typedef u16 __le16, __be16, __sum16; typedef u32 __le32, __be32; typedef u64 __le64;
typedef u64 dma_addr_t; typedef s64 ktime_t; typedef unsigned int gfp_t;
#ifndef __cplusplus
#ifndef bool
#define bool _Bool
#define true 1
#define false 0
#endif
#endif
#ifndef NULL
#define NULL ((void *)0)
#endif
typedef __PTRDIFF_TYPE__ rtw_ssize_t;
#define ssize_t rtw_ssize_t

#define __packed __attribute__((packed))
#define __aligned(n) __attribute__((aligned(n)))
#define __maybe_unused __attribute__((unused))
#define __always_unused __attribute__((unused))
#define __must_check
#define __printf(a, b) __attribute__((format(printf, a, b)))
#define noinline_for_stack __attribute__((noinline))
#define noinline __attribute__((noinline))
#undef __always_inline
#define __always_inline inline __attribute__((always_inline))
#undef __counted_by
#define __counted_by(m)
#define __counted_by_le(m)
#define __nonstring
#define __rcu
#define __iomem
#define __user
#define __force
#define __acquires(x)
#define __releases(x)
#define __init
#define __exit
#define __ro_after_init
#define fallthrough __attribute__((fallthrough))
#define likely(x) __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)
#define barrier() __asm__ volatile("" ::: "memory")
#define mb() __sync_synchronize()
#define wmb() __sync_synchronize()
#define rmb() __sync_synchronize()
#define READ_ONCE(x) (*(const volatile __typeof__(x) *)&(x))
#define WRITE_ONCE(x, v) (*(volatile __typeof__(x) *)&(x) = (v))
#ifndef typeof
#define typeof __typeof__
#endif
#ifndef offsetof
#define offsetof(t, m) __builtin_offsetof(t, m)
#endif
#define sizeof_field(t, m) sizeof(((t *)0)->m)
#define offsetofend(t, m) (offsetof(t, m) + sizeof_field(t, m))
#define container_of(p, t, m) ((t *)((char *)(p) - offsetof(t, m)))
#define container_of_const(p, t, m) container_of(p, t, m)
#define typecheck(t, x) ({ t __tc1; __typeof__(x) __tc2; (void)(&__tc1 == &__tc2); 1; })
#define static_assert(c, ...) _Static_assert(c, "" __VA_ARGS__)
/* not _Static_assert: rtw89 also asks about members of constant tables, which only the optimizer can answer */
#define BUILD_BUG_ON(c) do { extern void rtw_build_bug(void) __attribute__((error("BUILD_BUG_ON"))); if (c) rtw_build_bug(); } while (0)
#define BUILD_BUG_ON_MSG(c, m) _Static_assert(!(c), m)
#define __stringify_1(x...) #x
#define __stringify(x...) __stringify_1(x)
#define EXPORT_SYMBOL(x)
#define EXPORT_SYMBOL_GPL(x)
#define MODULE_AUTHOR(x)
#define MODULE_DESCRIPTION(x)
#define MODULE_LICENSE(x)
#define MODULE_FIRMWARE(x)
#define MODULE_DEVICE_TABLE(t, x)
#define MODULE_PARM_DESC(n, x)
#define module_param_named(n, v, t, p)
#define THIS_MODULE NULL
#define KBUILD_MODNAME "rtw89"
#define __take_second_arg(__ignored, val, ...) val
#define IS_ENABLED(x) 0
#define IS_REACHABLE(x) 0
#define IS_ERR(p) ((uintptr_t)(p) >= (uintptr_t)-4095)
#define IS_ERR_OR_NULL(p) (!(p) || IS_ERR(p))
#define PTR_ERR(p) ((long)(p))
#define ERR_PTR(e) ((void *)(long)(e))

/* error numbers: only returned to our own code and printed */
#ifndef EPERM
enum { EPERM = 1, ENOENT = 2, ESRCH = 3, EIO = 5, E2BIG = 7, ENOEXEC = 8, EAGAIN = 11, ENOMEM = 12, EFAULT = 14, EBUSY = 16,
	EEXIST = 17, ENODEV = 19, EINVAL = 22, ENOSPC = 28, EPIPE = 32, ERANGE = 34, ENOSYS = 38, ENOLINK = 67,
	EPROTO = 71, EILSEQ = 84, EOPNOTSUPP = 95, ENETDOWN = 100, ENOBUFS = 105, ETIMEDOUT = 110, EINPROGRESS = 115,
	ENOKEY = 126, EADDRNOTAVAIL = 99, ECANCELED = 125, ENODATA = 61, EALREADY = 114, ENOTUNIQ = 76, ENOTCONN = 107,
	ENXIO = 6, EBADF = 9, EDOM = 33, EMSGSIZE = 90, ESTALE = 116 };
#endif
#define ENOTSUPP 524

/* ---- arithmetic ---- */
#define BITS_PER_LONG 64
#define BITS_PER_BYTE 8
#define BITS_PER_TYPE(t) (sizeof(t) * 8)
#define BIT(n) (1UL << (n))
#define BIT_ULL(n) (1ULL << (n))
#define GENMASK(h, l) ((~0UL << (l)) & (~0UL >> (63 - (h))))
#define GENMASK_ULL(h, l) GENMASK(h, l)
#define GENMASK_U32(h, l) ((u32)GENMASK(h, l))
#define U8_MAX ((u8)~0)
#define S8_MAX 127
#define S8_MIN (-128)
#define U16_MAX ((u16)~0)
#define S16_MAX 32767
#define S16_MIN (-32768)
#define U32_MAX ((u32)~0U)
#define S32_MAX 2147483647
#define S32_MIN (-S32_MAX - 1)
#define INT_MAX 2147483647
#define UINT_MAX (~0U)
#define ULONG_MAX (~0UL)
#define U64_MAX (~0ULL)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define __ALIGN_MASK(x, m) (((x) + (m)) & ~(m))
#define ALIGN(x, a) __ALIGN_MASK(x, (__typeof__(x))(a) - 1)
#define ALIGN_DOWN(x, a) ((x) & ~((__typeof__(x))(a) - 1))
#define IS_ALIGNED(x, a) (((x) & ((__typeof__(x))(a) - 1)) == 0)
#define PTR_ALIGN(p, a) ((__typeof__(p))ALIGN((uintptr_t)(p), (a)))
#define round_up(x, y) ((((x) - 1) | ((__typeof__(x))((y) - 1))) + 1)
#define round_down(x, y) ((x) & ~((__typeof__(x))((y) - 1)))
#define roundup(x, y) ({ __typeof__(y) __ry = (y); (((x) + (__ry - 1)) / __ry) * __ry; })
#define rounddown(x, y) ({ __typeof__(x) __rx = (x); __rx - (__rx % (y)); })
#define DIV_ROUND_UP(n, d) (((n) + (d) - 1) / (d))
#define DIV_ROUND_DOWN_ULL(n, d) ((u64)(n) / (d))
#define DIV_ROUND_UP_ULL(n, d) (((u64)(n) + (d) - 1) / (d))
#define DIV_ROUND_CLOSEST(x, d) ({ __typeof__(x) __dx = (x); __typeof__(d) __dd = (d); \
	(((__typeof__(x))-1) > 0 || ((__typeof__(d))-1) > 0 || (__dx > 0) == (__dd > 0)) ? \
	(__dx + __dd / 2) / __dd : (__dx - __dd / 2) / __dd; })
#define min(a, b) ({ __typeof__(a) __ma = (a); __typeof__(b) __mb = (b); __ma < __mb ? __ma : __mb; })
#define max(a, b) ({ __typeof__(a) __ma = (a); __typeof__(b) __mb = (b); __ma > __mb ? __ma : __mb; })
#define min_t(t, a, b) ({ t __ma = (a); t __mb = (b); __ma < __mb ? __ma : __mb; })
#define max_t(t, a, b) ({ t __ma = (a); t __mb = (b); __ma > __mb ? __ma : __mb; })
#define umin(a, b) min_t(u64, a, b)
#define umax(a, b) max_t(u64, a, b)
#define min3(a, b, c) min(min(a, b), c)
#define max3(a, b, c) max(max(a, b), c)
#define clamp(v, lo, hi) min_t(__typeof__(v), max_t(__typeof__(v), v, lo), hi)
#define clamp_t(t, v, lo, hi) min_t(t, max_t(t, v, lo), hi)
#define clamp_val(v, lo, hi) clamp_t(__typeof__(v), v, lo, hi)
#define swap(a, b) do { __typeof__(a) __sw = (a); (a) = (b); (b) = __sw; } while (0)
#define abs(x) ({ __typeof__(x) __ax = (x); __ax < 0 ? -__ax : __ax; })
#define lower_32_bits(n) ((u32)(n))
#define upper_32_bits(n) ((u32)((u64)(n) >> 32))
#define lower_16_bits(n) ((u16)(n))
#define upper_16_bits(n) ((u16)((u32)(n) >> 16))
#define struct_size(p, m, n) (sizeof(*(p)) + (size_t)(n) * sizeof((p)->m[0]))
#define struct_size_t(t, m, n) (sizeof(t) + (size_t)(n) * sizeof(((t *)0)->m[0]))
#define flex_array_size(p, m, n) ((size_t)(n) * sizeof((p)->m[0]))
#define DECLARE_FLEX_ARRAY(t, n) struct { struct { } __empty_##n; t n[]; }
#define array_size(a, b) ((size_t)(a) * (b))
static inline s32 sign_extend32(u32 v, int bit) { return (s32)(v << (31 - bit)) >> (31 - bit); }
static inline u64 div_u64(u64 n, u32 d) { return n / d; }
static inline s64 div_s64(s64 n, s32 d) { return n / d; }
static inline u64 div64_u64(u64 n, u64 d) { return n / d; }
static inline u64 div_u64_rem(u64 n, u32 d, u32 *r) { *r = (u32)(n % d); return n / d; }
#define do_div(n, d) ({ u32 __rem = (u32)((n) % (d)); (n) /= (d); __rem; })
static inline u64 roundup_u64(u64 x, u32 y) { return (x + y - 1) / y * y; }
#define hweight8(x) ((unsigned)__builtin_popcount((u8)(x)))
#define hweight16(x) ((unsigned)__builtin_popcount((u16)(x)))
#define hweight32(x) ((unsigned)__builtin_popcount((u32)(x)))
#define hweight64(x) ((unsigned)__builtin_popcountll((u64)(x)))
#define __ffs(x) ((unsigned long)__builtin_ctzl(x))
#define __fls(x) ((unsigned long)(63 - __builtin_clzl(x)))
#define ffs(x) __builtin_ffs(x)
static inline int fls(u32 x) { return x ? 32 - __builtin_clz(x) : 0; }
#define ilog2(x) (63 - __builtin_clzll((u64)(x)))

/* ---- bit fields ---- */
#define __bf_shf(m) (__builtin_ffsll(m) - 1)
#define FIELD_PREP(m, v) (((__typeof__(m))(v) << __bf_shf(m)) & (m))
#define FIELD_GET(m, r) ((__typeof__(m))(((r) & (m)) >> __bf_shf(m)))
#define FIELD_GET_SIGNED(m, r) sign_extend32((u32)FIELD_GET(m, r), __builtin_popcountll(m) - 1)
#define FIELD_MAX(m) ((__typeof__(m))((m) >> __bf_shf(m)))
#define FIELD_PREP_CONST(m, v) (((__typeof__(m))(v) * ((m) & -(m))) & (m))
#define FIELD_FIT(m, v) (!((((__typeof__(m))(v)) << __bf_shf(m)) & ~(m)))
#define field_get(m, r) ({ __typeof__(m) __fm = (m); (__typeof__(m))(((r) & __fm) >> (__builtin_ffsll(__fm) - 1)); })
#define field_prep(m, v) ({ __typeof__(m) __fm = (m); (((__typeof__(m))(v) << (__builtin_ffsll(__fm) - 1)) & __fm); })
#define cpu_to_le16(x) ((__le16)(x))
#define cpu_to_le32(x) ((__le32)(x))
#define cpu_to_le64(x) ((__le64)(x))
#define le16_to_cpu(x) ((u16)(x))
#define le32_to_cpu(x) ((u32)(x))
#define le64_to_cpu(x) ((u64)(x))
#define cpu_to_be16(x) ((__be16)__builtin_bswap16((u16)(x)))
#define cpu_to_be32(x) ((__be32)__builtin_bswap32((u32)(x)))
#define be16_to_cpu(x) __builtin_bswap16((u16)(x))
#define be32_to_cpu(x) __builtin_bswap32((u32)(x))
#ifndef htons
#define htons(x) cpu_to_be16(x)
#define ntohs(x) be16_to_cpu(x)
#endif
static inline u16 le16_to_cpup(const __le16 *p) { return *p; }
static inline u32 le32_to_cpup(const __le32 *p) { return *p; }
static inline void le16_add_cpu(__le16 *p, u16 v) { *p = (__le16)(*p + v); }
static inline void le32_add_cpu(__le32 *p, u32 v) { *p += v; }
struct rtw_una16 { u16 v; } __packed; struct rtw_una32 { u32 v; } __packed; struct rtw_una64 { u64 v; } __packed;
#define get_unaligned_le16(p) (((const struct rtw_una16 *)(p))->v)
#define get_unaligned_le32(p) (((const struct rtw_una32 *)(p))->v)
#define get_unaligned_le64(p) (((const struct rtw_una64 *)(p))->v)
#define put_unaligned_le16(x, p) ((void)(((struct rtw_una16 *)(p))->v = (u16)(x)))
#define put_unaligned_le32(x, p) ((void)(((struct rtw_una32 *)(p))->v = (u32)(x)))
static inline u16 get_unaligned_be16(const void *p) { return __builtin_bswap16(get_unaligned_le16(p)); }
static inline u32 get_unaligned_be32(const void *p) { return __builtin_bswap32(get_unaligned_le32(p)); }
/* TYPE_get_bits, TYPE_encode_bits, TYPE_replace_bits and TYPEp_replace_bits; the CPU is little endian */
#define RTW_BITS(n, t) \
static inline __attribute__((always_inline, unused)) t n##_get_bits(t v, u64 m) { return (t)((v & (t)m) >> __bf_shf(m)); } \
static inline __attribute__((always_inline, unused)) t n##_encode_bits(u64 v, u64 m) { return (t)((v << __bf_shf(m)) & m); } \
static inline __attribute__((always_inline, unused)) t n##_replace_bits(t o, u64 v, u64 m) { return (t)((o & ~m) | ((v << __bf_shf(m)) & m)); } \
static inline __attribute__((always_inline, unused)) void n##p_replace_bits(void *p, u64 v, u64 m) \
{ struct { t v; } __packed *q = p; q->v = (t)((q->v & ~m) | ((v << __bf_shf(m)) & m)); }
RTW_BITS(u8, u8) RTW_BITS(u16, u16) RTW_BITS(u32, u32) RTW_BITS(u64, u64)
RTW_BITS(le16, u16) RTW_BITS(le32, u32) RTW_BITS(le64, u64)

/* ---- bitmaps ---- */
#define BITS_TO_LONGS(n) DIV_ROUND_UP(n, 64)
#define BITS_TO_BYTES(n) DIV_ROUND_UP(n, 8)
#define DECLARE_BITMAP(name, n) unsigned long name[BITS_TO_LONGS(n)]
static inline void set_bit(long n, volatile unsigned long *p) { __sync_fetch_and_or(p + n / 64, 1UL << (n % 64)); }
static inline void clear_bit(long n, volatile unsigned long *p) { __sync_fetch_and_and(p + n / 64, ~(1UL << (n % 64))); }
static inline void change_bit(long n, volatile unsigned long *p) { __sync_fetch_and_xor(p + n / 64, 1UL << (n % 64)); }
static inline bool test_bit(long n, const volatile unsigned long *p) { return (p[n / 64] >> (n % 64)) & 1; }
static inline bool test_and_set_bit(long n, volatile unsigned long *p)
{ return (__sync_fetch_and_or(p + n / 64, 1UL << (n % 64)) >> (n % 64)) & 1; }
static inline bool test_and_clear_bit(long n, volatile unsigned long *p)
{ return (__sync_fetch_and_and(p + n / 64, ~(1UL << (n % 64))) >> (n % 64)) & 1; }
#define __set_bit set_bit
#define __clear_bit clear_bit
#define __test_and_set_bit test_and_set_bit
#define __test_and_clear_bit test_and_clear_bit
#define assign_bit(n, p, v) do { if (v) set_bit(n, p); else clear_bit(n, p); } while (0)
unsigned long find_next_bit(const unsigned long *p, unsigned long n, unsigned long from);	/* n when there is none */
unsigned long find_next_zero_bit(const unsigned long *p, unsigned long n, unsigned long from);
#define find_first_bit(p, n) find_next_bit(p, n, 0)
#define find_first_zero_bit(p, n) find_next_zero_bit(p, n, 0)
#define for_each_set_bit(b, p, n) for ((b) = find_next_bit(p, n, 0); (b) < (n); (b) = find_next_bit(p, n, (b) + 1))
#define bitmap_zero(p, n) memset(p, 0, BITS_TO_LONGS(n) * 8)
void bitmap_fill(unsigned long *p, unsigned int n);
#define bitmap_copy(d, s, n) memcpy(d, s, BITS_TO_LONGS(n) * 8)
void bitmap_or(unsigned long *d, const unsigned long *a, const unsigned long *b, unsigned int n);
unsigned int bitmap_weight(const unsigned long *p, unsigned int n);
#define bitmap_empty(p, n) (find_next_bit(p, n, 0) >= (n))
#define bitmap_full(p, n) (find_next_zero_bit(p, n, 0) >= (n))

/* ---- strings and memory ---- */
void *memcpy(void *d, const void *s, size_t n); void *memmove(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n); int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s); int strcmp(const char *a, const char *b);
int snprintf(char *b, size_t n, const char *f, ...) __printf(3, 4);
int vsnprintf(char *b, size_t n, const char *f, va_list ap);
int scnprintf(char *b, size_t n, const char *f, ...) __printf(3, 4);	/* returns what was written, never more */
#define strscpy(d, s, ...) ((void)snprintf(d, sizeof(d), "%s", s))
void *memchr_inv(const void *p, int c, size_t n);	/* the first byte that isn't C */
void sort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *),
	  void (*swp)(void *, void *, int));
static inline const char *str_on_off(bool v) { return v ? "on" : "off"; }
static inline const char *str_yes_no(bool v) { return v ? "yes" : "no"; }
static inline const char *str_enable_disable(bool v) { return v ? "enable" : "disable"; }
static inline const char *str_enabled_disabled(bool v) { return v ? "enabled" : "disabled"; }
#define GFP_KERNEL 0
#define GFP_ATOMIC 0
#define GFP_DMA32 0
#define __GFP_NOWARN 0
void *rtw_kzalloc(size_t n); void kfree(const void *p); void *kmemdup(const void *p, size_t n, gfp_t g);
#define kmalloc(n, g) rtw_kzalloc(n)
#define kzalloc(n, g) rtw_kzalloc(n)
#define vzalloc(n) rtw_kzalloc(n)
#define vmalloc(n) rtw_kzalloc(n)
#define vfree(p) kfree(p)
#define kvfree(p) kfree(p)
#define kcalloc(n, s, g) rtw_kzalloc((size_t)(n) * (s))
#define kmalloc_obj(x, ...) ((__typeof__(x) *)rtw_kzalloc(sizeof(x)))
#define kzalloc_obj(x, ...) ((__typeof__(x) *)rtw_kzalloc(sizeof(x)))
#define kzalloc_objs(x, n, ...) ((__typeof__(x) *)rtw_kzalloc(sizeof(x) * (size_t)(n)))
#define kzalloc_flex(x, m, n, ...) ((__typeof__(x) *)rtw_kzalloc(struct_size((__typeof__(x) *)0, m, n)))
#define kfree_rcu(p, m) kfree(p)	/* the card lock is held: there are no other readers */

/* ---- lists ---- */
struct list_head { struct list_head *next, *prev; };
#define LIST_HEAD_INIT(n) { &(n), &(n) }
#define LIST_HEAD(n) struct list_head n = LIST_HEAD_INIT(n)
static inline void INIT_LIST_HEAD(struct list_head *l) { l->next = l->prev = l; }
static inline void rtw_list_ins(struct list_head *n, struct list_head *p, struct list_head *x)
{ x->prev = n; n->next = x; n->prev = p; p->next = n; }
static inline void list_add(struct list_head *n, struct list_head *h) { rtw_list_ins(n, h, h->next); }
static inline void list_add_tail(struct list_head *n, struct list_head *h) { rtw_list_ins(n, h->prev, h); }
static inline void list_del(struct list_head *e) { e->next->prev = e->prev; e->prev->next = e->next; e->next = e->prev = NULL; }
static inline void list_del_init(struct list_head *e) { e->next->prev = e->prev; e->prev->next = e->next; INIT_LIST_HEAD(e); }
static inline void list_move_tail(struct list_head *e, struct list_head *h) { e->next->prev = e->prev; e->prev->next = e->next; list_add_tail(e, h); }
static inline bool list_empty(const struct list_head *h) { return h->next == h; }
static inline void list_splice_tail(struct list_head *l, struct list_head *h)
{ if (!list_empty(l)) { l->next->prev = h->prev; h->prev->next = l->next; l->prev->next = h; h->prev = l->prev; } }
#define list_entry(p, t, m) container_of(p, t, m)
#define list_first_entry(h, t, m) list_entry((h)->next, t, m)
#define list_last_entry(h, t, m) list_entry((h)->prev, t, m)
#define list_first_entry_or_null(h, t, m) (list_empty(h) ? NULL : list_first_entry(h, t, m))
#define list_next_entry(p, m) list_entry((p)->m.next, __typeof__(*(p)), m)
#define list_is_last(e, h) ((e)->next == (h))
#define list_for_each_safe(p, n, h) for (p = (h)->next, n = p->next; p != (h); p = n, n = p->next)
#define list_for_each_entry(p, h, m) \
	for (p = list_first_entry(h, __typeof__(*p), m); &p->m != (h); p = list_next_entry(p, m))
#define list_for_each_entry_safe(p, n, h, m) \
	for (p = list_first_entry(h, __typeof__(*p), m), n = list_next_entry(p, m); &p->m != (h); p = n, n = list_next_entry(n, m))
#define list_for_each_entry_rcu(p, h, m, ...) list_for_each_entry(p, h, m)

/* ---- locks: see the top ---- */
typedef struct { int unused; } spinlock_t; struct mutex { int unused; };
#define spin_lock_init(l) ((void)(l))
#define spin_lock(l) ((void)(l))
#define spin_unlock(l) ((void)(l))
#define spin_lock_bh(l) ((void)(l))
#define spin_unlock_bh(l) ((void)(l))
#define spin_lock_irq(l) ((void)(l))
#define spin_unlock_irq(l) ((void)(l))
#define spin_lock_irqsave(l, f) ((void)(l), (void)((f) = 0))
#define spin_unlock_irqrestore(l, f) ((void)(l), (void)(f))
#define local_bh_disable() ((void)0)
#define local_bh_enable() ((void)0)
#define scoped_guard(kind, ...) if (1)
#define rtw_guard(...) ((void)0)
#define guard(kind) rtw_guard
#define lockdep_assert_held(l) ((void)(l))
#define rcu_read_lock() ((void)0)
#define rcu_read_unlock() ((void)0)
#define rcu_dereference(p) (p)
#define rcu_dereference_bh(p) (p)
#define rcu_dereference_protected(p, c) (p)
#define rcu_dereference_check(p, c) (p)
#define rcu_access_pointer(p) (p)
#define rcu_assign_pointer(p, v) ((p) = (v))
#define RCU_INIT_POINTER(p, v) ((p) = (v))
#define synchronize_rcu() ((void)0)
struct rcu_head { int unused; };
typedef struct { int v; } atomic_t; typedef struct { s64 v; } atomic64_t; typedef struct { int v; } refcount_t;
#define atomic_read(a) READ_ONCE((a)->v)
#define atomic_set(a, x) WRITE_ONCE((a)->v, x)
#define atomic_inc(a) ((void)__sync_add_and_fetch(&(a)->v, 1))
#define atomic_dec(a) ((void)__sync_sub_and_fetch(&(a)->v, 1))
#define atomic_inc_return(a) __sync_add_and_fetch(&(a)->v, 1)
#define atomic64_inc_return(a) ((u64)__sync_add_and_fetch(&(a)->v, 1))
#define atomic64_set(a, x) WRITE_ONCE((a)->v, x)
#define atomic_cmpxchg(a, o, n) __sync_val_compare_and_swap(&(a)->v, o, n)
#define refcount_set(r, x) WRITE_ONCE((r)->v, x)
#define refcount_read(r) READ_ONCE((r)->v)
#define refcount_inc(r) ((void)__sync_add_and_fetch(&(r)->v, 1))
#define refcount_inc_not_zero(r) ((r)->v ? (__sync_add_and_fetch(&(r)->v, 1), true) : false)
#define refcount_dec_and_test(r) (__sync_sub_and_fetch(&(r)->v, 1) == 0)

/* ---- time ---- */
#define HZ 1000
#define NSEC_PER_USEC 1000L
#define NSEC_PER_MSEC 1000000L
#define NSEC_PER_SEC 1000000000L
#define USEC_PER_MSEC 1000L
#define USEC_PER_SEC 1000000L
#define MSEC_PER_SEC 1000L
#define jiffies ((unsigned long)(rtw_os_now_ns() / 1000000))
#define msecs_to_jiffies(m) ((unsigned long)(m))
#define usecs_to_jiffies(u) ((unsigned long)DIV_ROUND_UP((u64)(u), 1000))
#define jiffies_to_msecs(j) ((unsigned int)(j))
#define round_jiffies_relative(j) (j)
#define time_after(a, b) ((long)((b) - (a)) < 0)
#define time_before(a, b) time_after(b, a)
#define time_after_eq(a, b) ((long)((a) - (b)) >= 0)
#define time_is_before_jiffies(a) time_after(jiffies, a)
#define time_is_after_jiffies(a) time_before(jiffies, a)
#define ktime_get() ((ktime_t)rtw_os_now_ns())
#define ktime_get_boottime_ns() rtw_os_now_ns()
#define ktime_ms_delta(a, b) (((a) - (b)) / 1000000)
#define ktime_us_delta(a, b) (((a) - (b)) / 1000)
#define ktime_to_us(a) ((a) / 1000)
#define udelay(us) rtw_os_delay_us(us)
#define mdelay(ms) rtw_os_delay_us((ms) * 1000)
#define ndelay(ns) rtw_os_delay_us(1)
#define usleep_range(lo, hi) rtw_os_sleep_us(lo)
#define fsleep(us) rtw_os_sleep_us(us)
#define msleep(ms) rtw_os_sleep_us((u64)(ms) * 1000)
#define cond_resched() ((void)0)
#define might_sleep() ((void)0)
#define rtw_poll(op, val, cond, wait, us, timeout, before, args...) ({ \
	u64 __to = (timeout), __end = rtw_os_now_ns() + __to * 1000; \
	if ((before) && (us)) wait(us); \
	for (;;) { \
		(val) = op(args); if (cond) break; \
		if (__to && rtw_os_now_ns() > __end) { (val) = op(args); break; } \
		wait((us) ? (us) : 1); } \
	(cond) ? 0 : -ETIMEDOUT; })
#define read_poll_timeout(op, val, cond, us, timeout, before, args...) rtw_poll(op, val, cond, rtw_os_sleep_us, us, timeout, before, args)
#define read_poll_timeout_atomic(op, val, cond, us, timeout, before, args...) rtw_poll(op, val, cond, rtw_os_delay_us, us, timeout, before, args)

/* an exponentially weighted moving average: PREC fraction bits, a new value counts 1/WEIGHT (a power of two) */
#define DECLARE_EWMA(name, prec, weight) \
struct ewma_##name { unsigned long v; }; \
static inline __maybe_unused void ewma_##name##_init(struct ewma_##name *e) { e->v = 0; } \
static inline __maybe_unused unsigned long ewma_##name##_read(struct ewma_##name *e) { return e->v >> (prec); } \
static inline __maybe_unused void ewma_##name##_add(struct ewma_##name *e, unsigned long x) \
{ e->v = e->v ? (e->v * ((weight) - 1) + (x << (prec))) / (weight) : x << (prec); }

/* ---- waiting and work ---- */
struct completion { unsigned int done; };
static inline void init_completion(struct completion *c) { c->done = 0; }
#define reinit_completion(c) init_completion(c)
#define completion_done(c) ((c)->done != 0)
void complete(struct completion *c); void complete_all(struct completion *c);
unsigned long wait_for_completion_timeout(struct completion *c, unsigned long ms);	/* 0: timed out */
#define wait_for_completion(c) ((void)wait_for_completion_timeout(c, ~0UL))

struct work_struct; typedef void (*work_func_t)(struct work_struct *);
struct work_struct { struct list_head entry; work_func_t func; u64 due; u8 pending, wiphy; };
struct delayed_work { struct work_struct work; };
struct workqueue_struct { int unused; };
#define WQ_UNBOUND 0
#define WQ_HIGHPRI 0
#define WQ_BH 0
#define WQ_MEM_RECLAIM 0
#define WQ_PERCPU 0
struct workqueue_struct *alloc_workqueue(const char *name, unsigned flags, int max, ...);
#define destroy_workqueue(w) flush_workqueue(w)
void flush_workqueue(struct workqueue_struct *w);
#define INIT_WORK(w, f) rtw_work_init(w, (work_func_t)(f), 0)
#define INIT_DELAYED_WORK(w, f) rtw_work_init(&(w)->work, (work_func_t)(f), 0)
#define to_delayed_work(w) container_of(w, struct delayed_work, work)
void rtw_work_init(struct work_struct *w, work_func_t f, u8 wiphy);
bool rtw_work_queue(struct work_struct *w, unsigned long ms, bool again);	/* AGAIN: a pending one gets the new time */
bool rtw_work_cancel(struct work_struct *w, bool sync);
void rtw_work_flush(struct work_struct *w);
void rtw_works_forget(const void *mem, size_t size);
#define queue_work(q, w) ((void)(q), rtw_work_queue(w, 0, false))
#define schedule_work(w) rtw_work_queue(w, 0, false)
#define queue_delayed_work(q, w, ms) ((void)(q), rtw_work_queue(&(w)->work, ms, false))
#define mod_delayed_work(q, w, ms) ((void)(q), rtw_work_queue(&(w)->work, ms, true))
#define cancel_work_sync(w) rtw_work_cancel(w, true)
#define cancel_delayed_work(w) rtw_work_cancel(&(w)->work, false)
#define cancel_delayed_work_sync(w) rtw_work_cancel(&(w)->work, true)
#define flush_work(w) rtw_work_flush(w)
/* the threads that run them: called by the OS layer with the card lock held, each never returns until rtw_lnx_stop() */
void rtw_lnx_worker(int wiphy);
void rtw_lnx_stop(void);
void rtw_lnx_start(void);

/* ---- devices ---- */
struct device { void *drvdata; void *os; const char *name; };
struct net_device { int unused; };
struct pci_dev;
#define dev_name(d) ((d)->name ? (d)->name : "rtw89")
#define dev_get_drvdata(d) ((d)->drvdata)
#define dev_set_drvdata(d, p) ((void)((d)->drvdata = (p)))
#ifndef RTW_LOG_NAME				/* what the lines in the log begin with; the other chips on these sources have their own */
#define RTW_LOG_NAME "rtw89"
#endif
#define dev_err(d, f, a...) rtw_os_log(RTW_LOG_NAME ": " f, ##a)
#define dev_warn(d, f, a...) rtw_os_log(RTW_LOG_NAME ": " f, ##a)
#define dev_info(d, f, a...) rtw_os_log(RTW_LOG_NAME ": " f, ##a)
#define dev_info_once(d, f, a...) rtw_os_log(RTW_LOG_NAME ": " f, ##a)
#define dev_dbg(d, f, a...) ((void)0)
#define pr_err(f, a...) rtw_os_log(RTW_LOG_NAME ": " f, ##a)
#define print_hex_dump_bytes(a, b, c, d) ((void)0)
#define dump_stack() ((void)0)
#define WARN(c, f, a...) ({ bool __w = !!(c); if (__w) rtw_os_log(RTW_LOG_NAME ": warning at %s:%d: " f, __func__, __LINE__, ##a); __w; })
#define WARN_ON(c) WARN(c, "%s\n", #c)
#define WARN_ONCE(c, f, a...) ({ static bool __once; bool __w1 = !!(c); if (__w1 && !__once) { __once = true; WARN(1, f, ##a); } __w1; })
#define WARN_ON_ONCE(c) WARN_ONCE(c, "%s\n", #c)
#define devm_kzalloc(d, n, g) rtw_devm(d, NULL, n)
#define devm_kcalloc(d, n, s, g) rtw_devm(d, NULL, (size_t)(n) * (s))
#define devm_kmemdup(d, p, n, g) rtw_devm(d, p, n)
void *rtw_devm(struct device *d, const void *copy, size_t n);	/* freed by rtw_devm_free_all() after the driver is gone */
void devm_kfree(struct device *d, const void *p);
void rtw_devm_free_all(void);
struct firmware { size_t size; const u8 *data; };
int request_firmware(const struct firmware **fw, const char *name, struct device *d);
#define firmware_request_nowarn(fw, name, d) request_firmware(fw, name, d)
void release_firmware(const struct firmware *fw);
#define dev_coredumpv(d, p, n, g) vfree(p)
#define device_set_wakeup_enable(d, e) ((void)0)
#define get_random_u32() rtw_os_random()
struct dmi_system_id { const char *ident; void *driver_data; struct { int slot; const char *str; } matches[4]; int (*callback)(const struct dmi_system_id *); };
#define DMI_MATCH(a, b) { a, b }
#define DMI_EXACT_MATCH(a, b) { a, b }
enum { DMI_SYS_VENDOR = 1, DMI_PRODUCT_NAME, DMI_PRODUCT_FAMILY, DMI_PRODUCT_SKU, DMI_PRODUCT_VERSION, DMI_BOARD_VENDOR, DMI_BOARD_NAME, DMI_BIOS_VENDOR };
#define dmi_first_match(t) ((const struct dmi_system_id *)NULL)	/* the quirks known are for other chips' machines */

/* ---- Ethernet and IP ---- */
#define ETH_ALEN 6
#define ETH_P_IP 0x0800
#define ETH_P_IPV6 0x86dd
#define ETH_P_ARP 0x0806
#define ETH_P_PAE 0x888e
#define IPPROTO_UDP 17
#define IPPROTO_TCP 6
#define IPPROTO_ICMP 1
struct iphdr { u8 ihl:4, version:4; u8 tos; __be16 tot_len, id, frag_off; u8 ttl, protocol; __sum16 check; __be32 saddr, daddr; };
struct udphdr { __be16 source, dest, len; __sum16 check; };
#define ether_addr_copy(d, s) memcpy(d, s, 6)
#define ether_addr_equal(a, b) (memcmp(a, b, 6) == 0)
#define eth_zero_addr(a) memset(a, 0, 6)
#define eth_broadcast_addr(a) memset(a, 0xff, 6)
static inline bool is_zero_ether_addr(const u8 *a) { return !(a[0] | a[1] | a[2] | a[3] | a[4] | a[5]); }
static inline bool is_multicast_ether_addr(const u8 *a) { return a[0] & 1; }
static inline bool is_broadcast_ether_addr(const u8 *a) { return (a[0] & a[1] & a[2] & a[3] & a[4] & a[5]) == 0xff; }
void get_random_mask_addr(u8 *buf, const u8 *addr, const u8 *mask);

struct arphdr { __be16 ar_hrd, ar_pro; u8 ar_hln, ar_pln; __be16 ar_op; };
#define ARPHRD_ETHER 1
#define ARPOP_REPLY 2
static const u8 rfc1042_header[6] __maybe_unused = { 0xaa, 0xaa, 0x03, 0, 0, 0 };	/* LLC/SNAP, before the ethertype */
/* lights: led.h's empty versions are used, only the types are needed */
enum led_brightness { LED_OFF }; struct led_classdev { int unused; }; struct led_classdev_mc { int unused; }; struct mc_subled { int unused; };

/* ---- packet buffers ---- */
#define NET_SKB_PAD 64
struct sk_buff {
	struct sk_buff *next, *prev;
	u8 *data, *head, *end;
	unsigned int len;
	u32 priority;
	__be16 protocol;
	u16 network, transport;		/* offsets of the IP and UDP headers from head */
	u64 dma;			/* the bus address of head */
	void *os;			/* the OS layer's own */
	char cb[128] __aligned(8);
};
struct sk_buff_head { struct sk_buff *next, *prev; u32 qlen; spinlock_t lock; };
struct sk_buff *dev_alloc_skb(unsigned int n);		/* with some headroom, and DMA-able */
#define alloc_skb(n, g) dev_alloc_skb(n)
void kfree_skb(struct sk_buff *s);
#define dev_kfree_skb(s) kfree_skb(s)
#define dev_kfree_skb_any(s) kfree_skb(s)
struct sk_buff *skb_copy(const struct sk_buff *s, gfp_t g);
int pskb_expand_head(struct sk_buff *s, int head, int tail, gfp_t g);
#define skb_headroom(s) ((unsigned int)((s)->data - (s)->head))
#define skb_tailroom(s) ((unsigned int)((s)->end - ((s)->data + (s)->len)))
#define skb_tail_pointer(s) ((s)->data + (s)->len)
#define skb_reserve(s, n) ((void)((s)->data += (n)))
void *skb_put(struct sk_buff *s, unsigned int n); void *skb_push(struct sk_buff *s, unsigned int n);
static inline void *skb_pull(struct sk_buff *s, unsigned int n) { if (n > s->len) return NULL; s->len -= n; return s->data += n; }
static inline void skb_trim(struct sk_buff *s, unsigned int n) { if (s->len > n) s->len = n; }
#define skb_put_data(s, p, n) memcpy(skb_put(s, n), p, n)
#define skb_put_zero(s, n) memset(skb_put(s, n), 0, n)
#define skb_reset_mac_header(s) ((void)(s))
#define skb_get_queue_mapping(s) ((s)->priority)
static inline struct iphdr *ip_hdr(const struct sk_buff *s) { return (struct iphdr *)(void *)(s->head + s->network); }
static inline struct udphdr *udp_hdr(const struct sk_buff *s) { return (struct udphdr *)(void *)(s->head + s->transport); }
#define RTW_SKB(q) ((struct sk_buff *)(q))
static inline void skb_queue_head_init(struct sk_buff_head *q) { q->next = q->prev = RTW_SKB(q); q->qlen = 0; }
#define __skb_queue_head_init(q) skb_queue_head_init(q)
static inline void skb_queue_tail(struct sk_buff_head *q, struct sk_buff *s)
{ s->next = RTW_SKB(q); s->prev = q->prev; q->prev->next = s; q->prev = s; q->qlen++; }
#define __skb_queue_tail(q, s) skb_queue_tail(q, s)
static inline void skb_unlink(struct sk_buff *s, struct sk_buff_head *q)
{ s->next->prev = s->prev; s->prev->next = s->next; s->next = s->prev = NULL; q->qlen--; }
#define __skb_unlink(s, q) skb_unlink(s, q)
static inline struct sk_buff *skb_dequeue(struct sk_buff_head *q)
{ struct sk_buff *s = q->next; if (s == RTW_SKB(q)) return NULL; skb_unlink(s, q); return s; }
#define __skb_dequeue(q) skb_dequeue(q)
#define skb_peek(q) ((q)->next == RTW_SKB(q) ? NULL : (q)->next)
#define skb_queue_len(q) ((q)->qlen)
#define skb_queue_empty(q) ((q)->qlen == 0)
static inline void skb_queue_purge(struct sk_buff_head *q) { struct sk_buff *s; while ((s = skb_dequeue(q))) kfree_skb(s); }
static inline void rtw_skb_splice(struct sk_buff_head *l, struct sk_buff_head *h, struct sk_buff *after)
{ if (l->qlen) { struct sk_buff *n = after->next; l->next->prev = after; after->next = l->next; l->prev->next = n;
	n->prev = l->prev; h->qlen += l->qlen; skb_queue_head_init(l); } }
#define skb_queue_splice_init(l, h) rtw_skb_splice(l, h, RTW_SKB(h))
#define skb_queue_splice(l, h) rtw_skb_splice(l, h, RTW_SKB(h))
#define skb_queue_splice_tail_init(l, h) rtw_skb_splice(l, h, (h)->prev)
#define skb_queue_walk(q, s) for (s = (q)->next; s != RTW_SKB(q); s = s->next)
#define skb_queue_walk_safe(q, s, t) for (s = (q)->next, t = s->next; s != RTW_SKB(q); s = t, t = s->next)

/* ---- PCI and DMA ---- */
u32 rtw_os_cfg_read(void *os, int off, int size); void rtw_os_cfg_write(void *os, int off, int size, u32 v);
struct pci_dev { struct device dev; int irq; u16 vendor, device, subsystem_vendor, subsystem_device; void *os; };
struct pci_device_id { u32 vendor, device, subvendor, subdevice, class, class_mask; uintptr_t driver_data; };
#define PCI_ANY_ID (~0U)
#define PCI_DEVICE(v, d) .vendor = (v), .device = (d), .subvendor = PCI_ANY_ID, .subdevice = PCI_ANY_ID
#define PCI_VENDOR_ID_REALTEK 0x10ec
#define PCI_VENDOR_ID_INTEL 0x8086
#define PCI_VENDOR_ID_ASMEDIA 0x1b21
#define PCI_VENDOR_ID_SPACEMIT 0xffff	/* a RISC-V chip: a number no card has */
#define PCI_DEVICE_ID_SPACEMIT_K3 0xffff
typedef uintptr_t kernel_ulong_t;
struct pci_error_handlers { u32 (*error_detected)(struct pci_dev *, u32); u32 (*slot_reset)(struct pci_dev *); void (*resume)(struct pci_dev *); };
typedef u32 pci_channel_state_t; typedef u32 pci_ers_result_t;
#define PCI_ERS_RESULT_NEED_RESET 3
#define PCI_ERS_RESULT_RECOVERED 5
struct device;
struct dev_pm_ops { int (*suspend)(struct device *), (*resume)(struct device *); };
#define SIMPLE_DEV_PM_OPS(n, s, r) const struct dev_pm_ops n = { s, r }
struct pci_driver { const char *name; const struct pci_device_id *id_table; int (*probe)(struct pci_dev *, const struct pci_device_id *);
	void (*remove)(struct pci_dev *), (*shutdown)(struct pci_dev *); struct { const struct dev_pm_ops *pm; } driver; const struct pci_error_handlers *err_handler; };
#define module_pci_driver(d) const struct pci_driver *const rtw_pci_driver_##d = &(d)
#define pci_get_drvdata(p) ((p)->dev.drvdata)
#define pci_set_drvdata(p, v) ((void)((p)->dev.drvdata = (v)))
#define pci_name(p) dev_name(&(p)->dev)
/* the front end has the device open and its BAR mapped; config space goes through the OS layer */
#define pci_enable_device(p) 0
#define pci_disable_device(p) ((void)(p))
#define pci_set_master(p) ((void)(p))
#define pci_clear_master(p) ((void)(p))
#define pci_request_regions(p, n) 0
#define pci_release_regions(p) ((void)(p))
#define pci_resource_len(p, b) rtw_os_bar_len((p)->os)
#define pci_iomap(p, b, n) rtw_os_bar((p)->os)
#define pci_iounmap(p, m) ((void)(m))
#define pci_upstream_bridge(p) ((struct pci_dev *)NULL)	/* asked for the 8852A: "none" keeps it at 32-bit addresses, and rtw_os_dma_alloc() gives no others */
#define pci_enable_wake(p, s, e) 0
static inline int pci_read_config_byte(struct pci_dev *p, int o, u8 *v) { *v = (u8)rtw_os_cfg_read(p->os, o, 1); return 0; }
static inline int pci_read_config_word(struct pci_dev *p, int o, u16 *v) { *v = (u16)rtw_os_cfg_read(p->os, o, 2); return 0; }
#define PCIBIOS_SUCCESSFUL 0
#define PCI_COMMAND 4
#define PCI_COMMAND_INTX_DISABLE 0x400
#define PCI_EXP_DEVCAP2 36
#define PCI_EXP_LNKCTL 16
#define PCI_EXP_LNKSTA 18
#define PCI_EXP_LNKSTA_CLS 0x000f
#define PCI_EXP_LNKCTL_ASPM_L1 0x0002
#define PCI_EXP_LNKCTL_CLKREQ_EN 0x0100
#define PCI_EXP_DEVCTL2 40
#define PCI_EXP_DEVCTL2_LTR_EN 0x0400
#define PCI_EXP_DEVCTL2_COMP_TMOUT_DIS 0x0010
#define PCI_EXT_CAP_ID_L1SS 0x1e
#define PCI_EXT_CAP_ID_ERR 1
#define PCI_L1SS_CTL1 8
#define PCI_L1SS_CTL1_L1SS_MASK 0x0f
#define PCI_D3hot 3
#define PCI_IRQ_MSI 1
#define PCI_IRQ_INTX 2
static inline int pci_read_config_dword(struct pci_dev *p, int o, u32 *v) { *v = rtw_os_cfg_read(p->os, o, 4); return 0; }
static inline int pci_write_config_byte(struct pci_dev *p, int o, u8 v) { rtw_os_cfg_write(p->os, o, 1, v); return 0; }
static inline int pci_write_config_dword(struct pci_dev *p, int o, u32 v) { rtw_os_cfg_write(p->os, o, 4, v); return 0; }
int pcie_capability_read_word(struct pci_dev *p, int off, u16 *v);
int pcie_capability_set_word(struct pci_dev *p, int off, u16 set);
int pcie_capability_clear_word(struct pci_dev *p, int off, u16 clr);
int pci_find_ext_capability(struct pci_dev *p, int id);
/* one MSI vector. The hard handler and then the thread run in the OS layer's interrupt thread, card lock held */
typedef int irqreturn_t; typedef irqreturn_t (*irq_handler_t)(int, void *);
enum { IRQ_NONE, IRQ_HANDLED, IRQ_WAKE_THREAD };
#define IRQF_SHARED 0
#define pci_alloc_irq_vectors(p, lo, hi, f) 1
#define pci_free_irq_vectors(p) ((void)(p))
int devm_request_threaded_irq(struct device *d, int irq, irq_handler_t h, irq_handler_t t, unsigned long f, const char *n, void *arg);
void devm_free_irq(struct device *d, int irq, void *arg);
#define synchronize_irq(i) ((void)(i))
/* (rtw_lnx_interrupt() is in rtw89_sta.h, for the OS layer) */
enum dma_data_direction { DMA_BIDIRECTIONAL, DMA_TO_DEVICE, DMA_FROM_DEVICE };
#define DMA_BIT_MASK(n) ((n) == 64 ? ~0ULL : (1ULL << (n)) - 1)
#define dma_set_mask_and_coherent(d, m) 0	/* everything the OS layer hands out lies below 4 GB */
void *dma_alloc_coherent(struct device *d, size_t n, dma_addr_t *a, gfp_t g);
void dma_free_coherent(struct device *d, size_t n, void *p, dma_addr_t a);
dma_addr_t dma_map_single(struct device *d, void *p, size_t n, enum dma_data_direction dir);	/* p: inside an sk_buff */
#define dma_unmap_single(d, a, n, dir) ((void)(a))
#define dma_mapping_error(d, a) ((a) == 0)
#define dma_sync_single_for_cpu(d, a, n, dir) rmb()
#define dma_sync_single_for_device(d, a, n, dir) wmb()
#ifdef RTW_HOST_MMIO				/* the host tests: a made-up card behind the registers */
u32 host_mmio_read(const volatile void *a, int size); void host_mmio_write(volatile void *a, int size, u32 v);
#define readb(a) ((u8)host_mmio_read(a, 1))
#define readw(a) ((u16)host_mmio_read(a, 2))
#define readl(a) host_mmio_read(a, 4)
#define writeb(v, a) host_mmio_write(a, 1, v)
#define writew(v, a) host_mmio_write(a, 2, v)
#define writel(v, a) host_mmio_write(a, 4, v)
#else
#define readb(a) (*(const volatile u8 *)(a))
#define readw(a) (*(const volatile u16 *)(a))
#define readl(a) (*(const volatile u32 *)(a))
#define writeb(v, a) ((void)(*(volatile u8 *)(a) = (v)))
#define writew(v, a) ((void)(*(volatile u16 *)(a) = (v)))
#define writel(v, a) ((void)(*(volatile u32 *)(a) = (v)))
#endif
#define NAPI_POLL_WEIGHT 64
struct napi_struct { int (*poll)(struct napi_struct *, int); struct list_head entry; u8 on, scheduled, running; };
#define netif_napi_add(dev, n, p) rtw_napi_add(n, p)
#define netif_napi_del(n) ((void)(n))
#define alloc_netdev_dummy(n) kzalloc_obj(struct net_device)
#define free_netdev(d) kfree(d)
void rtw_napi_add(struct napi_struct *n, int (*poll)(struct napi_struct *, int)); void rtw_napi_forget(void);
bool napi_schedule(struct napi_struct *n); void napi_enable(struct napi_struct *n); void napi_disable(struct napi_struct *n);
void napi_synchronize(struct napi_struct *n); bool napi_complete_done(struct napi_struct *n, int work);
#define napi_is_scheduled(n) ((n)->scheduled)

/* ---- the real system: rtw89_xnu.cpp, or test/rtw89 ---- */
void rtw_os_lock(void); void rtw_os_unlock(void);
void rtw_os_log(const char *f, ...) __printf(1, 2);
void *rtw_os_alloc(size_t n); void rtw_os_free(void *p, size_t n);
u64 rtw_os_now_ns(void); u32 rtw_os_random(void);
bool rtw_os_machine(u8 *out, size_t n);			/* up to 32 bytes that are always the same on this machine and name it to nobody */
void rtw_os_delay_us(u32 us);				/* keeps the card lock */
void rtw_os_sleep_us(u64 us);				/* gives it up meanwhile */
int rtw_os_wait(void *chan, u64 ns);			/* the same, until rtw_os_wake(chan); 0, or non-zero after ns */
void rtw_os_wake(void *chan);
void *rtw_os_self(void);				/* the calling thread */
void *rtw_os_dma_alloc(size_t n, u64 *bus, void **handle); void rtw_os_dma_free(void *handle);	/* zeroed, page aligned */
void *rtw_os_bar(void *os); size_t rtw_os_bar_len(void *os);
int rtw_os_firmware(const char *name, const u8 **p, size_t *n);
void rtw_os_kick(void);					/* run rtw_lnx_interrupt() soon */
void rtw_os_bus_master(void *os, bool on);
#endif
