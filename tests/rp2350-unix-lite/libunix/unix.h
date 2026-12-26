/*
 * unix.h - the C API of an .ELF app (libunix).
 *
 * An app is a normal C/C++ program: int main (int argc, char** argv).
 * libunix (linked into the app) starts it and turns these calls into the
 * OS's system calls. Standard C / POSIX names are used where the meaning
 * is the same; the calls with no standard equivalent start with sys_.
 */
#ifndef RP2350_UNIX_H_
#define RP2350_UNIX_H_

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "../unix_abi.h" /* unix_needs_t */

/* What the app needs from the OS's SRAM pool, at file scope, once:
 *   UNIX_APP_NEEDS (.stack = 8192, .heap = 32768, .thread_stack = 4096);
 * (in C++, the fields in this order). A field left out takes the OS's
 * default from os_config.json (16 KB stack, 8 KB heap, 4 KB second-thread
 * stack). Without it, the app gets the defaults. */
#define UNIX_APP_NEEDS(...)                                                    \
  _Pragma ("GCC diagnostic push")                                              \
  _Pragma ("GCC diagnostic ignored \"-Wmissing-field-initializers\"")          \
  __attribute__ ((used, section (".unix_needs"))) static const unix_needs_t   \
      unix_app_needs_ = { .magic = UNIX_NEEDS_MAGIC,                           \
                          .version = UNIX_NEEDS_VERSION, __VA_ARGS__ };        \
  _Pragma ("GCC diagnostic pop")                                               \
  struct unix_app_needs_semicolon_

