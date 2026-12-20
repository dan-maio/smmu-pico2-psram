# os-config.cmake: reads ${PROJECT_SOURCE_DIR}/os_config.json (the OS's
# build-time constants), checks it, and writes ${CMAKE_CURRENT_BINARY_DIR}/gen/
# os_config.h, one '#define NAME value' per entry (NAME = the key in upper
# case). Each value is also a CMake variable CFG_<NAME> (decimal). The file
# is a configure dependency: editing it re-runs this at the next build.

set (OS_CONFIG_JSON "${PROJECT_SOURCE_DIR}/os_config.json")
set (OS_CONFIG_H "${CMAKE_CURRENT_BINARY_DIR}/gen/os_config.h")
if (NOT CMAKE_SCRIPT_MODE_FILE)
  set_property (DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${OS_CONFIG_JSON}")
endif ()
# FRAMES_KB and APP_IMAGE_KB were CMake options: FRAMES_KB is in os_config.json
# now; APP_IMAGE_KB is gone (step 2: the SRAM pool replaced the fixed slots).
foreach (_old FRAMES_KB APP_IMAGE_KB)
  if (DEFINED CACHE{${_old}})
    message (STATUS "OS config: -D${_old} is not used any more (os_config.json): dropped from the cache")
    unset (${_old} CACHE)
  endif ()
endforeach ()
file (READ "${OS_CONFIG_JSON}" _json)

set (_defs "")
string (JSON _nsec LENGTH "${_json}")
math (EXPR _last "${_nsec} - 1")
foreach (_i RANGE ${_last})
  string (JSON _sec MEMBER "${_json}" ${_i})
  string (JSON _type TYPE "${_json}" "${_sec}")
  if (NOT _type STREQUAL "OBJECT")
    continue () # _doc
  endif ()
  string (JSON _n LENGTH "${_json}" "${_sec}")
  math (EXPR _nl "${_n} - 1")
  foreach (_j RANGE ${_nl})
    string (JSON _key MEMBER "${_json}" "${_sec}" ${_j})
    string (JSON _v GET "${_json}" "${_sec}" "${_key}" "value")
    string (JSON _doc ERROR_VARIABLE _e GET "${_json}" "${_sec}" "${_key}" "doc")
    string (TOUPPER "${_key}" _name)
    if (_v MATCHES "^0[xX][0-9a-fA-F]+$")
      math (EXPR _d "${_v}" OUTPUT_FORMAT DECIMAL)
      string (TOUPPER "${_v}" _hex)
      string (REPLACE "0X" "0x" _hex "${_hex}")
      set (_c "${_hex}u")
    elseif (_v MATCHES "^[0-9]+$")
      set (_d "${_v}")
      set (_c "${_v}u")
    else ()
      message (FATAL_ERROR "os_config.json: ${_sec}.${_key}: '${_v}' is not a number or a \"0x...\" string")
    endif ()
    if (DEFINED CFG_${_name})
      message (FATAL_ERROR "os_config.json: ${_key} is defined twice")
    endif ()
    set (CFG_${_name} "${_d}")
    string (APPEND _defs "#define ${_name} ${_c} /* ${_doc} */\n")
  endforeach ()
endforeach ()

# The checks: what the code relies on.
foreach (_k FRAMES_KB FRAMES_MIN_KB MAX_PROCS DEFAULT_STACK_KB THREAD_STACK_KB UOS_THREADS_PER_PROC DEFAULT_HEAP_KB
            SRAM_POOL_KB_ARM SRAM_POOL_KB_RISCV GUEST_MAX_TASKS APP_AREA_BASE APP_AREA_KB APP_AREA_ALIGN
            APP_AREA_BLOCKS LIB_WINDOW_BASE LIB_WINDOW_KB LIB_AREA_KB PSRAM_HEAP_KB
            CODE_ARENA_KB FLASH_BASE FLASH_MB APP_STORE_BASE APP_STORE_MB)
  if (NOT DEFINED CFG_${_k})
    message (FATAL_ERROR "os_config.json: '${_k}' (lower case) is missing")
  endif ()
endforeach ()
# _cfg_check ("message" <if-condition...>)
function (_cfg_check msg)
  if (NOT (${ARGN}))
    message (FATAL_ERROR "os_config.json: ${msg}")
  endif ()
endfunction ()
set (CFG_MAX_PROC_SLOTS 16)
_cfg_check ("max_procs must be 0 (dynamic admission, bounded by max_proc_slots 16) to 16" ${CFG_MAX_PROCS} GREATER_EQUAL 0 AND ${CFG_MAX_PROCS} LESS_EQUAL ${CFG_MAX_PROC_SLOTS})
string (APPEND _defs "#define MAX_PROC_SLOTS ${CFG_MAX_PROC_SLOTS}u /* explicit upper bound for the interrupt/trap-safe process descriptor pool */\n")
_cfg_check ("guest_max_tasks must be 1 to 11 (the 1 KB mailbox: 72 + 80 per task)" ${CFG_GUEST_MAX_TASKS} GREATER_EQUAL 1 AND ${CFG_GUEST_MAX_TASKS} LESS_EQUAL 11)
math (EXPR _fr "${CFG_FRAMES_KB} % 4")
_cfg_check ("frames_kb must be a multiple of 4 (4 KB frames), 4 to 2048 (TLB_MAX_FRAMES 512)" ${CFG_FRAMES_KB} GREATER_EQUAL 4 AND ${CFG_FRAMES_KB} LESS_EQUAL 2048 AND ${_fr} EQUAL 0)
math (EXPR _fm "${CFG_FRAMES_MIN_KB} % 4")
_cfg_check ("frames_min_kb must be a multiple of 4, at least 32, at most frames_kb" ${_fm} EQUAL 0 AND ${CFG_FRAMES_MIN_KB} GREATER_EQUAL 32 AND ${CFG_FRAMES_MIN_KB} LESS_EQUAL ${CFG_FRAMES_KB})
foreach (_k DEFAULT_STACK_KB THREAD_STACK_KB)
  _cfg_check ("${_k} must be 1 to 64 (the loader caps a stack at 64 KB)" ${CFG_${_k}} GREATER_EQUAL 1 AND ${CFG_${_k}} LESS_EQUAL 64)
endforeach ()
# libtlb_smmu's thread -> address space table (searched at every VRAM trap):
# every thread of every process.
math (EXPR CFG_TLB_MAX_THREAD_BINDS "${CFG_MAX_PROC_SLOTS} * (2 + ${CFG_UOS_THREADS_PER_PROC})")
_cfg_check ("max_proc_slots x (2 + uos_threads_per_proc) must be at most 64 (libtlb_smmu's thread binds; now ${CFG_TLB_MAX_THREAD_BINDS})" ${CFG_TLB_MAX_THREAD_BINDS} LESS_EQUAL 64)
string (APPEND _defs "#define TLB_MAX_THREAD_BINDS ${CFG_TLB_MAX_THREAD_BINDS}u /* computed: max_proc_slots x (2 + uos_threads_per_proc) */\n")
# SCL's unwind-table registry (ARM root, native apps): an app's code block,
# its libraries' block and each shared library (a unit in flash) with a
# table register one; at least SCL's 16. A full registry drops the table
# without an error, so size it from max_procs.
math (EXPR CFG_DL_EXIDX_MAX "4 * ${CFG_MAX_PROC_SLOTS}")
if (CFG_DL_EXIDX_MAX LESS 16)
  set (CFG_DL_EXIDX_MAX 16)
endif ()
# The SRAM pool of this root.
if (CMAKE_SYSTEM_PROCESSOR STREQUAL "riscv")
  set (CFG_SRAM_POOL_KB "${CFG_SRAM_POOL_KB_RISCV}")
else ()
  set (CFG_SRAM_POOL_KB "${CFG_SRAM_POOL_KB_ARM}")
endif ()
string (APPEND _defs "#define SRAM_POOL_KB ${CFG_SRAM_POOL_KB}u /* this root's: sram_pool_kb_arm or sram_pool_kb_riscv */\n")
math (EXPR _one "${CFG_DEFAULT_STACK_KB} + ${CFG_DEFAULT_HEAP_KB} + ${CFG_THREAD_STACK_KB}")
foreach (_k SRAM_POOL_KB_ARM SRAM_POOL_KB_RISCV)
  math (EXPR _pm "${CFG_${_k}} % 4")
  _cfg_check ("${_k} must be a multiple of 4 and hold one app with the defaults (default_stack_kb + default_heap_kb + thread_stack_kb = ${_one} KB)" ${_pm} EQUAL 0 AND ${CFG_${_k}} GREATER_EQUAL ${_one})
endforeach ()
math (EXPR _p2 "${CFG_APP_AREA_ALIGN} & (${CFG_APP_AREA_ALIGN} - 1)")
_cfg_check ("app_area_align must be a power of two, at least 8" ${CFG_APP_AREA_ALIGN} GREATER_EQUAL 8 AND ${_p2} EQUAL 0)
math (EXPR _ab "${CFG_APP_AREA_BASE} % ${CFG_APP_AREA_ALIGN}")
math (EXPR _ae "${CFG_APP_AREA_BASE} + ${CFG_APP_AREA_KB} * 1024")
_cfg_check ("app_area_base must be aligned to app_area_align" ${_ab} EQUAL 0)
_cfg_check ("the app area must lie in PSRAM's free gap 0x11080000-0x110FFFFF (L2 tables below, swap above), at least 320 KB (256 KB for the cached apps' globals, the rest for loaded code)" ${CFG_APP_AREA_BASE} GREATER_EQUAL 285736960 AND ${_ae} LESS_EQUAL 286261248 AND ${CFG_APP_AREA_KB} GREATER_EQUAL 320)
_cfg_check ("app_area_blocks must be at least 2" ${CFG_APP_AREA_BLOCKS} GREATER_EQUAL 2)
math (EXPR _lw "${CFG_LIB_WINDOW_KB} % 4")
math (EXPR _la "${CFG_LIB_AREA_KB} % 4")
math (EXPR _lwdiv "${CFG_LIB_AREA_KB} % ${CFG_LIB_WINDOW_KB}")
_cfg_check ("lib_window_base must be 0x11100000 (right above the app area's gap; the swap follows the windows)" ${CFG_LIB_WINDOW_BASE} EQUAL 286261248)
_cfg_check ("lib_window_kb must be a multiple of 4, at least 4" ${_lw} EQUAL 0 AND ${CFG_LIB_WINDOW_KB} GREATER_EQUAL 4)
_cfg_check ("lib_area_kb must be a multiple of lib_window_kb, at most 4096 (the swap keeps at least 3 MB), and at least one window" ${_lwdiv} EQUAL 0 AND ${CFG_LIB_AREA_KB} LESS_EQUAL 4096 AND ${CFG_LIB_AREA_KB} GREATER_EQUAL ${CFG_LIB_WINDOW_KB})
# The PSRAM heap area (ARM root: native apps' heaps grow there when the
# SRAM pool is full) follows the windows; the RISC-V root has no use for
# it and keeps it as swap.
math (EXPR _ph "${CFG_PSRAM_HEAP_KB} % 4")
math (EXPR _ca "${CFG_CODE_ARENA_KB} % 4")
math (EXPR CFG_CODE_ARENA_PAGES "${CFG_CODE_ARENA_KB} / 4")
_cfg_check ("psram_heap_kb must be a multiple of 4" ${_ph} EQUAL 0)
_cfg_check ("code_arena_kb must be a multiple of 4, 0 to 4096, at most 65535 pages" ${_ca} EQUAL 0 AND ${CFG_CODE_ARENA_KB} GREATER_EQUAL 0 AND ${CFG_CODE_ARENA_KB} LESS_EQUAL 4096 AND ${CFG_CODE_ARENA_PAGES} LESS_EQUAL 65535)
# Code arena metadata: a 4 KB staging block followed by 16 bytes per page
# descriptor, rounded to a 4 KB PSRAM block. 0 bytes when the arena is
# disabled. (The probe/OS integration uses this staging block; it can move
# to SRAM later without changing the code_vmem core contract.)
if (CFG_CODE_ARENA_PAGES GREATER 0)
  math (EXPR _cm "(${CFG_CODE_ARENA_PAGES} * 16 + 4096 + 4095) / 4096")
  math (EXPR CFG_CODE_ARENA_META_KB "${_cm} * 4")
else ()
  set (CFG_CODE_ARENA_META_KB 0)
endif ()
math (EXPR _pl "${CFG_LIB_AREA_KB} + ${CFG_PSRAM_HEAP_KB} + ${CFG_CODE_ARENA_KB} + ${CFG_CODE_ARENA_META_KB}")
_cfg_check ("lib_area_kb + psram_heap_kb + code_arena_kb + code-arena metadata at most 4096 (the swap keeps at least 3 MB; now ${_pl})" ${_pl} LESS_EQUAL 4096)
if (CMAKE_SYSTEM_PROCESSOR STREQUAL "riscv")
  set (CFG_PSRAM_HEAP_ROOT_KB 0)
else ()
  set (CFG_PSRAM_HEAP_ROOT_KB "${CFG_PSRAM_HEAP_KB}")
endif ()
math (EXPR CFG_PSRAM_HEAP_BASE "${CFG_LIB_WINDOW_BASE} + ${CFG_LIB_AREA_KB} * 1024" OUTPUT_FORMAT HEXADECIMAL)
string (APPEND _defs "#define PSRAM_HEAP_BASE ${CFG_PSRAM_HEAP_BASE}u /* computed: after the library windows */\n")
string (APPEND _defs "#define PSRAM_HEAP_ROOT_KB ${CFG_PSRAM_HEAP_ROOT_KB}u /* this root's PSRAM heap area (0 on RISC-V) */\n")
# The executable code arena follows this root's heap area (library area on
# RISC-V), then its descriptor metadata block. All are taken from swap.
math (EXPR CFG_CODE_ARENA_BASE "${CFG_PSRAM_HEAP_BASE} + ${CFG_PSRAM_HEAP_ROOT_KB} * 1024" OUTPUT_FORMAT HEXADECIMAL)
if (CFG_CODE_ARENA_PAGES GREATER 0)
  math (EXPR _cs "${CFG_CODE_ARENA_BASE} + ${CFG_CODE_ARENA_KB} * 1024" OUTPUT_FORMAT HEXADECIMAL)
  math (EXPR _cd "${CFG_CODE_ARENA_BASE} + ${CFG_CODE_ARENA_KB} * 1024 + 4096" OUTPUT_FORMAT HEXADECIMAL)
  set (CFG_CODE_ARENA_STAGING_BASE "${_cs}")
  set (CFG_CODE_ARENA_DESC_BASE "${_cd}")
else ()
  set (CFG_CODE_ARENA_STAGING_BASE 0)
  set (CFG_CODE_ARENA_DESC_BASE 0)
endif ()
string (APPEND _defs "#define CODE_ARENA_BASE ${CFG_CODE_ARENA_BASE}u /* computed: executable code arena after the heap/library area */\n")
string (APPEND _defs "#define CODE_ARENA_STAGING_BASE ${CFG_CODE_ARENA_STAGING_BASE}u /* computed: 4 KB staging block (0 when code_arena_kb is 0) */\n")
string (APPEND _defs "#define CODE_ARENA_DESC_BASE ${CFG_CODE_ARENA_DESC_BASE}u /* computed: code_page_t metadata after staging (0 when code_arena_kb is 0) */\n")
string (APPEND _defs "#define CODE_ARENA_PAGES ${CFG_CODE_ARENA_PAGES}u /* 4 KB executable code pages (code_arena_kb / 4) */\n")
string (APPEND _defs "#define CODE_ARENA_META_KB ${CFG_CODE_ARENA_META_KB}u /* computed: descriptor metadata block, taken from swap */\n")
# The PSRAM swap tier starts after the windows, heap area, code arena and
# its metadata: its offset in PSRAM.
math (EXPR CFG_TLB_PSRAM_SWAP_OFF "${CFG_LIB_WINDOW_BASE} - 285212672 + (${CFG_LIB_AREA_KB} + ${CFG_PSRAM_HEAP_ROOT_KB} + ${CFG_CODE_ARENA_KB} + ${CFG_CODE_ARENA_META_KB}) * 1024")
string (APPEND _defs "#define TLB_PSRAM_SWAP_OFF ${CFG_TLB_PSRAM_SWAP_OFF}u /* computed: the PSRAM swap tier starts after the library windows, heap area, code arena and metadata */\n")
# Nominal PSRAM swap size, one decimal, as text ("6.5 MB").
math (EXPR _swap_kb "8192 - ${CFG_TLB_PSRAM_SWAP_OFF} / 1024")
math (EXPR _swap_tenths "(${_swap_kb} * 10 + 512) / 1024")
math (EXPR _swap_whole "${_swap_tenths} / 10")
math (EXPR _swap_frac "${_swap_tenths} % 10")
string (APPEND _defs "#define PSRAM_SWAP_MB_STR \"${_swap_whole}.${_swap_frac} MB\" /* computed: 8 MB minus the swap offset */\n")
math (EXPR _sb "${CFG_APP_STORE_BASE} % 4096")
math (EXPR _se "${CFG_APP_STORE_BASE} + ${CFG_APP_STORE_MB} * 1048576")
math (EXPR _fe "${CFG_FLASH_BASE} + ${CFG_FLASH_MB} * 1048576")
_cfg_check ("the app store must be 4 KB aligned and inside the flash" ${_sb} EQUAL 0 AND ${CFG_APP_STORE_BASE} GREATER ${CFG_FLASH_BASE} AND ${_se} LESS_EQUAL ${_fe})

file (CONFIGURE OUTPUT "${OS_CONFIG_H}" CONTENT
"/* os_config.h: generated by cmake/os-config.cmake from os_config.json.
 * Do not edit: edit os_config.json, the next build re-generates it. */
#ifndef OS_CONFIG_H
#define OS_CONFIG_H

${_defs}
#endif /* OS_CONFIG_H */
" @ONLY)
message (STATUS "OS config: ${OS_CONFIG_JSON} -> ${OS_CONFIG_H} (max_procs ${CFG_MAX_PROCS}, SRAM pool ${CFG_SRAM_POOL_KB} KB, app defaults: stacks ${CFG_DEFAULT_STACK_KB}+${CFG_THREAD_STACK_KB} KB, heap ${CFG_DEFAULT_HEAP_KB} KB, app area ${CFG_APP_AREA_KB} KB, PSRAM heap ${CFG_PSRAM_HEAP_ROOT_KB} KB)")
