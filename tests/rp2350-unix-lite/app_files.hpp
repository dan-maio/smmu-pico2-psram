/*
 * app_files.hpp - file descriptors, pipes and redirection of the apps, the
 *                 checks of the pointers they pass, and waiting for events.
 *
 * Part of main.cpp (included there, once). The apps' side is one entry of
 * unix_api_t, call (op, a, b, c), and libunix's open/read/write/... over it.
 *
 * A process has kProcFds descriptors: 0, 1 and 2 are its terminal unless the
 * shell gave it a file or a pipe (exec a > f, exec a | b); puts, printf,
 * put_hex/put_dec and getc use 1 and 0, so apps need nothing new for it.
 * An open file or pipe is a block of the SRAM pool with a count of the
 * descriptors that name it. One mutex guards all of it; a thread that has to
 * wait (an empty or a full pipe) holds nothing and looks its descriptor up
 * again, so it can be ended at any time.
 *
 * A guest's calls come through the proxy thread, which never waits: they
 * return U_EAGAIN and the guest's supervisor sleeps and asks again.
 */

/* ---- events: what a thread waits for, instead of sleep_for in a loop ---- */

constexpr uint32_t kIoFlag = 0x40000000u; /* a thread flag no app uses */
static volatile bool s_shell_waits = false;

/* Wait until something has happened (io_wake) or ms have passed. */
static void
io_wait (uint32_t ms)
{
  thread* const t   = &this_thread::thread ();
  unsigned      idx = 0u;
  proc_slot_t*  p   = proc_of_thread (t, &idx);
  if (p != nullptr)
    {
      scheduler::kernel_critical_section scs;
      p->io_waits = p->io_waits | (1u << idx);
    }
  else if (t == g_shell_thread)
    s_shell_waits = true;
  else
    {
      sysclock.sleep_for (ms < 2u ? ms : 2u);
      return;
    }
  (void)this_thread::flags_timed_wait (kIoFlag, ms);
  app_end_stay (p);
}

/* Something has happened: data, room or an end of a pipe, a key, the end of
 * a process or of a thread. A flag raised before the wait ends it at once. */
static void
io_wake (void)
{
  scheduler::kernel_critical_section scs;
  if (s_shell_waits)
    {
      s_shell_waits = false;
      g_shell_thread->flags_raise (kIoFlag);
    }
  for (unsigned i = 0u; i < kMaxProcSlots; ++i)
    {
      proc_slot_t* p = proc_at (i);
      if (!p->active || p->io_waits == 0u)
        continue;
      for (unsigned k = 0u; k < kMaxThreadsPerProc; ++k)
        if ((p->io_waits & (1u << k)) != 0u && p->th[k] != nullptr)
          p->th[k]->flags_raise (kIoFlag);
      p->io_waits = 0u;
    }
}

/* ---- pointers from apps ---- */

/* The apps' window (the Pico 2 build has a smaller one). */
#if defined(VRAM_WINDOW_MB)
constexpr uint32_t kUserWinBase = 0x60000000u, kUserWinSize = VRAM_WINDOW_MB * 0x100000u;
#else
constexpr uint32_t kUserWinBase = TLB_VRAM_BASE, kUserWinSize = TLB_VRAM_SIZE;
#endif

/* A guest in user mode: the end of its region at a (its block, stack,
 * globals block, library window, the regions its heap grew by), or 0. */
static uint32_t
guest_rgn_end (const proc_slot_t* p, uint32_t a)
{
  const auto     u = [] (const void* v) { return static_cast<uint32_t> (reinterpret_cast<uintptr_t> (v)); };
  const uint8_t* w = lib_window_of (p);
  const uint32_t r[4][2] = { { u (p->blk), p->blk_len },
                             { u (p->stack_lo), p->stack_sz },
                             { u (p->globals_blk), p->globals_blk ? (p->globals_len + 31u) & ~31u : 0u },
                             { u (w), w ? kLibWindow : 0u } };
  for (const auto& x : r)
    if (a - x[0] < x[1])
      return x[0] + x[1];
  for (unsigned i = 0u; i < p->nxheap; ++i)
    if (a - u (p->xheap[i].lo) < u (p->xheap[i].hi) - u (p->xheap[i].lo))
      return u (p->xheap[i].hi);
  return 0u;
}

