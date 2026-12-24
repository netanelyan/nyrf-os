/* The few pieces of the Linux kernel's vocabulary that the rtw89 code is
 * written in, so that the functions ported from it read as they do there.
 *
 * The rest of this directory is a port of Linux's rtw89 driver (see
 * rtw89.h for which parts, from which release). Most of its functions are
 * kept as Realtek wrote them - the register sequences above all, which are
 * the one thing nobody here can check against the chip - and this header
 * is what lets them compile unchanged: the fixed-width types, the bit-field
 * helpers, the delays and the bounded polls, the log lines, and a small
 * socket buffer for the firmware's command packets.
 *
 * Two things differ from Linux on purpose. Every poll has a bound even
 * where Linux passes none (read_poll_timeout with a timeout of 0 waits for
 * ever there; here it gives up after a second and says so). And the delays
 * never spin with interrupts closed: a short one spins with them open, a
 * long one sleeps, since all of this runs in a kernel task of its own.
 *
 * Original code: Copyright(c) 2019-2024 Realtek Corporation, dual-licensed
 * GPL-2.0 OR BSD-3-Clause; used here under the BSD-3-Clause terms, whose
 * text is in rtw89.h. This file itself is nyrf's. */
#ifndef NYRF_RTW89_COMPAT_H
#define NYRF_RTW89_COMPAT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Linux builds this code without -Wextra; these are the warnings its
 * idioms raise here (partial initialisers above all), off for the
 * driver's files alone. */
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Waddress-of-packed-member"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"

/* -- types ---------------------------------------------------------------------------- */

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef unsigned long long u64; /* as Linux has it, for its %llx */
typedef int8_t   s8;
typedef int16_t  s16;
typedef int32_t  s32;
typedef long long s64;

/* x86 is little endian, and so is the chip: these only document. */
typedef uint16_t __le16;
typedef uint32_t __le32;
typedef uint64_t __le64;
typedef uint16_t __be16;
typedef uint32_t __be32;
typedef uint64_t dma_addr_t;

#define cpu_to_le16(x) ((u16)(x))
#define cpu_to_le32(x) ((u32)(x))
#define le16_to_cpu(x) ((u16)(x))
#define le32_to_cpu(x) ((u32)(x))

#define typeof         __typeof__
#define __packed       __attribute__((packed))
#define __aligned(x)   __attribute__((aligned(x)))
#ifndef __always_inline /* (glibc's headers have one, for the host test) */
#define __always_inline inline __attribute__((always_inline))
#endif
#define __maybe_unused __attribute__((unused))
#define fallthrough    __attribute__((fallthrough))
#define likely(x)      __builtin_expect(!!(x), 1)
#define unlikely(x)    __builtin_expect(!!(x), 0)

/* -- errors, as Linux numbers them ------------------------------------------------------- */

#define EPERM      1
#define ENOENT     2
#define EIO        5
#define EAGAIN     11
#define ENOMEM     12
#define EFAULT     14
#define EBUSY      16
#define ENODEV     19
#define EINVAL     22
#define ENOSPC     28
#define ERANGE     34
#define EOPNOTSUPP 95
#define ETIMEDOUT  110

/* -- bits and fields ------------------------------------------------------------------- */

#ifdef _WIN32
/* The host test on Windows, where long is 32 bits: Linux's 64-bit masks */
#define BIT(n)           (1ULL << (n))
#define GENMASK(h, l)    (((~0ULL) << (l)) & (~0ULL >> (63 - (h))))
#else
#define BIT(n)           (1UL << (n))
#define GENMASK(h, l)    (((~0UL) << (l)) & (~0UL >> (63 - (h))))
#endif
#define BIT_ULL(n)       (1ULL << (n))
#define GENMASK_ULL(h, l) (((~0ULL) << (l)) & (~0ULL >> (63 - (h))))
#define BITS_PER_LONG    (8 * (int)sizeof(unsigned long))
#define BITS_TO_LONGS(n) (((n) + BITS_PER_LONG - 1) / BITS_PER_LONG)

/* The shift of a mask's lowest set bit. A mask of 0 is a bug in the
 * caller; it is treated as shift 0 so that nothing faults. */
#define __bf_shf(mask) ((mask) ? __builtin_ctzll((u64)(mask)) : 0)

#define FIELD_PREP(mask, val) ((((u64)(val)) << __bf_shf(mask)) & (u64)(mask))
#define FIELD_GET(mask, reg)  ((((u64)(reg)) & (u64)(mask)) >> __bf_shf(mask))

