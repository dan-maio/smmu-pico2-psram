# libunix API, ABI and app/library constraints (dyn/PSRAM tree)

Verified against `tests/rp2350-unix-lite/unix_abi.h`,
`tests/rp2350-unix-lite/libunix/unix.h`, `libunix/*.c`, `main.cpp`,
`docs/new_app.md`, `docs/libraries.md`, `docs/dynamic_design.md` and host
shim `host/unix_host.h`.

## 1. App entry, arguments, output, exit

- Entry `int main (int argc, char** argv)` via libunix `crt0.c`
  (`app_entry(const unix_api_t*, uint32_t arg)`).
- `argv[0]` is app file name; max 8 arguments including name
  (`UNIX_MAX_ARGS 8`), strings total 128 B in `unix_args_t`; excess cut
  with warning.
- Return value is exit code (`exit 0x...` reported by shell/wait; -1
  fatal).
- Output goes to process's dynamic PTY channel (`tty1..8`), or headless;
  `printf`/`vprintf`/`snprintf`/`vsnprintf`/`puts`/`putchar`/`getchar`
  implemented (formats `%d %i %u %x %X %o %c %s %p %f %%`, width/precision/
  flags, no `%lld`; `%f` in float). `getchar` blocks, EOF on kill.
- `sys_getc_nonblock()` returns key 0..255 or EOF if none.

## 2. libunix functions (`unix.h`)

- **stdio:** `printf`, `vprintf`, `snprintf`, `vsnprintf`, `puts`,
  `putchar`, `getchar`.
- **string.h:** `memcpy`, `memmove`, `memset`, `memcmp`, `strlen`,
  `strcmp`, `strncmp`, `strcpy`, `strcat`, `strncpy`, `strchr`.
- **stdlib:** `atoi`, `strtol`, `abs`.
- **process/time:** `getpid`, `usleep` (1 ms steps), `sleep`,
  `sched_yield`, `sched_getcpu` (0/1; guest reports 1 on Core 1).
- **mmap:** `mmap(addr,len,prot,flags,fd,off)`, `munmap`, `mprotect`;
  anonymous VRAM only (`MAP_ANONYMOUS`, `MAP_PRIVATE`, `MAP_SHARED`,
  `MAP_FIXED`, `MAP_GUARD`), VRAM window `0x60000000` (256 MB virtual);
  shared named memory window top 1 MB (`0x6FF00000`, 16 segments, names
  <24 chars, trailing guard page).
- **sys extensions:** `sys_vmalloc`, `sys_vfree`, `sys_getasid`,
  `sys_cycles`, `sys_write_file(name,data,len)`, `sys_read_file(name,dst,
  max,out_len)`, `sys_thread_create(fn,arg)`, `sys_thread_join(tid)`,
  `sys_should_stop`, `sys_shm_open(name,bytes,flags)`,
  `sys_shm_close`, `sys_shm_unlink`, `sys_getc_nonblock`,
  `sys_atomic_add(addr,delta)`, `sys_vread(va,dst,len)`,
  `sys_vwrite(va,src,len)`, `sys_flash_map(name,size)` (XIP pointer),
  `sys_flash_mmap(name,size)` (read-only private VRAM view),
  `sys_flash_mmap_rw(name,size)` (copy-on-write writable VRAM view),
  `sys_overlay_load(name)` (Level-2A: swap the calling paged app's reserved
  overlay window to overlay ELF `name`, return its `overlay_entry`/
  `app_entry`, or NULL on error; old overlay pointers become invalid).
- Raw `unix_api_t` table includes all above; extend table only by appending
  entries (older apps unaffected).

### Memory, heap, stack, learned sizes

- Process gets dynamic blocks from one SRAM arena shared with TLB frames:
  on the cached path globals are in PSRAM `Cache Data` (or library window/
  fixed VA), with heap and main stack as separate pool blocks; on PSRAM
  fallback globals+first heap share one block and main stack is separate;
  without PSRAM (not this board's default path) code+globals+heap+stack one
  block. PSRAM app area holds fallback RAM code/temp buffers (first 256 KB)
  and cached app globals (`Cache Data`, last 256 KB); cached code streams
  to flash.
- ARM root: globals+heap may fall back to 1 MB PSRAM heap area if pool
  can't fit; stacks always SRAM. Native heap grows by pool regions (then
  PSRAM heap on ARM), up to 7 extra blocks (`min 8 KB`, doubling), freed
  when empty. Guest heap grows via `RV_RPC_HEAP_GROW` up to 4 regions
  (pool then PSRAM heap on ARM), shared with allocator.