/* May the process use [a, a + len) (write: for writing)? The window is
 * checked page by page in its page table; the rest by address. */
static bool
user_range_ok (proc_slot_t* p, uint32_t a, uint32_t len, bool write)
{
  if (len == 0u)
    return true;
  const uint32_t last = a + len - 1u;
  if (last < a)
    return false;
  if (a - kUserWinBase < kUserWinSize)
    {
      if (last - kUserWinBase >= kUserWinSize)
        return false;
      for (uint32_t va = a & ~0xFFFu; va <= last; va += 0x1000u)
        {
          uint32_t v = 0u;
          if ((write ? tlb_space_amo (&p->space, va, 0u, 0u, &v)
                     : tlb_read (&p->space, va, &v, 1u))
              != 0)
            return false;
        }
      return true;
    }
#if USER_MODE
  if (p->user != nullptr)
    return user_mem_ok (p->user, a, last, write);
#endif
  if (p->is_guest && p->want_user)
    return (!write && a >= 0x10000000u && last < 0x11000000u) || last < guest_rgn_end (p, a);
  if (a >= 0x20000000u && last < 0x20082000u)
    return true;
#if !defined(PICO2_NO_PSRAM)
  if (a >= 0x11000000u && last < 0x11800000u)
    return true;
#endif
  return !write && a >= 0x10000000u && last < 0x11000000u;
}

/* A string of the process, with its NUL (at most 64 KB). */
static bool
user_str_ok (proc_slot_t* p, uint32_t a)
{
  for (uint32_t n = 0u; n < 0x10000u;)
    {
      const uint32_t at   = a + n;
      uint32_t       room = 0x1000u - (at & 0xFFFu);
#if USER_MODE
      if (p->user != nullptr)
        room = user_mem_room (p->user, at, room);
#endif
      if (const uint32_t e = p->is_guest && p->want_user ? guest_rgn_end (p, at) : 0u; e != 0u && e - at < room)
        room = e - at;
      if (!user_range_ok (p, at, room, false))
        return false;
      const char* s = reinterpret_cast<const char*> (static_cast<uintptr_t> (at));
      if (std::memchr (s, 0, room) != nullptr)
        return true;
      n += room;
    }
  return false;
}

/* The app passed the OS a pointer it may not use: it ends, as for an access
 * of its own. A guest: -9, its supervisor ends it. */
static void
user_bad (proc_slot_t* p, uint32_t a)
{
  if (p->is_guest)
    {
      shprintf ("\n[%s] a bad pointer was passed to the OS: 0x%08lx\n", p->name,
                static_cast<unsigned long> (a));
      app_end_force (p);
      return;
    }
  unsigned idx = 0u;
  if (proc_of_thread (&this_thread::thread (), &idx) != p)
    return;
  {
    scheduler::kernel_critical_section scs;
    app_end_mark (p, kSigFault, "a bad pointer was passed to the OS", 0u, true, a);
    p->ending = static_cast<uint16_t> (p->ending | (1u << idx));
  }
  app_end_main (p, idx);
}

static uint32_t
addr_of (const volatile void* v)
{
  return static_cast<uint32_t> (reinterpret_cast<uintptr_t> (v));
}

/* The checks, for a system call of process p (null: the OS itself). */
static bool
user_str (proc_slot_t* p, const char* s)
{
  if (p == nullptr || user_str_ok (p, addr_of (s)))
    return true;
  user_bad (p, addr_of (s));
  return false;
}

static bool
user_buf (proc_slot_t* p, const volatile void* b, uint32_t len, bool write)
{
  if (p == nullptr || user_range_ok (p, addr_of (b), len, write))
    return true;
  user_bad (p, addr_of (b));
  return false;
}

/* ---- open files and pipes ---- */