#define u8_encode_bits(v, f)  ((u8)FIELD_PREP(f, v))
#define u16_encode_bits(v, f) ((u16)FIELD_PREP(f, v))
#define u32_encode_bits(v, f) ((u32)FIELD_PREP(f, v))
#define u8_get_bits(v, f)     ((u8)FIELD_GET(f, v))
#define u16_get_bits(v, f)    ((u16)FIELD_GET(f, v))
#define u32_get_bits(v, f)    ((u32)FIELD_GET(f, v))
#define u8_replace_bits(old, v, f)  ((u8)(((old) & ~(f)) | u8_encode_bits(v, f)))
#define u16_replace_bits(old, v, f) ((u16)(((old) & ~(f)) | u16_encode_bits(v, f)))
#define u32_replace_bits(old, v, f) ((u32)(((old) & ~(f)) | u32_encode_bits(v, f)))
#define u8p_replace_bits(p, v, f)   (*(p) = u8_replace_bits(*(p), v, f))
#define u16p_replace_bits(p, v, f)  (*(p) = u16_replace_bits(*(p), v, f))
#define u32p_replace_bits(p, v, f)  (*(p) = u32_replace_bits(*(p), v, f))

#define le16_encode_bits(v, f)      u16_encode_bits(v, f)
#define le32_encode_bits(v, f)      u32_encode_bits(v, f)
#define le16_get_bits(v, f)         u16_get_bits(v, f)
#define le32_get_bits(v, f)         u32_get_bits(v, f)
#define le32p_replace_bits(p, v, f) u32p_replace_bits(p, v, f)
#define le16p_replace_bits(p, v, f) u16p_replace_bits(p, v, f)

#define upper_32_bits(n) ((u32)(((u64)(n)) >> 32))
#define lower_32_bits(n) ((u32)(n))

static inline s32 sign_extend32(u32 value, int index)
{
    const u8 shift = (u8)(31 - index);
    return (s32)(value << shift) >> shift;
}

static inline unsigned int hweight8(u32 w) { return (unsigned int)__builtin_popcount(w & 0xff); }
static inline unsigned int hweight16(u32 w) { return (unsigned int)__builtin_popcount(w & 0xffff); }
static inline unsigned int hweight32(u32 w) { return (unsigned int)__builtin_popcount(w); }
/* The lowest set bit's index; undefined for 0 in Linux, 0 here. */
static inline unsigned long __ffs(unsigned long w) { return w ? (unsigned long)__builtin_ctzl(w) : 0; }
static inline int fls(u32 x) { return x ? 32 - __builtin_clz(x) : 0; }

/* A one-word bitmap is all this driver needs (flags, ports, MAC ids). */
#define DECLARE_BITMAP(name, bits) unsigned long name[BITS_TO_LONGS(bits)]
static inline int test_bit(unsigned int nr, const unsigned long *addr)
{
    return (int)((addr[nr / BITS_PER_LONG] >> (nr % BITS_PER_LONG)) & 1UL);
}
static inline void set_bit(unsigned int nr, unsigned long *addr)
{
    addr[nr / BITS_PER_LONG] |= 1UL << (nr % BITS_PER_LONG);
}
static inline void clear_bit(unsigned int nr, unsigned long *addr)
{
    addr[nr / BITS_PER_LONG] &= ~(1UL << (nr % BITS_PER_LONG));
}
static inline unsigned long find_first_zero_bit(const unsigned long *addr, unsigned long size)
{
    for (unsigned long i = 0; i < size; i++) {
        if (!test_bit((unsigned int)i, addr)) {
            return i;
        }
    }
    return size;
}
static inline void bitmap_zero(unsigned long *dst, unsigned int nbits)
{
    for (unsigned int i = 0; i < BITS_TO_LONGS(nbits); i++) {
        dst[i] = 0;
    }
}

/* -- arithmetic ----------------------------------------------------------------------- */

#define U8_MAX  ((u8)~0U)
#define S8_MAX  ((s8)(U8_MAX >> 1))
#define S8_MIN  ((s8)(-S8_MAX - 1))
#define U16_MAX ((u16)~0U)
#define S16_MAX ((s16)(U16_MAX >> 1))
#define S16_MIN ((s16)(-S16_MAX - 1))
#define U32_MAX ((u32)~0U)
#define S32_MAX ((s32)(U32_MAX >> 1))
#define S32_MIN ((s32)(-S32_MAX - 1))

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define min(a, b) ({ __typeof__(a) _a = (a); __typeof__(b) _b = (b); _a < _b ? _a : _b; })
#define max(a, b) ({ __typeof__(a) _a = (a); __typeof__(b) _b = (b); _a > _b ? _a : _b; })
#define min3(a, b, c) min(min(a, b), c)
#define max3(a, b, c) max(max(a, b), c)
#define min_t(t, a, b) ({ t _a = (t)(a); t _b = (t)(b); _a < _b ? _a : _b; })
#define max_t(t, a, b) ({ t _a = (t)(a); t _b = (t)(b); _a > _b ? _a : _b; })
#define clamp(v, lo, hi) min(max(v, lo), hi)
#define clamp_t(t, v, lo, hi) min_t(t, max_t(t, v, lo), hi)
#define abs(x) ({ __typeof__(x) _x = (x); _x < 0 ? -_x : _x; })
#define swap(a, b) do { __typeof__(a) _t = (a); (a) = (b); (b) = _t; } while (0)
#define DIV_ROUND_UP(n, d) (((n) + (d) - 1) / (d))
#define DIV_ROUND_CLOSEST(x, d) ({ __typeof__(x) _x = (x); __typeof__(d) _d = (d); \
        (((_x) > 0) == ((_d) > 0)) ? (((_x) + ((_d) / 2)) / (_d)) : (((_x) - ((_d) / 2)) / (_d)); })