- `UNIX_APP_NEEDS` is minimum/hint; OS measures with `memstat` and gives
  learned sizes next run (RAM-only; stack +50% min 1 KB margin; killed
  runs learn with bigger margin; values only grow). Stack default 16 KB,
  heap 8 KB, second-thread stack 4 KB; stacks capped 64 KB; fields
  rounded 32 B.
- Second thread: `sys_thread_create()` creates one extra worker thread per
  process (`thread id 1` currently); guest always returns -1. Native ARM
  root µOS++ API may create up to `uos_threads_per_proc` (2) more threads
  whose stacks come from heap. `sys_thread_join(tid)` returns worker
  return value.
- `sys_should_stop()` non-zero after kill/Ctrl-C; long loops poll it.
- **Memory rule:** large buffers in VRAM (`mmap`/`sys_vmalloc`/
  `.vram_bss`), copied in blocks with `sys_vread`/`sys_vwrite`; keep local
  stack buffers small (no automatic stack-overflow trap; learned sizing
  only next run). Direct PSRAM globals/heap allowed (cached alias, slower
  than SRAM and shares XIP cache).

### Important semantics

- **VRAM:** direct load/store traps and emulates (~2 µs); bulk copy via
  `sys_vread`/`sys_vwrite`; `sys_atomic_add` works on VRAM (SIO lock 31)
  and SRAM atomics; guest VRAM ops go through RPC.
- **SHM:** named global across ISAs/processes; `sys_atomic_add` for
  cross-core counters/flags; `SHM_CREAT/SHM_EXCL/SHM_TRUNC`; max 16
  segments; `shm` shell lists; `shm rm` unlinks/reclaims.
- **Flash data files:** created by `flash put FILE [NAME]` in app store;
  `sys_flash_map` returns XIP pointer, `sys_flash_mmap` read-only VRAM
  view (clean page dropped on eviction, no swap writes),
  `sys_flash_mmap_rw` copy-on-write writable VRAM view (dirty pages go to
  swap; file in flash unchanged); free with `munmap`; NULL if absent.
- **File I/O:** `sys_write_file`/`sys_read_file` target FAT32 root files
  (long names handled; simple names safest); `read_file` returns -2 if
  missing; no directories/seek in libunix API.
- **Guest RPC:** every guest syscall/VRAM trap is synchronous mailbox round
  trip to Core 0 `guest-proxy`; keep blocks large, avoid per-element traps
  or printf in hot loops; check stop/progress. Paged/overlay guests also use
  `RV_RPC_CODE_FAULT` and `RV_RPC_OVERLAY_LOAD = 31`; an overlay load that
  needs a Flash write parks the supervisor in its RPC wait loop on
  `sup_halt_req` while Core 0 programs Flash.
- **Host Linux shim differences:** `mmap` strips `MAP_FIXED` (hint),
  adds `MAP_PRIVATE`; threads are pthreads; SHM uses
  `/dev/shm/unixmixt_*`; `sys_vread/vwrite` memcpy; `sys_should_stop`
  SIGINT/SIGTERM; files in cwd, 8.3 translation; flash map reads ordinary
  cwd files; `sys_getasid` 1; not an MMU/guest/flash emulator.

## 3. `UNIX_APP_NEEDS` / `.unix_needs`

Macro in `unix.h` emits static `used` `unix_needs_t` in `.unix_needs`:
magic `0x4E58554E` (`NUXN`), version 2 (`overlay_pages` field; version 1
accepted), fields in order `stack`, `heap`, `thread_stack`, `flags`,
`overlay_pages` (bytes). Missing/zero field takes defaults from
`os_config.json` (16 KB stack / 8 KB heap / 4 KB thread stack). Stacks
capped 64 KB; sizes rounded 32 B; heap first region may grow (native) or
guest asks extra regions.

`UNIX_CODE_IN_SRAM` (`flags` bit 0) asks for whole app in SRAM pool block,
never PSRAM/flash cache, **no libraries** (they need app area), and pool
must hold file while loading.

