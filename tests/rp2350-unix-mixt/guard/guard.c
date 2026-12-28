/*
 * guard.c - an app that misbehaves on purpose, one way per argument, to test
 * that the OS ends the app and goes on (docs/TLB-SMMU-MIXT.md), and that
 * unusual but legal accesses work:
 *
 *   atomic   two threads add to a global with sys_atomic_add
 *   thread   as atomic, but the second thread must start (exit 2 if not)
 *   heap     malloc, calloc, realloc (the heap grows), free; an atexit
 *            function writes GUARD.AX
 *   mem      byte, halfword and misaligned accesses in the 256 MB window,
 *            in the globals (PSRAM or SRAM) and on the stack
 *   wild     writes to an address of the window it never mapped
 *   bus      reads an address with nothing behind it
 *   ill      runs an illegal instruction
 *   over     recurses until its stack is used up
 *   tover    its second thread does, the first one sleeps
 *   tfault   its second thread faults while the first one sleeps
 *   spin     loops for ever, and never asks if it should stop
 *   tspin    its second thread does, the first one waits for it
 *   sleep    sleeps for ever, and never asks if it should stop
 *   spjump   moves its stack pointer 64 KB down, below its stack, and loops
 *            (user mode: a frame that jumps over the guard)
 *   amo W    an atomic add (RISC-V: amoadd.w) on W: g its global, h its heap,
 *            s its stack, c its global right after a system call; exit 0
 *            if it added
 *   spblk    moves its stack pointer to 40 bytes above the start of a block
 *            of its heap, and loops: a switch must not save the thread's
 *            registers below the block with privilege (ARM, user mode)
 *
 * and, for user mode (exec -u), what an app without privilege must not do
 * (ADDR: hexadecimal, an address that is not the app's):
 *
 *   peek ADDR   reads it          poke ADDR   writes to it
 *   osread ADDR, osvread ADDR, osadd ADDR     has the OS write to it
 *   oswrite ADDR                              has the OS read it
 *   osfile ADDR   the same, 1 KB: straight to the card (also without user mode)
 *   svc ADDR    an svc instruction of its own (ARM)
 *   ecall ADDR  asks for the OS's own thread switch, reads mstatus (RISC-V)
 *   priv ADDR   tries to get privilege, then writes to it
 *   sp ADDR     calls the OS with its stack pointer there
 *
 * Exit code: 0 (atomic, mem: the number of wrong results); the others do
 * not return.
 */
#include <unix.h>

UNIX_APP_NEEDS (.stack = 4096, .thread_stack = 2048);

static volatile uint32_t g_count;
static volatile uint8_t  g_bytes[64];
static int               g_bad;

#define ADDS 20000u

static int
adder (void* arg)
{
  (void)arg;
  for (uint32_t i = 0u; i < ADDS; ++i)
    (void)sys_atomic_add (&g_count, 1u);
  return 0;
}

static void
expect (const char* where, uint32_t got, uint32_t want)
{
  if (got == want)
    return;
  g_bad++;
  printf ("guard: %s: got 0x%x, not 0x%x\n", where, (unsigned)got, (unsigned)want);
}

/* What a plain C program does with bytes at any address. */
static void
bytes_at (const char* where, volatile uint8_t* p)
{
  for (uint32_t i = 0u; i < 16u; ++i)
    p[i] = (uint8_t)(0xF0u + i);
  expect (where, p[1], 0xF1u);
  expect (where, (uint32_t)(int32_t) * (volatile int8_t*)&p[3], 0xFFFFFFF3u);
  expect (where, *(volatile uint16_t*)&p[2], 0xF3F2u);
  expect (where, (uint32_t)(int32_t) * (volatile int16_t*)&p[2], 0xFFFFF3F2u);
  expect (where, *(volatile uint16_t*)&p[5], 0xF6F5u);             /* misaligned */
  expect (where, (uint32_t)(int32_t) * (volatile int16_t*)&p[5], 0xFFFFF6F5u);
  expect (where, *(volatile uint32_t*)&p[1], 0xF4F3F2F1u);
  *(volatile uint32_t*)&p[7] = 0x44332211u;
  expect (where, p[6], 0xF6u);
  expect (where, *(volatile uint32_t*)&p[8], 0xFB443322u);
  *(volatile uint16_t*)&p[9] = 0xBEEFu;
  expect (where, *(volatile uint32_t*)&p[8], 0xFBBEEF22u);
  *(volatile uint16_t*)&p[14] = 0x1234u;
  expect (where, *(volatile uint32_t*)&p[12], 0x1234FDFCu);
}