constexpr uint32_t kPipeBytes = 1024u; /* a power of 2 */

struct ofile
{
  uint16_t refs;    /* descriptors that name it, and the shell */
  uint16_t readers; /* a pipe: those of its reading end */
  uint16_t writers;
  bool     pipe;
  bool     append;
  bool     rd, wr;  /* a file: how it was opened */
  union
  {
    struct
    {
      uint32_t   pos;
      fat32_fh_t fh;
    } f;
    struct
    {
      uint32_t head, tail; /* bytes written, read */
      uint8_t  buf[kPipeBytes];
    } p;
  };
};

/* A descriptor: the object, with bit 0 set for a pipe's writing end.
 * s_fd_mtx: main.cpp. */

struct fd_lock
{
  fd_lock () { s_fd_mtx.lock (); }
  ~fd_lock () { s_fd_mtx.unlock (); }
  fd_lock (const fd_lock&)            = delete;
  fd_lock& operator= (const fd_lock&) = delete;
};

static ofile*
fd_obj (uint32_t d)
{
  return reinterpret_cast<ofile*> (static_cast<uintptr_t> (d & ~1u));
}

static void
fd_ref_l (uint32_t d)
{
  ofile* o = fd_obj (d);
  if (o == nullptr)
    return;
  o->refs++;
  if (o->pipe)
    ((d & 1u) ? o->writers : o->readers)++;
}

/* Drop a descriptor; the last one closes the file. 0, or an error. */
static int
fd_unref_l (uint32_t d)
{
  ofile* o = fd_obj (d);
  if (o == nullptr)
    return 0;
  int r = 0;
  if (o->pipe)
    ((d & 1u) ? o->writers : o->readers)--;
  if (--o->refs == 0u)
    {
      if (!o->pipe)
        r = (fs_lock{}, fat32_fh_close (&o->f.fh));
      blk_free (pool (), o);
    }
  return r == 0 ? 0 : -U_EIO;
}

/* The descriptors of a process that has ended. */
static bool
fd_close_all_l (proc_slot_t* p)
{
  bool any = false;
  for (uint32_t& d : p->fds)
    if (d != 0u)
      {
        (void)fd_unref_l (d);
        d   = 0u;
        any = true;
      }
  return any;
}

static void
fd_close_all (proc_slot_t* p)
{
  bool any;
  {
    fd_lock l;
    any = fd_close_all_l (p);
  }
  if (any)
    io_wake ();
}

/* Of those that have ended and were not reaped yet: whoever reads their
 * pipe must see the end. */
static void
fd_drop_dead_l (void)
{
  for (unsigned i = 0u; i < kMaxProcSlots; ++i)
    if (proc_at (i)->active && proc_at (i)->done && fd_close_all_l (proc_at (i)))
      io_wake ();
}

static void
fd_drop_dead (void)
{
  fd_lock l;
  fd_drop_dead_l ();
}

static int
file_open (const char* name, uint32_t flags, uint32_t* out)
{
  ofile* o = reinterpret_cast<ofile*> (blk_alloc (pool (), sizeof (ofile)));
  if (o == nullptr)
    return -U_ENOMEM;
  const uint32_t acc  = flags & 3u;
  unsigned       mode = acc != U_O_RDONLY ? FAT32_O_WRITE : 0u;
  if (flags & U_O_CREAT)
    mode |= FAT32_O_CREAT;
  if (flags & U_O_TRUNC)
    mode |= FAT32_O_TRUNC;
  o->refs    = 1u;
  o->readers = o->writers = 0u;
  o->pipe    = false;
  o->append  = (flags & U_O_APPEND) != 0u;
  o->rd      = acc != U_O_WRONLY;
  o->wr      = acc != U_O_RDONLY;
  o->f.pos   = 0u;
  int r;
  {
    fs_lock l;
    if ((flags & (U_O_CREAT | U_O_EXCL)) == (U_O_CREAT | U_O_EXCL)
        && fat32_fh_open (&g_fs, name, 0u, &o->f.fh) == 0)
      {
        (void)fat32_fh_close (&o->f.fh);
        r = -U_EEXIST;
      }
    else
      {
        r = fat32_fh_open (&g_fs, name, mode, &o->f.fh);
        r = r == 0 ? 0 : r == -2 ? -U_ENOENT : r == -8 ? -U_EBUSY : r == -1 ? -U_EINVAL : -U_EIO;
      }
  }
  if (r != 0)
    {
      blk_free (pool (), o);
      return r;
    }
  *out = addr_of (o);
  return 0;
}

