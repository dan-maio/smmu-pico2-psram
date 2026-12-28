/*
 * rv_sup_exports.h - What RISC-V .ELF guest apps can import from rv_sup.
 *
 * On the ARM root, a RISC-V .ELF app runs on Core 1 under rv_sup. Its C and
 * C++ runtime (malloc and new/delete on the slot heap, exit, errno, atexit,
 * guards, exceptions and RTTI, the frame tables of its modules) is RISC-V
 * code in rv_sup (rv_rt.c, libsupc++, libgcc's DWARF unwinder), so a call
 * is a plain function call on the same core. The RISC-V root gives its own
 * RISC-V apps the same names (main.cpp, g_app_exports).
 *
 * One list, used twice:
 *   - rv_sup (rv_exports.c) builds a table: the number of entries, then the
 *     addresses in this order; the word at RV_SUP_EXPORTS_PTR points at it;
 *   - Core 0 (main.cpp, ARM root) has the names, in the same order: it links
 *     a guest's undefined symbol to the address at the same index, read
 *     from the rv_sup image it copies to Core 1.
 * Add a name here and nowhere else.
 */
#ifndef RP2350_RV_SUP_EXPORTS_H_
#define RP2350_RV_SUP_EXPORTS_H_

#define RV_SUP_EXPORTS(X)                                                     \
  /* C++ allocation on the slot heap (Itanium names, 32-bit size_t) */      \
  X (_Znwj) X (_Znaj) X (_ZnwjRKSt9nothrow_t) X (_ZnajRKSt9nothrow_t)       \
  X (_ZdlPv) X (_ZdaPv) X (_ZdlPvj) X (_ZdaPvj)                             \
  X (_ZdlPvRKSt9nothrow_t) X (_ZdaPvRKSt9nothrow_t) X (_ZSt7nothrow)        \
  /* C allocation, on the same heap */                                      \
  X (malloc) X (free) X (calloc) X (realloc) X (abort)                      \
  /* the end of the task: exit () of libc-riscv.lib; errno, per task */     \
  X (__unix_exit) X (__errno)                                               \
  /* C++ ABI: pure virtual, global destructors, function-local statics */   \
  X (__cxa_pure_virtual) X (__cxa_deleted_virtual)                          \
  X (__cxa_atexit) X (atexit) X (__dso_handle)                              \
  X (__cxa_guard_acquire) X (__cxa_guard_release) X (__cxa_guard_abort)     \
  /* memory and string helpers (newlib nano) */                             \
  X (memcpy) X (memmove) X (memset) X (memcmp) X (strlen) X (strcmp)        \
  /* the frame tables of each module (crtbegin.o's constructor) */          \
  X (__register_frame_info) X (__deregister_frame_info)                     \
  /* C++ exceptions: throwing and catching (libsupc++) */                   \
  X (__cxa_allocate_exception) X (__cxa_free_exception) X (__cxa_throw)     \
  X (__cxa_rethrow) X (__cxa_begin_catch) X (__cxa_end_catch)               \
  X (__cxa_get_exception_ptr)                                               \
  X (__cxa_current_exception_type) X (__cxa_call_unexpected)                \
  X (__cxa_bad_cast) X (__cxa_bad_typeid) X (_ZSt9terminatev)               \
  /* the personality routine and the unwinder (libgcc, DWARF) */            \
  X (__gxx_personality_v0) X (_Unwind_Resume)                               \
  /* RTTI: dynamic_cast, the type-info class vtables */                     \
  X (__dynamic_cast)                                                        \
  X (_ZTVN10__cxxabiv117__class_type_infoE)                                 \
  X (_ZTVN10__cxxabiv120__si_class_type_infoE)                              \
  X (_ZTVN10__cxxabiv121__vmi_class_type_infoE)                             \
  X (_ZTVN10__cxxabiv119__pointer_type_infoE)                               \
  /* type_info of the fundamental types (catch (int), ...) */               \
  X (_ZTIa) X (_ZTIb) X (_ZTIc) X (_ZTIh) X (_ZTIs) X (_ZTIt) X (_ZTIi)     \
  X (_ZTIj) X (_ZTIl) X (_ZTIm) X (_ZTIx) X (_ZTIy) X (_ZTIf) X (_ZTId)     \
  X (_ZTIPKc) X (_ZTIPc) X (_ZTIPKv) X (_ZTIPv)                             \
  /* std::exception, std::bad_alloc, std::bad_cast, std::bad_typeid */      \
  X (_ZTISt9exception) X (_ZTVSt9exception) X (_ZNKSt9exception4whatEv)     \
  X (_ZNSt9exceptionD0Ev) X (_ZNSt9exceptionD1Ev) X (_ZNSt9exceptionD2Ev)   \
  X (_ZTISt9bad_alloc) X (_ZTVSt9bad_alloc) X (_ZNKSt9bad_alloc4whatEv)     \
  X (_ZNSt9bad_allocD0Ev) X (_ZNSt9bad_allocD1Ev) X (_ZNSt9bad_allocD2Ev)   \
  X (_ZTISt8bad_cast) X (_ZTISt10bad_typeid)                                \
  /* called by libsupc++ and the unwinder (in user mode: the gate) */       \
  X (__cxa_get_globals) X (__cxa_get_globals_fast) X (__wrap__Unwind_Find_FDE) \
  X (_ZN9__gnu_cxx27__verbose_terminate_handlerEv) X (__wrap__Unwind_DeleteException) \
  /* word atomics: apps are built without the A extension (in M-mode) */  \
  X (__atomic_fetch_add_4) X (__atomic_fetch_sub_4) X (__atomic_fetch_and_4) \
  X (__atomic_fetch_or_4) X (__atomic_fetch_xor_4) X (__atomic_exchange_4)   \
  X (__atomic_compare_exchange_4)

#endif /* RP2350_RV_SUP_EXPORTS_H_ */