static int
mem (void)
{
  volatile uint8_t  s[32];
  volatile uint8_t* v = sys_vmalloc (3u * 4096u);
  if (!v)
    return 1;
  bytes_at ("stack", s);
  bytes_at ("globals", g_bytes);
  bytes_at ("window", v);
  bytes_at ("window, across two pages", v + 4096u - 9u);
  /* A string in the window, given to the OS and to printf. */
  char* t = (char*)v + 4096 - 4;
  strcpy (t, "guard: a string in the window\n");
  printf ("%s", t);
  expect ("strlen", (uint32_t)strlen (t), 30u);
  sys_vfree ((void*)v);
  return g_bad;
}

#pragma GCC diagnostic ignored "-Winfinite-recursion" /* it is meant to overflow */
__attribute__ ((noinline)) static uint32_t
deeper (uint32_t n)
{
  volatile uint32_t a[16];
  for (uint32_t i = 0u; i < 16u; ++i)
    a[i] = n + i;
  return deeper (n + 1u) + a[n & 15u];
}

static void
at_exit (void)
{
  sys_write_file ("GUARD.AX", "atexit", 6u);
}

/* The OS's heap functions; 0: all went well. */
static int
heap (void)
{
  int   bad = 0;
  char* a   = malloc (100u);
  char* b   = calloc (10u, 100u);
  bad += a == 0 || b == 0 || b[999] != 0;
  if (a)
    memset (a, 1, 100u);
  a = realloc (a, 5000u);
  bad += a == 0 || a[99] != 1;
  char* c = malloc (64u * 1024u); /* more than the first heap region */
  bad += c == 0;
  if (c)
    c[0] = c[65535] = 2;
  free (a);
  free (b);
  free (c);
  bad += atexit (at_exit) != 0;
  printf ("guard: heap %s\n", bad ? "FAILED" : "ok");
  return bad;
}

static int
over (void* arg)
{
  (void)arg;
  return (int)deeper (0u);
}

static int
bad_write (void* arg)
{
  (void)arg;
  *(volatile uint32_t*)0x65432100u = 1u;
  return 0;
}

static int
spin (void* arg)
{
  volatile uint32_t* n = arg;
  for (;;)
    *n = *n + 1u;
  return 0;
}

/* Accesses it must not be able to make. 0: it was. */
static int
trespass (const char* how, volatile uint32_t* at)
{
  uint32_t n = 0u;
  if (strcmp (how, "peek") == 0)
    n = *at;
  else if (strcmp (how, "poke") == 0)
    *at = 0xBADC0DEu;
  else if (strcmp (how, "osread") == 0)
    return sys_read_file ("hello-arm.elf", (void*)at, 4u, &n);
  else if (strcmp (how, "osvread") == 0)
    {
      void*     v = sys_vmalloc (4096u);
      const int r = v ? sys_vread (v, (void*)at, 4u) : 1;
      sys_vfree (v);
      return r;
    }
  else if (strcmp (how, "osadd") == 0)
    n = sys_atomic_add (at, 1u);
  else if (strcmp (how, "oswrite") == 0)
    return sys_write_file ("GUARD.TMP", (const void*)at, 4u);
  else if (strcmp (how, "osfile") == 0)
    return sys_write_file ("GUARD.TMP", (const void*)at, 1024u);
#if defined(__arm__)
  else if (strcmp (how, "svc") == 0)
    __asm__ volatile ("svc #0x55" ::: "r12", "memory");
  else if (strcmp (how, "priv") == 0)
    {
      __asm__ volatile ("mrs r3, control\n\tbic r3, r3, #1\n\tmsr control, r3\n\tisb" ::: "r3");
      *at = 0xBADC0DEu;
    }
  else if (strcmp (how, "sp") == 0)
    {
      int (*const f) (void) = getpid;
      __asm__ volatile ("mov r4, sp\n\tmov sp, %0\n\tblx %1\n\tmov sp, r4"
                        ::"r"((uint32_t)(uintptr_t)at & ~7u), "r"(f)
                        : "r0", "r1", "r2", "r3", "r4", "r12", "lr", "memory");
    }
#else
  else if (strcmp (how, "ecall") == 0)
    { /* the OS's own request to switch threads */
      register uint32_t a7 __asm__ ("a7") = 0x554F5359u;
      __asm__ volatile ("ecall\n\tcsrr %0, mstatus" : "+r"(a7)::"a0", "a1", "memory");
    }
  else if (strcmp (how, "priv") == 0)
    {
      __asm__ volatile ("csrs mstatus, %0" ::"r"(3u << 11));
      *at = 0xBADC0DEu;
    }
  else if (strcmp (how, "sp") == 0)
    { /* harmless: the OS never uses it */
      int (*const f) (void) = getpid;
      __asm__ volatile ("mv s1, sp\n\tmv sp, %0\n\tjalr %1\n\tmv sp, s1"
                        ::"r"((uint32_t)(uintptr_t)at & ~15u), "r"(f)
                        : "s1", "ra", "a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7", "t0", "t1",
                          "t2", "t3", "t4", "t5", "t6", "memory");
    }
#endif
  else
    return 100;
  (void)n;
  return 0;
}