static int
pipe_make (uint32_t out[2])
{
  ofile* o = reinterpret_cast<ofile*> (blk_alloc (pool (), sizeof (ofile)));
  if (o == nullptr)
    return -U_ENOMEM;
  o->refs    = 2u;
  o->readers = o->writers = 1u;
  o->pipe    = true;
  o->p.head = o->p.tail = 0u;
  out[0]                = addr_of (o);
  out[1]                = addr_of (o) | 1u;
  return 0;
}

static int32_t
fd_read_l (uint32_t d, uint8_t* b, uint32_t n)
{
  ofile* o = fd_obj (d);
  if (o->pipe)
    {
      if (d & 1u)
        return -U_EBADF;
      const uint32_t have = o->p.head - o->p.tail;
      if (have == 0u)
        return (o->writers == 0u || n == 0u) ? 0 : -U_EAGAIN;
      n = n < have ? n : have;
      for (uint32_t i = 0u; i < n; ++i)
        b[i] = o->p.buf[(o->p.tail + i) & (kPipeBytes - 1u)];
      o->p.tail += n;
      return static_cast<int32_t> (n);
    }
  if (!o->rd)
    return -U_EBADF;
  const int32_t r = (fs_lock{}, fat32_fh_read (&o->f.fh, o->f.pos, b, n));
  if (r < 0)
    return -U_EIO;
  o->f.pos += static_cast<uint32_t> (r);
  return r;
}

static int32_t
fd_write_l (uint32_t d, const uint8_t* b, uint32_t n)
{
  ofile* o = fd_obj (d);
  if (o->pipe)
    {
      if ((d & 1u) == 0u)
        return -U_EBADF;
      if (o->readers == 0u)
        return -U_EPIPE;
      const uint32_t room = kPipeBytes - (o->p.head - o->p.tail);
      if (room == 0u && n != 0u)
        return -U_EAGAIN;
      n = n < room ? n : room;
      for (uint32_t i = 0u; i < n; ++i)
        o->p.buf[(o->p.head + i) & (kPipeBytes - 1u)] = b[i];
      o->p.head += n;
      return static_cast<int32_t> (n);
    }
  if (!o->wr)
    return -U_EBADF;
  fs_lock l;
  if (o->append)
    o->f.pos = o->f.fh.size;
  /* Past the end (lseek): zeros up to there. */
  static const uint8_t zeros[256] = {};
  while (o->f.pos > o->f.fh.size)
    {
      uint32_t k = o->f.pos - o->f.fh.size;
      k          = k < sizeof zeros ? k : sizeof zeros;
      if (fat32_fh_write (&o->f.fh, o->f.fh.size, zeros, k) != static_cast<int32_t> (k))
        return -U_ENOSPC;
    }
  const int32_t r = fat32_fh_write (&o->f.fh, o->f.pos, b, n);
  if (r < 0)
    return r == -4 ? -U_ENOSPC : -U_EIO;
  o->f.pos += static_cast<uint32_t> (r);
  return r;
}

/* The terminal as a file: bytes out (NULs dropped), the keys there are. */
static int32_t
tty_write (proc_slot_t* p, const uint8_t* b, uint32_t n)
{
  char chunk[65];
  for (uint32_t i = 0u; i < n;)
    {
      uint32_t k = 0u;
      while (k < 64u && i < n)
        {
          const char c = static_cast<char> (b[i++]);
          if (c != '\0')
            chunk[k++] = c;
        }
      chunk[k] = '\0';
      mux_emit (proc_ensure_tty_for (p), chunk);
    }
  return static_cast<int32_t> (n);
}