#ifdef __cplusplus
extern "C" {
#endif

/* ---- stdio (output to the process's own terminal) ---------------------- */
#ifndef EOF
#define EOF (-1)
#endif
int printf (const char* fmt, ...) __attribute__ ((format (printf, 1, 2)));
int vprintf (const char* fmt, va_list ap);
int snprintf (char* buf, size_t size, const char* fmt, ...)
    __attribute__ ((format (printf, 3, 4)));
int vsnprintf (char* buf, size_t size, const char* fmt, va_list ap);
int puts (const char* s);  /* adds a newline, as in C */
int putchar (int c);
int getchar (void);        /* blocking; EOF when the process is killed */

/* ---- string.h ---------------------------------------------------------- */
void*  memcpy (void* dst, const void* src, size_t n);
void*  memmove (void* dst, const void* src, size_t n);
void*  memset (void* dst, int c, size_t n);
int    memcmp (const void* a, const void* b, size_t n);
size_t strlen (const char* s);
int    strcmp (const char* a, const char* b);
int    strncmp (const char* a, const char* b, size_t n);
char*  strcpy (char* dst, const char* src);
char*  strcat (char* dst, const char* src);
char*  strncpy (char* dst, const char* src, size_t n);
char*  strchr (const char* s, int c);

/* ---- stdlib.h ---------------------------------------------------------- */
void* malloc (size_t n); /* the OS's, on the app's own heap (also in user mode) */
void  free (void* p);
void* calloc (size_t n, size_t size);
void* realloc (void* p, size_t n);
int   atexit (void (*fn) (void));
int  atoi (const char* s);
long strtol (const char* s, char** end, int base);
int  abs (int v);

/* ---- unistd.h / sched.h / time --------------------------------------- */
int          getpid (void);
int          usleep (unsigned int usec); /* in steps of 1 ms */
unsigned int sleep (unsigned int sec);
int          sched_yield (void);
int          sched_getcpu (void);        /* 0 or 1 */

/* ---- sys/mman.h (anonymous memory in the process's 256 MB space) ------ */
#define PROT_NONE     0x0
#define PROT_READ     0x1
#define PROT_WRITE    0x2
#define MAP_ANONYMOUS (1 << 0)
#define MAP_ANON      MAP_ANONYMOUS
#define MAP_PRIVATE   (1 << 1)
#define MAP_SHARED    (1 << 2)
#define MAP_FIXED     (1 << 3)
#define MAP_GUARD     (1 << 6) /* not POSIX: a guard page below the region */
#define MAP_FAILED    ((void*)(uintptr_t)-1)
void* mmap (void* addr, size_t len, int prot, int flags, int fd, long off);
int   munmap (void* addr, size_t len);
int   mprotect (void* addr, size_t len, int prot);

int   madvise (void* addr, size_t len, int advice);
#define MADV_NORMAL   0
#define MADV_WILLNEED 1 /* read the pages in now (at most 16) */
#define MADV_DONTNEED 4 /* forget them: anonymous memory reads as 0 */

/* ---- fcntl.h / unistd.h: files of the card's root folder, pipes --------
 * 0, 1, 2: the terminal, or what the shell gave (exec a > f, exec a | b). A
 * failed call returns -1 and sets errno. One writer or several readers of a
 * file at a time (else EBUSY). At most 8 descriptors, those three included. */
#ifndef O_RDONLY
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR   2
#define O_APPEND 0x0008
#define O_CREAT  0x0200
#define O_TRUNC  0x0400
#define O_EXCL   0x0800
#endif
#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif
int  open (const char* name, int flags, ...);
int  close (int fd);
int  read (int fd, void* buf, size_t n);        /* 0: the end */
int  write (int fd, const void* buf, size_t n);
long lseek (int fd, long off, int whence);
int  pipe (int fd[2]);                          /* [0] to read, [1] to write */
int  unlink (const char* name);
int  isatty (int fd);
long sys_fsize (int fd);                        /* bytes; -1: not a file */
int* __errno (void); /* the OS's, per thread */
#ifndef errno
#define errno (*__errno ())
#endif
#ifndef ENOENT /* <errno.h>'s numbers */
#define ENOENT U_ENOENT
#define EINTR  U_EINTR
#define EIO    U_EIO
#define EBADF  U_EBADF
#define EAGAIN U_EAGAIN
#define ENOMEM U_ENOMEM
#define EFAULT U_EFAULT
#define EBUSY  U_EBUSY
#define EEXIST U_EEXIST
#define EINVAL U_EINVAL
#define EMFILE U_EMFILE
#define ENOTTY U_ENOTTY
#define ENOSPC U_ENOSPC
#define ESPIPE U_ESPIPE
#define EPIPE  U_EPIPE
#define ENOSYS U_ENOSYS
#endif

/* ---- this OS: no standard equivalent ------------------------------------ */
void*    sys_vmalloc (size_t bytes);  /* in the 0x60000000 VRAM window */
void     sys_vfree (void* ptr);
uint32_t sys_getasid (void);
uint32_t sys_cycles (void);           /* CPU cycle counter */
int      sys_write_file (const char* name83, const void* data, uint32_t len);
int      sys_read_file (const char* name83, void* dst, uint32_t max_len,
                        uint32_t* out_len);
/* A second thread in the same process: fn (arg). Returns a thread id. */
int      sys_thread_create (int (*fn) (void* arg), void* arg);
int      sys_thread_join (int tid);   /* fn's return value */
int      sys_should_stop (void);      /* non-zero after kill / Ctrl-C */
#define SHM_CREAT (1u << 0)
#define SHM_EXCL  (1u << 1)
#define SHM_TRUNC (1u << 2)
void*    sys_shm_open (const char* name, size_t bytes, uint32_t flags);
int      sys_shm_close (const char* name);
int      sys_shm_unlink (const char* name);
int      sys_getc_nonblock (void);    /* a key, or EOF if none */
uint32_t sys_atomic_add (volatile uint32_t* addr, uint32_t delta);
int      sys_vread (const void* va, void* dst, uint32_t len);
int      sys_vwrite (void* va, const void* src, uint32_t len);
/* Data files in the flash app store: a direct XIP pointer, or a read-only
 * private VRAM view. NULL when there is no such file. */
const void* sys_flash_map (const char* name, uint32_t* size);
void*       sys_flash_mmap (const char* name, uint32_t* size);
void*       sys_flash_mmap_rw (const char* name, uint32_t* size); /* copy-on-write */

#ifdef __cplusplus
}
#endif

#endif /* RP2350_UNIX_H_ */
