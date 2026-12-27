/*
 * arm_sup_exports.h - What ARM .ELF guest apps can import from arm_sup.
 *
 * On the RISC-V root, an ARM .ELF app runs on Core 1 under arm_sup. Its
 * C++ runtime (new/delete on the slot heap, atexit, guards, the memory
 * helpers GCC calls by itself, exceptions and RTTI) is ARM code in arm_sup, so a call is a
 * plain function call on the same core.
 *
 * One list, used twice:
 *   - arm_sup (arm_exports.c) builds a table: the number of entries, then
 *     the addresses in this order; word 7 of its vector table points at it;
 *   - Core 0 (main.cpp) has the names, in the same order: it links a
 *     guest's undefined symbol to the address at the same index, read from
 *     the arm_sup image it copies to Core 1.
 * Add a name here and nowhere else.
 */
#ifndef RP2350_ARM_SUP_EXPORTS_H_
#define RP2350_ARM_SUP_EXPORTS_H_

#define ARM_SUP_VEC_EXPORTS 7u /* vector word: address of the table */
#define ARM_SUP_VEC_API     8u /* vector word: &g_arm_api (libunix's __unix_sys) */

#define ARM_SUP_EXPORTS(X)                                                    \
  /* C++ allocation on the slot heap (Itanium names, 32-bit size_t) */      \
  X (_Znwj) X (_Znaj) X (_ZnwjRKSt9nothrow_t) X (_ZnajRKSt9nothrow_t)       \
  X (_ZdlPv) X (_ZdaPv) X (_ZdlPvj) X (_ZdaPvj)                             \
  X (_ZdlPvRKSt9nothrow_t) X (_ZdaPvRKSt9nothrow_t) X (_ZSt7nothrow)        \
  /* C allocation, on the same heap */                                      \
  X (malloc) X (free) X (calloc) X (realloc)                                \
  /* the end of the task: exit () of libc-arm.lib; its errno */              \
  X (__unix_exit) X (__errno)                                               \
  /* C++ ABI: pure virtual, global destructors, function-local statics */   \
  X (__cxa_pure_virtual) X (__cxa_deleted_virtual)                          \
  X (__aeabi_atexit) X (__cxa_atexit) X (atexit) X (__dso_handle)           \
  X (__cxa_guard_acquire) X (__cxa_guard_release) X (__cxa_guard_abort)     \
  /* memory and string helpers (newlib nano) */                             \
  X (memcpy) X (memmove) X (memset) X (memcmp) X (strlen) X (strcmp)        \
  X (__aeabi_memcpy) X (__aeabi_memcpy4) X (__aeabi_memcpy8)                \
  X (__aeabi_memmove) X (__aeabi_memmove4) X (__aeabi_memmove8)             \
  X (__aeabi_memset) X (__aeabi_memset4) X (__aeabi_memset8)                \
  X (__aeabi_memclr) X (__aeabi_memclr4) X (__aeabi_memclr8)                \
  /* C++ exceptions: throwing and catching (libsupc++) */                   \
  X (__cxa_allocate_exception) X (__cxa_free_exception) X (__cxa_throw)     \
  X (__cxa_rethrow) X (__cxa_begin_catch) X (__cxa_end_catch)               \
  X (__cxa_end_cleanup) X (__cxa_get_exception_ptr)                         \
  X (__cxa_current_exception_type) X (__cxa_call_unexpected)                \
  X (__cxa_bad_cast) X (__cxa_bad_typeid) X (_ZSt9terminatev)               \
  /* personality routines and the unwinder (libgcc, ARM EHABI) */           \
  X (__gxx_personality_v0) X (__aeabi_unwind_cpp_pr0)                       \
  X (__aeabi_unwind_cpp_pr1) X (__aeabi_unwind_cpp_pr2) X (_Unwind_Resume)  \
  /* RTTI: dynamic_cast, type_info, the type-info class vtables */          \
  X (__dynamic_cast) X (_ZNKSt9type_infoeqERKS_)                            \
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
  X (__cxa_get_globals) X (__cxa_get_globals_fast) X (abort)                \
  X (__gnu_Unwind_Find_exidx) X (_ZN9__gnu_cxx27__verbose_terminate_handlerEv)

#endif /* RP2350_ARM_SUP_EXPORTS_H_ */
