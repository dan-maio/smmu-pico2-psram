/*
 * sys.c - libunix: the POSIX-style and sys_ calls, each a call through the
 * OS's system call table (unix_api_t), saved by crt0.
 */
#include "../unix_abi.h"
#include "unix.h"

extern const unix_api_t* __unix_sys;
#define SYS __unix_sys

int getpid (void) { return (int)SYS->getpid (); }
int sched_getcpu (void) { return (int)SYS->getcpu (); }
int sched_yield (void) { SYS->yield (); return 0; }
int
usleep (unsigned int usec)
{
  SYS->sleep_ms ((usec + 999u) / 1000u);
  return 0;
}
unsigned int
sleep (unsigned int sec)
{
  SYS->sleep_ms (sec * 1000u);
  return 0u;
}
int getchar (void) { return SYS->getc (); }

void*
mmap (void* addr, size_t len, int prot, int flags, int fd, long off)
{
  (void)fd; /* anonymous memory only */
  (void)off;
  if (!(flags & MAP_ANONYMOUS))
    return MAP_FAILED;
  return SYS->mmap (addr, len, (uint32_t)prot, (uint32_t)flags);
}
int munmap (void* addr, size_t len) { return SYS->munmap (addr, len); }
int
mprotect (void* addr, size_t len, int prot)
{
  return SYS->mprotect (addr, len, (uint32_t)prot);
}

void* sys_vmalloc (size_t bytes) { return SYS->vmalloc (bytes); }
void sys_vfree (void* ptr) { SYS->vfree (ptr); }
uint32_t sys_getasid (void) { return SYS->getasid (); }
uint32_t sys_cycles (void) { return SYS->cycles (); }
int
sys_write_file (const char* name83, const void* data, uint32_t len)
{
  return SYS->write_file (name83, data, len);
}
int
sys_read_file (const char* name83, void* dst, uint32_t max_len,
               uint32_t* out_len)
{
  return SYS->read_file (name83, dst, max_len, out_len);
}
int sys_should_stop (void) { return SYS->should_stop (); }
void*
sys_shm_open (const char* name, size_t bytes, uint32_t flags)
{
  return SYS->shm_open (name, bytes, flags);
}
int sys_shm_close (const char* name) { return SYS->shm_close (name); }
int sys_shm_unlink (const char* name) { return SYS->shm_unlink (name); }
int sys_getc_nonblock (void) { return SYS->getc_nonblock (); }
uint32_t
sys_atomic_add (volatile uint32_t* addr, uint32_t delta)
{
  return SYS->atomic_add (addr, delta);
}
int
sys_vread (const void* va, void* dst, uint32_t len)
{
  return SYS->vread (va, dst, len);
}
int
sys_vwrite (void* va, const void* src, uint32_t len)
{
  return SYS->vwrite (va, src, len);
}

/* Threads: the OS calls fn (sys, arg); the app's fn takes only its arg.
 * A small table keeps each thread's real function and argument. */
static struct
{
  int (*fn) (void*);
  void* arg;
  int   tid;
} s_thr[4];

static int
thread_tramp (const unix_api_t* sys, uint32_t i)
{
  (void)sys;
  return s_thr[i].fn (s_thr[i].arg);
}

int
sys_thread_create (int (*fn) (void* arg), void* arg)
{
  for (uint32_t i = 0u; i < sizeof (s_thr) / sizeof (s_thr[0]); ++i)
    if (!s_thr[i].fn)
      {
        s_thr[i].fn  = fn;
        s_thr[i].arg = arg;
        int tid      = SYS->thread_create (thread_tramp, i);
        if (tid < 0)
          s_thr[i].fn = 0;
        s_thr[i].tid = tid;
        return tid;
      }
  return -1;
}
int
sys_thread_join (int tid)
{
  int rc = SYS->thread_join (tid);
  for (uint32_t i = 0u; i < sizeof (s_thr) / sizeof (s_thr[0]); ++i)
    if (s_thr[i].fn && s_thr[i].tid == tid)
      s_thr[i].fn = 0; /* the entry is free again */
  return rc;
}

const void*
sys_flash_map (const char* name, uint32_t* size)
{
  return SYS->flash_map (name, size);
}

void*
sys_flash_mmap (const char* name, uint32_t* size)
{
  return SYS->flash_mmap (name, size);
}

void*
sys_flash_mmap_rw (const char* name, uint32_t* size)
{
  return SYS->flash_mmap_rw (name, size);
}

void*
sys_overlay_load (const char* name)
{
  return SYS->overlay_load (name);
}