static int32_t
tty_read (proc_slot_t* p, uint8_t* b, uint32_t n)
{
  uint32_t k = 0u;
  while (k < n)
    {
      const int c = proc_rx_pop_for (p);
      if (c < 0)
        break;
      b[k++] = static_cast<uint8_t> (c);
    }
  return k != 0u || n == 0u ? static_cast<int32_t> (k) : -U_EAGAIN;
}

/* One read or write of descriptor fd, without waiting. */
static int32_t
fd_io (proc_slot_t* p, uint32_t fd, uint8_t* b, uint32_t n, bool write)
{
  if (fd >= kProcFds)
    return -U_EBADF;
  int32_t  r    = 0;
  bool     pipe = false;
  uint32_t d;
  {
    fd_lock l;
    d = p->fds[fd];
    if (d != 0u)
      {
        pipe = fd_obj (d)->pipe;
        r    = write ? fd_write_l (d, b, n) : fd_read_l (d, b, n);
      }
    else if (fd > 2u)
      return -U_EBADF;
  }
  if (d == 0u)
    return write ? tty_write (p, b, n) : tty_read (p, b, n);
  if (pipe && r > 0)
    io_wake (); /* there is data, or room */
  if (fd == 1u && r == -U_EPIPE)
    {
      /* Its output has no reader any more: it is asked to stop, as SIGPIPE
       * does. */
      p->stop_req = true;
      if (p->is_guest && p->guest_task < RV_MAX_TASKS)
        GUEST_BRIDGE->tasks[p->guest_task].stop_req = 1u;
    }
  return r;
}

/* The same, waiting: a read until there is something, a write until all of
 * it is written. An app's own thread. */
static int32_t
fd_io_wait (proc_slot_t* p, uint32_t fd, uint8_t* b, uint32_t n, bool write)
{
  uint32_t done = 0u;
  for (;;)
    {
      const int32_t r = fd_io (p, fd, b + done, n - done, write);
      if (r >= 0)
        {
          done += static_cast<uint32_t> (r);
          if (!write || done >= n || r == 0)
            return static_cast<int32_t> (done);
        }
      else if (r != -U_EAGAIN)
        return done != 0u ? static_cast<int32_t> (done) : r;
      else if (p->stop_req)
        return done != 0u ? static_cast<int32_t> (done) : -U_EINTR;
      else
        {
          fd_drop_dead ();
          io_wait (fd == 0u && p->fds[0] == 0u ? 5u : 50u);
        }
    }
}

/* puts of an app: its descriptor 1. */
static void
app_puts (proc_slot_t* p, const char* s)
{
  if (p == nullptr || p->fds[1] == 0u)
    {
      mux_emit (proc_ensure_tty_for (p), s);
      return;
    }
  uint8_t* b = reinterpret_cast<uint8_t*> (const_cast<char*> (s));
  (void)fd_io_wait (p, 1u, b, static_cast<uint32_t> (std::strlen (s)), true);
}

/* put_hex and put_dec of a guest: the whole line, or none of it yet. */
static int32_t
guest_put_num (proc_slot_t* p, const char* pfx, const char* fmt, uint32_t v)
{
  char buf[128];
  if (pfx != nullptr && !user_str (p, pfx))
    return -U_EFAULT;
  int n = std::snprintf (buf, sizeof buf, fmt, pfx ? pfx : "", static_cast<unsigned long> (v));
  n     = n < static_cast<int> (sizeof buf) ? n : static_cast<int> (sizeof buf) - 1;
  {
    fd_lock      l;
    const ofile* o = fd_obj (p->fds[1]);
    if (o != nullptr && o->pipe && o->readers != 0u
        && kPipeBytes - (o->p.head - o->p.tail) < static_cast<uint32_t> (n))
      {
        fd_drop_dead_l ();
        return -U_EAGAIN;
      }
  }
  return fd_io (p, 1u, reinterpret_cast<uint8_t*> (buf), static_cast<uint32_t> (n), true);
}

