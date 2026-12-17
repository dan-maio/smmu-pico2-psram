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
# FRAMES_KB and APP_IMAGE_KB were CMake options: they are in os_config.json now.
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
foreach (_k FRAMES_KB MAX_PROCS APP_IMAGE_KB DEFAULT_STACK_KB THREAD_STACK_KB UOS_THREADS_PER_PROC DEFAULT_HEAP_KB
            SRAM_POOL_KB GUEST_MAX_TASKS APP_AREA_BASE APP_AREA_KB APP_AREA_ALIGN
            APP_AREA_BLOCKS LIB_WINDOW_BASE LIB_WINDOW_KB LIB_AREA_KB FLASH_BASE FLASH_MB
            APP_STORE_BASE APP_STORE_MB)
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
_cfg_check ("max_procs must be at least 1" ${CFG_MAX_PROCS} GREATER_EQUAL 1)
_cfg_check ("guest_max_tasks must be 1 to 11 (the 1 KB mailbox: 72 + 80 per task)" ${CFG_GUEST_MAX_TASKS} GREATER_EQUAL 1 AND ${CFG_GUEST_MAX_TASKS} LESS_EQUAL 11)
math (EXPR _fr "${CFG_FRAMES_KB} % 4")
_cfg_check ("frames_kb must be a multiple of 4 (4 KB frames), 4 to 2048 (TLB_MAX_FRAMES 512)" ${CFG_FRAMES_KB} GREATER_EQUAL 4 AND ${CFG_FRAMES_KB} LESS_EQUAL 2048 AND ${_fr} EQUAL 0)
_cfg_check ("guest_max_tasks must be >= max_procs (a guest uses the mailbox task of its slot's index)" ${CFG_GUEST_MAX_TASKS} GREATER_EQUAL ${CFG_MAX_PROCS})
foreach (_k APP_IMAGE_KB DEFAULT_STACK_KB THREAD_STACK_KB)
  _cfg_check ("${_k} must be at least 1" ${CFG_${_k}} GREATER_EQUAL 1)
endforeach ()
math (EXPR _tb "${CFG_MAX_PROCS} * (2 + ${CFG_UOS_THREADS_PER_PROC})")
_cfg_check ("uos_threads_per_proc must be >= 0, and max_procs x (2 + uos_threads_per_proc) <= 16 (libtlb_smmu's thread binds; now ${_tb})" ${CFG_UOS_THREADS_PER_PROC} GREATER_EQUAL 0 AND ${_tb} LESS_EQUAL 16)
math (EXPR _p2 "${CFG_APP_AREA_ALIGN} & (${CFG_APP_AREA_ALIGN} - 1)")
_cfg_check ("app_area_align must be a power of two, at least 8" ${CFG_APP_AREA_ALIGN} GREATER_EQUAL 8 AND ${_p2} EQUAL 0)
math (EXPR _ab "${CFG_APP_AREA_BASE} % ${CFG_APP_AREA_ALIGN}")
math (EXPR _ae "${CFG_APP_AREA_BASE} + ${CFG_APP_AREA_KB} * 1024")
_cfg_check ("app_area_base must be aligned to app_area_align" ${_ab} EQUAL 0)
_cfg_check ("the app area must lie in PSRAM's free gap 0x11080000-0x110FFFFF (L2 tables below, swap above), at least 4 KB" ${CFG_APP_AREA_BASE} GREATER_EQUAL 285736960 AND ${_ae} LESS_EQUAL 286261248 AND ${CFG_APP_AREA_KB} GREATER_EQUAL 4)
_cfg_check ("app_area_blocks must be at least 2" ${CFG_APP_AREA_BLOCKS} GREATER_EQUAL 2)
math (EXPR _lw "${CFG_LIB_WINDOW_KB} % 4")
math (EXPR _la "${CFG_LIB_AREA_KB} % 4")
math (EXPR _ln "${CFG_MAX_PROCS} * ${CFG_LIB_WINDOW_KB}")
_cfg_check ("lib_window_base must be 0x11100000 (right above the app area's gap; the swap follows the windows)" ${CFG_LIB_WINDOW_BASE} EQUAL 286261248)
_cfg_check ("lib_window_kb must be a multiple of 4, at least 4" ${_lw} EQUAL 0 AND ${CFG_LIB_WINDOW_KB} GREATER_EQUAL 4)
_cfg_check ("lib_area_kb must be a multiple of 4, at most 4096 (the swap keeps at least 2.5 MB), and hold max_procs x lib_window_kb (${_ln} KB)" ${_la} EQUAL 0 AND ${CFG_LIB_AREA_KB} LESS_EQUAL 4096 AND ${CFG_LIB_AREA_KB} GREATER_EQUAL ${_ln})
# The PSRAM swap tier starts after the windows: its offset in PSRAM.
math (EXPR CFG_TLB_PSRAM_SWAP_OFF "${CFG_LIB_WINDOW_BASE} - 285212672 + ${CFG_LIB_AREA_KB} * 1024")
string (APPEND _defs "#define TLB_PSRAM_SWAP_OFF ${CFG_TLB_PSRAM_SWAP_OFF}u /* computed: the PSRAM swap tier starts after the library windows */\n")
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
message (STATUS "OS config: ${OS_CONFIG_JSON} -> ${OS_CONFIG_H} (max_procs ${CFG_MAX_PROCS}, image ${CFG_APP_IMAGE_KB} KB, stacks ${CFG_DEFAULT_STACK_KB}+${CFG_THREAD_STACK_KB} KB, app area ${CFG_APP_AREA_KB} KB)")