#define struct_size(p, member, n) (sizeof(*(p)) + (size_t)(n) * sizeof((p)->member[0]))
#define BUILD_BUG_ON(c) ((void)sizeof(char[1 - 2 * !!(c)]))
#define static_assert(expr, ...) _Static_assert(expr, "" __VA_ARGS__)

/* -- addresses ------------------------------------------------------------------------ */

#define ETH_ALEN 6
static inline void ether_addr_copy(u8 *dst, const u8 *src)
{
    for (int i = 0; i < ETH_ALEN; i++) {
        dst[i] = src[i];
    }
}
static inline bool ether_addr_equal(const u8 *a, const u8 *b)
{
    for (int i = 0; i < ETH_ALEN; i++) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}
static inline bool is_zero_ether_addr(const u8 *a)
{
    return (a[0] | a[1] | a[2] | a[3] | a[4] | a[5]) == 0;
}
static inline bool is_multicast_ether_addr(const u8 *a)
{
    return (a[0] & 1) != 0;
}
static inline bool is_broadcast_ether_addr(const u8 *a)
{
    return (a[0] & a[1] & a[2] & a[3] & a[4] & a[5]) == 0xff;
}
static inline bool is_valid_ether_addr(const u8 *a)
{
    return !is_multicast_ether_addr(a) && !is_zero_ether_addr(a);
}

/* -- memory --------------------------------------------------------------------------- */

#define GFP_KERNEL 0
#define GFP_ATOMIC 0
void *rtw89_kmalloc(size_t size, int zero);
void  rtw89_kfree(const void *p);
#define kmalloc(size, gfp)    rtw89_kmalloc(size, 0)
#define kzalloc(size, gfp)    rtw89_kmalloc(size, 1)
#define kcalloc(n, size, gfp) rtw89_kmalloc((size_t)(n) * (size), 1)
#define kfree(p)              rtw89_kfree(p)

void *memset(void *dest, int value, size_t count);
void *memcpy(void *dest, const void *src, size_t count);
void *memmove(void *dest, const void *src, size_t count);
int   memcmp(const void *a, const void *b, size_t count);

/* -- time ----------------------------------------------------------------------------- */

/* Microseconds since boot, from the kernel's clock. */
u64  rtw89_now_us(void);
/* Spins with interrupts open: for waits of a few hundred microseconds. */
void rtw89_udelay(u32 us);
/* Sleeps, to the next millisecond tick or beyond. */
void rtw89_msleep(u32 ms);
/* Linux's fsleep: spins when it is short, sleeps when it is not. */
void rtw89_fsleep(u32 us);

#define udelay(us)              rtw89_udelay(us)
#define ndelay(ns)              rtw89_udelay(1)
#define mdelay(ms)              rtw89_fsleep((u32)(ms) * 1000)
#define msleep(ms)              rtw89_msleep(ms)
#define fsleep(us)              rtw89_fsleep(us)
#define usleep_range(lo, hi)    rtw89_fsleep(lo)
#define cpu_relax()             __asm__ __volatile__("pause")

/* Every poll in this driver ends: a timeout of 0, which in Linux would
 * wait for ever, is a second here. The value is read once more at the end,
 * as Linux does, so a condition that came true during the last sleep is
 * not reported as a timeout. 0 or -ETIMEDOUT, as there. */
#define RTW89_POLL_FOREVER_US 1000000

#define read_poll_timeout(op, val, cond, sleep_us, timeout_us, sleep_before_read, args...) \
    ({                                                                                    \
        const u64 __timeout = (timeout_us) ? (u64)(timeout_us) : RTW89_POLL_FOREVER_US;  \
        const u64 __until   = rtw89_now_us() + __timeout;                                 \
        const u32 __sleep   = (u32)(sleep_us);                                            \
        int       __ret     = 0;                                                          \
        if ((sleep_before_read) && __sleep) {                                             \
            rtw89_fsleep(__sleep);                                                        \
        }                                                                                 \
        for (;;) {                                                                        \
            (val) = op(args);                                                             \
            if (cond) {                                                                   \
                break;                                                                    \
            }                                                                             \
            if (rtw89_now_us() > __until) {                                               \
                (val)  = op(args);                                                        \
                __ret = (cond) ? 0 : -ETIMEDOUT;                                          \
                break;                                                                    \
            }                                                                             \
            if (__sleep) {                                                                \
                rtw89_fsleep(__sleep);                                                    \
            } else {                                                                      \
                cpu_relax();                                                              \
            }                                                                             \
        }                                                                                 \
        __ret;                                                                            \
    })