/* The next byte of descriptor 0: -1: none yet, -2: the end. */
static int
app_getc_nb (proc_slot_t* p)
{
  if (p == nullptr || p->fds[0] == 0u)
    return proc_rx_pop_for (p);
  uint8_t       c = 0u;
  const int32_t r = fd_io (p, 0u, &c, 1u, false);
  if (r == -U_EAGAIN)
    fd_drop_dead ();
  return r == 1 ? c : r == -U_EAGAIN ? -1 : -2;
}

/* ---- the system call: unix_api_t's call () ---- */

static int
fd_install_l (proc_slot_t* p, uint32_t d)
{
  for (uint32_t i = 3u; i < kProcFds; ++i)
    if (p->fds[i] == 0u)
      {
        p->fds[i] = d;
        return static_cast<int> (i);
      }
  return -U_EMFILE;
}

static int32_t
app_call (proc_slot_t* p, uint32_t op, uint32_t a, uint32_t b, uint32_t c)
{
  uint8_t* const buf = reinterpret_cast<uint8_t*> (static_cast<uintptr_t> (b));
  const char*    str = reinterpret_cast<const char*> (static_cast<uintptr_t> (a));
  if (p == nullptr)
    return -U_EINVAL;
  switch (op)
    {
    case U_CALL_OPEN:
      {
        if (!user_str (p, str))
          return -U_EFAULT;
        uint32_t d = 0u;
        int      r = file_open (str, b, &d);
        if (r == 0)
          {
            fd_lock l;
            r = fd_install_l (p, d);
            if (r < 0)
              (void)fd_unref_l (d);
          }
        return r;
      }
    case U_CALL_CLOSE:
      {
        int r;
        {
          fd_lock l;
          if (a >= kProcFds || (p->fds[a] == 0u && a > 2u))
            return -U_EBADF;
          r         = fd_unref_l (p->fds[a]);
          p->fds[a] = 0u;
        }
        io_wake ();
        return r;
      }
    case U_CALL_READ:
    case U_CALL_WRITE:
      {
        const bool wr = op == U_CALL_WRITE;
        if (c > 0x7FFFFFFFu)
          return -U_EINVAL;
        if (!user_buf (p, buf, c, !wr))
          return -U_EFAULT;
        if (!p->is_guest)
          return fd_io_wait (p, a, buf, c, wr);
        const int32_t r = fd_io (p, a, buf, c, wr);
        if (r == -U_EAGAIN)
          fd_drop_dead ();
        return r;
      }
    case U_CALL_LSEEK:
      {
        fd_lock l;
        if (a >= kProcFds || (p->fds[a] == 0u && a > 2u))
          return -U_EBADF;
        ofile* o = fd_obj (p->fds[a]);
        if (o == nullptr || o->pipe)
          return -U_ESPIPE;
        const int64_t at = static_cast<int64_t> (static_cast<int32_t> (b))
                           + (c == 1u ? o->f.pos : c == 2u ? o->f.fh.size : 0u);
        if (c > 2u || at < 0 || at > 0x7FFFFFFF)
          return -U_EINVAL;
        o->f.pos = static_cast<uint32_t> (at);
        return static_cast<int32_t> (at);
      }
    case U_CALL_PIPE:
      {
        if (!user_buf (p, str, 8u, true) || (a & 3u) != 0u)
          return -U_EFAULT;
        uint32_t d[2];
        int32_t  fd[2];
        int      r = pipe_make (d);
        if (r != 0)
          return r;
        {
          fd_lock l;
          fd[0] = fd_install_l (p, d[0]);
          fd[1] = fd[0] < 0 ? -1 : fd_install_l (p, d[1]);
          if (fd[1] < 0)
            {
              if (fd[0] >= 0)
                p->fds[fd[0]] = 0u;
              (void)fd_unref_l (d[0]);
              (void)fd_unref_l (d[1]);
              return -U_EMFILE;
            }
        }
        std::memcpy (const_cast<char*> (str), fd, sizeof fd);
        return 0;
      }
    case U_CALL_FSIZE: /* the size of a file; a terminal or a pipe: an error */
      {
        fd_lock l;
        if (a >= kProcFds || (p->fds[a] == 0u && a > 2u))
          return -U_EBADF;
        const ofile* o = fd_obj (p->fds[a]);
        return o == nullptr ? -U_ENOTTY : o->pipe ? -U_ESPIPE : static_cast<int32_t> (o->f.fh.size);
      }
    case U_CALL_UNLINK:
      {
        if (!user_str (p, str))
          return -U_EFAULT;
        const int r = (fs_lock{}, fat32_remove_file (&g_fs, str));
        return r == 0 ? 0 : r == -2 ? -U_ENOENT : r == -8 ? -U_EBUSY : -U_EIO;
      }
    case U_CALL_MADVISE:
      return tlb_madvise_in (&p->space, reinterpret_cast<void*> (static_cast<uintptr_t> (a)), b,
                             static_cast<int> (c))
                     == 0
                 ? 0
                 : -U_EINVAL;
    case GUEST_CALL_PUT_HEX:
      return guest_put_num (p, str, "%s0x%08lx\n", b);
    case GUEST_CALL_PUT_DEC:
      return guest_put_num (p, str, "%s%lu\n", b);
    default:
      return -U_ENOSYS;
    }
}