/* Its stack pointer at `at` for a while (a few thread switches), then back. */
static void
sp_at (uint32_t at)
{
  uint32_t n = 40000000u;
#if defined(__arm__)
  __asm__ volatile ("mov r4, sp\n\tmov sp, %0\n1:\n\tsubs %1, %1, #1\n\tbne 1b\n\tmov sp, r4"
                    : "+r"(at), "+r"(n)::"r4", "memory");
#else
  __asm__ volatile ("mv s1, sp\n\tmv sp, %0\n1:\n\taddi %1, %1, -1\n\tbnez %1, 1b\n\tmv sp, s1"
                    : "+r"(at), "+r"(n)::"s1", "memory");
#endif
}

static uint32_t
hex (const char* s)
{
  uint32_t v = 0u;
  for (; *s; ++s)
    v = v * 16u + (uint32_t)(*s <= '9' ? *s - '0' : (*s | 32) - 'a' + 10);
  return v;
}

int
main (int argc, char** argv)
{
  const char* how = argc > 1 ? argv[1] : "";
  if (argc > 2 && strcmp (how, "amo") == 0)
    {
      volatile uint32_t  st = 5u;
      volatile uint32_t* w  = argv[2][0] == 'h' ? malloc (16u) : argv[2][0] == 's' ? &st : &g_count;
      if (w == 0)
        return 3;
      *w = 5u;
      if (argv[2][0] == 'c')
        (void)getpid ();
      (void)__atomic_fetch_add (w, 2u, __ATOMIC_SEQ_CST);
      return *w == 7u ? 0 : 1;
    }
  if (argc > 2)
    return trespass (how, (volatile uint32_t*)(uintptr_t)hex (argv[2]));
  if (strcmp (how, "atomic") == 0 || strcmp (how, "thread") == 0)
    {
      const int t = sys_thread_create (adder, 0);
      if (t < 0 && how[0] == 't')
        return 2;
      adder (0);
      if (t >= 0)
        sys_thread_join (t);
      const uint32_t want = (t >= 0) ? 2u * ADDS : ADDS;
      printf ("guard: %u of %u additions\n", (unsigned)g_count, (unsigned)want);
      return g_count == want ? 0 : 1;
    }
  if (strcmp (how, "mem") == 0)
    return mem ();
  if (strcmp (how, "heap") == 0)
    return heap ();
  if (strcmp (how, "wild") == 0)
    bad_write (0);
  else if (strcmp (how, "bus") == 0)
    return (int)*(volatile uint32_t*)0x30000000u;
  else if (strcmp (how, "ill") == 0)
#if defined(__riscv)
    __asm__ volatile (".half 0");
#else
    __asm__ volatile ("udf #1");
#endif
  else if (strcmp (how, "over") == 0)
    return over (0);
  else if (strcmp (how, "tover") == 0)
    {
      if (sys_thread_create (over, 0) < 0)
        over (0);
      for (;;)
        usleep (1000000u);
    }
  else if (strcmp (how, "tfault") == 0)
    {
      if (sys_thread_create (bad_write, 0) < 0)
        bad_write (0); /* a guest has one thread */
      for (;;)
        usleep (1000000u);
    }
  else if (strcmp (how, "spin") == 0)
    spin ((void*)&g_count);
  else if (strcmp (how, "tspin") == 0)
    {
      const int t = sys_thread_create (spin, (void*)&g_count);
      if (t < 0)
        spin ((void*)&g_count);
      return sys_thread_join (t);
    }
  else if (strcmp (how, "sleep") == 0)
    for (;;)
      usleep (1000000u);
  else if (strcmp (how, "spjump") == 0)
    {
      volatile uint32_t here = 0u;
      sp_at (((uint32_t)(uintptr_t)&here - 0x10000u) & ~15u);
      return (int)here;
    }
  else if (strcmp (how, "spblk") == 0)
    { /* bigger than its heap: a new block, this at its start (+ 8) */
      uint8_t* const q = malloc (64u * 1024u);
      if (q == 0)
        return 3;
      sp_at (((uint32_t)(uintptr_t)q & ~31u) + 40u);
      return 0;
    }
  printf ("usage: guard atomic|thread|mem|heap|wild|bus|ill|over|tover|tfault|spin|tspin|sleep|spjump|spblk|amo g|h|s|c\n");
  return 100;
}