/* In Linux the atomic one may not sleep; here nothing is atomic, so it is
 * the same poll, spinning for its short steps either way. */
#define read_poll_timeout_atomic(op, val, cond, delay_us, timeout_us, delay_before_read, args...) \
    read_poll_timeout(op, val, cond, delay_us, timeout_us, delay_before_read, args)

/* -- logging -------------------------------------------------------------------------- */

void klog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* What rtw89_debug() prints: RTW89_DBG_* bits, none unless `wifihw debug`
 * asks. The debug lines are Realtek's own, kept for that. */
extern u32 rtw89_debug_mask;

#define rtw89_info(rtwdev, fmt, ...) klog("[rtw89] " fmt, ##__VA_ARGS__)
#define rtw89_warn(rtwdev, fmt, ...) klog("[rtw89] warning: " fmt, ##__VA_ARGS__)
#define rtw89_err(rtwdev, fmt, ...)  klog("[rtw89] error: " fmt, ##__VA_ARGS__)
#define rtw89_debug(rtwdev, mask, fmt, ...)                 \
    do {                                                    \
        if (unlikely(rtw89_debug_mask & (u32)(mask))) {     \
            klog("[rtw89] " fmt, ##__VA_ARGS__);            \
        }                                                   \
    } while (0)
#define rtw89_debug_is_enabled(rtwdev, mask) ((rtw89_debug_mask & (u32)(mask)) != 0)
#define rtw89_hex_dump(rtwdev, mask, prefix, buf, len) \
    do {                                               \
        (void)(prefix), (void)(buf), (void)(len);      \
    } while (0)

#define WARN(cond, fmt, ...)                                              \
    ({                                                                    \
        const int __w = !!(cond);                                         \
        if (unlikely(__w)) {                                              \
            klog("[rtw89] unexpected: " fmt "\n", ##__VA_ARGS__);         \
        }                                                                 \
        __w;                                                              \
    })
#define WARN_ON(cond)              WARN(cond, "%s:%d", __FILE__, __LINE__)
#define WARN_ONCE(cond, fmt, ...)  WARN(cond, fmt, ##__VA_ARGS__)
#define WARN_ON_ONCE(cond)         WARN_ON(cond)

/* -- an exponentially weighted moving average ------------------------------------------ */

/* Linux's DECLARE_EWMA(thermal, 4, 4): four bits of fraction, each new
 * sample weighing a quarter. */
struct ewma_thermal {
    unsigned long internal;
};
static inline void ewma_thermal_init(struct ewma_thermal *e)
{
    e->internal = 0;
}
static inline unsigned long ewma_thermal_read(struct ewma_thermal *e)
{
    return e->internal >> 4;
}
static inline void ewma_thermal_add(struct ewma_thermal *e, unsigned long val)
{
    unsigned long internal = e->internal;

    e->internal = internal ? (((internal << 2) - internal) + (val << 4)) >> 2 : (val << 4);
}

/* Nanoseconds since boot, for the calibrations' timing lines. */
u64 rtw89_now_ns(void);
#define ktime_get_ns() rtw89_now_ns()

/* -- a socket buffer, for the firmware's commands --------------------------------------- */

/* Only what the command builders use: a buffer with room in front for the
 * headers that are pushed onto it last. */
struct sk_buff {
    u8 *head;
    u8 *data;
    u32 len;
    u32 size; /* of the buffer from head */
    u8  cb[48];
};

struct sk_buff *dev_alloc_skb(u32 size);
void            dev_kfree_skb_any(struct sk_buff *skb);
#define dev_kfree_skb(skb) dev_kfree_skb_any(skb)
void *skb_put(struct sk_buff *skb, u32 len);
void *skb_push(struct sk_buff *skb, u32 len);
void *skb_pull(struct sk_buff *skb, u32 len);
void  skb_reserve(struct sk_buff *skb, u32 len);
void  skb_trim(struct sk_buff *skb, u32 len);

static inline void *skb_put_data(struct sk_buff *skb, const void *data, u32 len)
{
    void *p = skb_put(skb, len);
    memcpy(p, data, len);
    return p;
}

static inline void *skb_put_zero(struct sk_buff *skb, u32 len)
{
    void *p = skb_put(skb, len);
    memset(p, 0, len);
    return p;
}

#endif /* NYRF_RTW89_COMPAT_H */