static int32_t
sys_call (uint32_t op, uint32_t a, uint32_t b, uint32_t c)
{
  return app_call (current_proc (), op, a, b, c);
}

/* ---- the shell: a > f, a >> f, a < f, a | b ---- */

static uint32_t s_launch_fd[2]; /* 0 and 1 of the next process */
static uint32_t s_sh_out = 0u;  /* where a builtin's output goes, or 0 */

/* The new process takes a reference to each (proc_launch). */
static void
fd_launch (proc_slot_t* p)
{
  fd_lock l;
  for (uint32_t& d : p->fds)
    d = 0u;
  for (unsigned i = 0u; i < 2u; ++i)
    {
      p->fds[i] = s_launch_fd[i];
      fd_ref_l (p->fds[i]);
    }
}

/* Output of the shell (shprintf, mux_emit on channel 0): true if it went to
 * a file or a pipe. */
static bool
sh_out_write (const char* s)
{
  if (s_sh_out == 0u || &this_thread::thread () != g_shell_thread)
    return false;
  uint32_t n = static_cast<uint32_t> (std::strlen (s));
  while (n != 0u)
    {
      int32_t r;
      {
        fd_lock l;
        r = fd_write_l (s_sh_out, reinterpret_cast<const uint8_t*> (s), n);
      }
      if (r > 0)
        {
          s += r;
          n -= static_cast<uint32_t> (r);
          if (fd_obj (s_sh_out)->pipe)
            io_wake ();
        }
      else if (r == -U_EAGAIN)
        {
          fd_drop_dead (); /* the reader may have ended */
          io_wait (50u);
        }
      else
        break;
    }
  return true;
}

static int run_simple_cmd (const char* line);

/* Take ">", ">>" or "<" and the name after it out of a stage's text. */
static bool
redir_take (char* s, const char* op, char* name, uint32_t cap)
{
  const size_t ol = std::strlen (op);
  for (char* t = s; *t; ++t)
    {
      if ((t != s && t[-1] != ' ') || std::strncmp (t, op, ol) != 0 || t[ol] == '>')
        continue;
      char* n = t + ol;
      while (*n == ' ')
        n++;
      uint32_t k = 0u;
      while (n[k] && n[k] != ' ' && k + 1u < cap)
        {
          name[k] = n[k];
          k++;
        }
      name[k] = '\0';
      std::memset (t, ' ', static_cast<size_t> (n + k - t));
      return true;
    }
  return false;
}

/* A command line: stages between '|', the last one started first, so that
 * each writer has its reader. Operators are words of their own (or start
 * one); "write" takes its text as it is. */