`UNIX_CODE_PAGED` (`flags` bit 1) opts a single-module app into the
code-VMEM arena when `code_arena_kb > 0` (current `os_config.json`: 512);
`.overlay_pages` reserves that many trailing arena pages as a fixed Level-2A
overlay window (`span_pages + overlay_pages <= CODE_ARENA_PAGES`, 128 pages
at 512 KB). Overlay ELFs set `UNIX_CODE_OVERLAY` (`flags` bit 2), export
`overlay_entry`, and must be self-contained read-only code/rodata (no
`.data`/`.bss`, no `.lib` imports) linked for the parent window; they are
loaded/cached in Flash `FK_APP` entries (`overlay=1`, format
`dyn-share-objhdr-v5`, per-page CRC) via `sys_overlay_load(name)` (guest
RPC `RV_RPC_OVERLAY_LOAD = 31`). Switching invalidates all previous overlay
pointers.

Guard macro with `#ifndef __linux__` in portable sources. Inspect with
`readelf -x .unix_needs`.

**Learned sizing interaction:** explicit needs are a minimum, not exact
(`memstat_size`: if `nd.declared`, field = max(declared, learned);
otherwise defaults are replaced by learned values). `memstat` therefore
can give a next run *less* than defaults once it has measured a lighter
use, while a declared `.stack`/`.heap`/`.thread_stack` stays a floor. Keep
realistic minimums for deep stack/guest needs; learned values are RAM-only
(not persisted across reboot) and only grow within a boot.

## 4. Runtime imports available to apps/libraries

Native apps: OS exports `malloc/free/calloc/realloc`, `new`/`delete` forms,
`std::nothrow`, `atexit`, `__aeabi_atexit`/`__cxa_atexit`, C++ guards,
exceptions/RTTI (`__cxa_*`, `__gxx_personality_*`, typeinfo), `__unix_exit`,
`__errno`, mem/string helpers, math `sinf cosf logf sqrtf log` (ARM root via
`g_app_exports`/`g_lib_exports`; RISC-V runtime with frame symbols); ARM
root native also µOS++ export table `g_uos_exports` (661 symbols, +72 KB
flash; tied to kernel build; no µOS++ API on RISC-V root/guests).
Guests: same class from `arm_sup` / `rv_sup`; guest math from
`m-arm.lib`/`m-riscv.lib` (or explicit library), not `-lm` in app.
RISC-V EH apps/modules need `app_elf_eh.ld`, `crtbegin-rv.o` first,
`crtend-rv.o` last, and register frame tables; ARM carries sorted
`.ARM.exidx`.

Libraries must not assume own runtime: libunix/libgcc code localized; their
imports from OS/supervisor or same-ISA libs; `U __unix_sys` normal (loader
binds API table per group); no TLS (`thread_local`/`__thread`);
constructors/destructors allowed and ordered dependencies first; `libc-*`
newlib and `m-*` math built by `libs/Makefile` special rules.

## 5. Library link rules quick matrix

| Item | Rule |
|---|---|
| File name | `name-arm.lib` / `name-riscv.lib`, ≤63 chars |
| Link | `-r ... app_elf.ld`, no crt0/main; libunix + libgcc-app linked and localized |
| Exports | own source globals only; helpers `static`; lowercase `nm` entries local |
| Imports | OS/supervisor or other same-ISA library; app-defined imports -> linked with app; cycles one unit |
| Math | don't link `-lm` into general lib; guest `m-isa.lib`, native OS math |
| C++ | no-EH flags default; EH requires `-fexceptions -frtti`; RISC-V needs `app_elf_eh.ld` + crtbegin/crtend and localize `__dso_handle` |
| Placement | files cached `FK_LIBFILE`; per-slot shared unit `FK_LIBUNIT` code XIP + globals in 64 KB PSRAM window; marked `.unix_share` self-contained library is one global `FK_LIBSHARE` (code XIP + data template, private fixed-VA mapping in `0x6F000000`–`0x6FEFFFFF`); per-app libs with app; second slot instance same app uses PSRAM mode |
| Newlib | `libc-arm.lib` / `libc-riscv.lib` built from newlib-nano objects, allocator/syscall shim, `__errno` from OS; imports `malloc/free/calloc/realloc`, `__errno`, `__unix_exit`, `__unix_sys` (ARM also `__aeabi_unwind_cpp_pr0`); `calls.sh` checks ARM short calls |
| Host | all fixture sources must build as Linux `.so` and pass host gate |