static int
run_shell_cmd (const char* line, bool echo_prompt = true)
{
  if (echo_prompt)
    shprintf (SHELL_PROMPT "%s\n", line);
  while (*line == ' ')
    line++;
  if (std::strncmp (line, "write ", 6u) == 0
      || (std::strstr (line, " |") == nullptr && std::strstr (line, " <") == nullptr
          && std::strstr (line, " >") == nullptr))
    return run_simple_cmd (line);

  char text[320];
  std::snprintf (text, sizeof text, "%s", line);
  for (char* c = text; *c; ++c)
    if (*c == '\t' || *c == '\r' || *c == '\n')
      *c = ' ';
  char*    stage[6];
  unsigned n = 0u;
  stage[n++] = text;
  for (char* c = text + 1; *c; ++c)
    if (*c == '|' && c[-1] == ' ')
      {
        *c = '\0';
        if (n == sizeof stage / sizeof stage[0])
          {
            shprintf ("  sh: too many '|'\n");
            return -1;
          }
        stage[n++] = c + 1;
      }

  proc_reap_finished (); /* and with them the files they had open */
  uint32_t next = 0u;    /* the writing end for the stage before */
  int      rc   = 0;
  for (unsigned i = n; i-- > 0u && rc == 0;)
    {
      uint32_t in = 0u, out = next, pp[2] = { 0u, 0u };
      next = 0u;
      char       nm[FAT32_NAME_MAX];
      const bool app2 = redir_take (stage[i], ">>", nm, sizeof nm);
      const bool to   = app2 || redir_take (stage[i], ">", nm, sizeof nm);
      if (to)
        {
          if (out != 0u)
            {
              fd_lock l;
              (void)fd_unref_l (out);
              out = 0u;
            }
          rc = file_open (nm, U_O_WRONLY | U_O_CREAT | (app2 ? U_O_APPEND : U_O_TRUNC), &out);
          if (rc != 0)
            shprintf ("  sh: cannot write '%s'%s\n", nm, rc == -U_EBUSY ? ": it is open" : "");
        }
      if (rc == 0 && redir_take (stage[i], "<", nm, sizeof nm))
        {
          rc = file_open (nm, U_O_RDONLY, &in);
          if (rc != 0)
            shprintf ("  sh: cannot read '%s'%s\n", nm, rc == -U_EBUSY ? ": it is being written" : "");
        }
      else if (rc == 0 && i > 0u)
        {
          rc = pipe_make (pp);
          in = pp[0];
          if (rc != 0)
            shprintf ("  sh: no memory for a pipe\n");
        }
      const char* cmd = stage[i];
      while (*cmd == ' ')
        cmd++;
      for (size_t k = std::strlen (stage[i]); k > 0u && stage[i][k - 1u] == ' ';)
        stage[i][--k] = '\0';
      const bool launch = i > 0u || std::strncmp (cmd, "exec ", 5u) == 0
                          || std::strncmp (cmd, "spawn ", 6u) == 0;
      if (rc == 0 && launch)
        {
          char full[332];
          const bool has = std::strncmp (cmd, "exec ", 5u) == 0 || std::strncmp (cmd, "spawn ", 6u) == 0;
          std::snprintf (full, sizeof full, "%s%s", has ? "" : "exec ", cmd);
          s_launch_fd[0] = in;
          s_launch_fd[1] = out;
          rc             = run_simple_cmd (full);
          s_launch_fd[0] = s_launch_fd[1] = 0u;
        }
      else if (rc == 0)
        {
          s_sh_out = out;
          rc       = run_simple_cmd (cmd);
          s_sh_out = 0u;
        }
      {
        fd_lock l; /* the shell's own references */
        (void)fd_unref_l (in);
        if (fd_unref_l (out) != 0)
          shprintf ("  sh: write error\n");
      }
      next = pp[1];
    }
  if (next != 0u) /* a stage failed: what runs already sees the end */
    {
      fd_lock l;
      (void)fd_unref_l (next);
    }
  io_wake ();
  return rc == 0 ? 0 : -1;
}
