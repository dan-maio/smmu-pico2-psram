# The apps the OS carries in flash and installs on the SD card at boot
# (hello-arm.elf, mat-riscv.elf, ...), plus the guest supervisor for the other ISA
# (rv_sup on the ARM root, arm_sup on the RISC-V root), and the header
# seed_apps.h / seed_apps_rv.h that holds them.
#
# They are freestanding position-independent binaries, no kernel, no libc,
# and half of them are for the other ISA than the root, so they are built
# with custom commands calling both compilers: the xPacks of package.json,
# in xpacks/.bin (`xpm install`).

set (XPACKS_BIN "${PROJECT_SOURCE_DIR}/xpacks/.bin")
foreach (_tool ARM_GCC:arm-none-eabi-gcc ARM_CXX:arm-none-eabi-g++
               ARM_OBJCOPY:arm-none-eabi-objcopy ARM_AR:arm-none-eabi-ar
               RV_GCC:riscv-none-elf-gcc RV_CXX:riscv-none-elf-g++
               RV_OBJCOPY:riscv-none-elf-objcopy RV_AR:riscv-none-elf-ar)
  string (REPLACE ":" ";" _tool "${_tool}")
  list (GET _tool 0 _var)
  list (GET _tool 1 _name)
  find_program (${_var} ${_name} PATHS "${XPACKS_BIN}" NO_DEFAULT_PATH)
  if (NOT ${_var})
    message (FATAL_ERROR "${XPACKS_BIN}/${_name} is missing: run 'xpm install' first.")
  endif ()
endforeach ()
find_package (Python3 REQUIRED COMPONENTS Interpreter)

set (LITE "${PROJECT_SOURCE_DIR}/tests/rp2350-unix-lite")
set (MIXT "${PROJECT_SOURCE_DIR}/tests/rp2350-unix-mixt")
set (APPS_DIR "${CMAKE_CURRENT_BINARY_DIR}/apps")
file (MAKE_DIRECTORY "${APPS_DIR}")

set (ARM_CPU -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16)
set (ARM_SUP_CFLAGS ${ARM_CPU} -Os -ffreestanding -nostdlib -Wall -Wextra
                    -I${CMAKE_CURRENT_BINARY_DIR}/gen
                    -ffunction-sections -fdata-sections -Wl,--gc-sections)

set (RV_ARCH -march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32)
set (RV_SUP_CFLAGS ${RV_ARCH} -Os -ffreestanding -nostdlib -Wall -Wextra
                   -I${CMAKE_CURRENT_BINARY_DIR}/gen -I${PROJECT_SOURCE_DIR}/tlb_smmu/include)

# sup_bin (<name> ARM|RV SOURCES <src...> DEPENDS <hdr...> FLAGS <...>
#          LIBS <...>) builds the guest supervisor ${APPS_DIR}/<name>.bin, a
# raw binary the root copies to Core 1's fixed address (SEED_SUP). It is
# not an app and not a file on the SD card.
# XIP: the supervisor has a part linked for flash (its .xip section): it
# goes to ${APPS_DIR}/<name>_xip.bin, built into the root's image at that
# address (seed-apps.py --sup-xip, unix.ld), and the rest to <name>.bin.
function (sup_bin name isa)
  cmake_parse_arguments (G "XIP" "" "SOURCES;DEPENDS;FLAGS;LIBS" ${ARGN})
  if (isa STREQUAL "ARM")
    set (cc "${ARM_GCC}")
    set (objcopy "${ARM_OBJCOPY}")
  else ()
    set (cc "${RV_GCC}")
    set (objcopy "${RV_OBJCOPY}")
  endif ()
  set (elf "${APPS_DIR}/${name}.elf")
  set (bin "${APPS_DIR}/${name}.bin")
  set (xbin "${APPS_DIR}/${name}_xip.bin")
  if (G_XIP)
    add_custom_command (
      OUTPUT "${bin}" "${xbin}"
      COMMAND "${cc}" ${G_FLAGS} ${G_SOURCES} -o "${elf}" ${G_LIBS}
      COMMAND "${objcopy}" -O binary -R .xip "${elf}" "${bin}"
      COMMAND "${objcopy}" -O binary -j .xip "${elf}" "${xbin}"
      DEPENDS ${G_SOURCES} ${G_DEPENDS}
      COMMENT "Building guest supervisor ${name}.bin and ${name}_xip.bin (${isa})"
      VERBATIM)
    set (SEED_SUP "--sup" "${name}=${bin}" "--sup-xip" "${name}=${xbin}" PARENT_SCOPE)
    set (SEED_BINS ${SEED_BINS} "${bin}" "${xbin}" PARENT_SCOPE)
  else ()
    add_custom_command (
      OUTPUT "${bin}"
      COMMAND "${cc}" ${G_FLAGS} ${G_SOURCES} -o "${elf}" ${G_LIBS}
      COMMAND "${objcopy}" -O binary "${elf}" "${bin}"
      DEPENDS ${G_SOURCES} ${G_DEPENDS}
      COMMENT "Building guest supervisor ${name}.bin (${isa})"
      VERBATIM)
    set (SEED_SUP "--sup" "${name}=${bin}" PARENT_SCOPE)
    set (SEED_BINS ${SEED_BINS} "${bin}" PARENT_SCOPE)
  endif ()
endfunction ()

# libunix, the C library of the .ELF apps (tests/rp2350-unix-lite/libunix),
# for both ISAs: crt0 (app_entry -> main (argc, argv)) and libunix-<isa>.a,
# built here into the build folder (its own Makefile does the same for the
# standalone apps). Flags as in libunix/Makefile and tests/rp2350-unix-mixt/
# elf-app.mk.
set (LIBUNIX "${LITE}/libunix")
set (ELF_COMMON -Os -ffreestanding -nostdlib -fno-pic -Wall -Wextra)
set (ARM_ELF_CPU ${ARM_CPU} -mlong-calls)
# RISC-V: PC-relative code, no linker relaxation (the loader does not
# relax), no gp-relative small data, no unwind tables.
set (RV_ELF_CPU ${RV_ARCH} -mcmodel=medany -mno-relax -msmall-data-limit=0
                -fno-asynchronous-unwind-tables -fno-unwind-tables)
foreach (_isa ARM RV)
  string (TOLOWER "${_isa}" _l)
  set (_out "${APPS_DIR}/libunix-${_l}")
  set (_objs "")
  foreach (_s crt0 sys stdio string)
    add_custom_command (
      OUTPUT "${_out}/${_s}.o"
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${_out}"
      COMMAND "${${_isa}_GCC}" ${${_isa}_ELF_CPU} ${ELF_COMMON} -std=gnu11
              -fno-tree-loop-distribute-patterns -c "${LIBUNIX}/${_s}.c" -o "${_out}/${_s}.o"
      DEPENDS "${LIBUNIX}/${_s}.c" "${LIBUNIX}/unix.h" "${LITE}/unix_abi.h"
      COMMENT "Building libunix ${_s}.o (${_isa})"
      VERBATIM)
    if (NOT _s STREQUAL "crt0")
      list (APPEND _objs "${_out}/${_s}.o")
    endif ()
  endforeach ()
  set (LIBUNIX_${_isa}_CRT0 "${_out}/crt0.o")
  set (LIBUNIX_${_isa}_LIB "${_out}/libunix-${_l}.a")
  add_custom_command (
    OUTPUT "${LIBUNIX_${_isa}_LIB}"
    COMMAND "${CMAKE_COMMAND}" -E rm -f "${LIBUNIX_${_isa}_LIB}"
    COMMAND "${${_isa}_AR}" rcs "${LIBUNIX_${_isa}_LIB}" ${_objs}
    DEPENDS ${_objs}
    COMMENT "Building libunix-${_l}.a"
    VERBATIM)
endforeach ()
# ARM: libgcc without its unwinder: the OS has the one unwinder (exported to
# C++ apps); the full libgcc would put a second copy into such an app.
# RISC-V: the same (libgcc-app-rv.a, tests/rp2350-unix-mixt/libs: its
# unwinder is in libgcc.a too); the built-in C apps here use -lgcc.
set (LIBUNIX_ARM_GCC "${APPS_DIR}/libunix-arm/libgcc-app-arm.a")
execute_process (
  COMMAND "${ARM_GCC}" ${ARM_CPU} -print-libgcc-file-name
  OUTPUT_VARIABLE _libgcc OUTPUT_STRIP_TRAILING_WHITESPACE)
add_custom_command (
  OUTPUT "${LIBUNIX_ARM_GCC}"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${APPS_DIR}/libunix-arm"
  COMMAND "${CMAKE_COMMAND}" -E copy "${_libgcc}" "${LIBUNIX_ARM_GCC}"
  COMMAND chmod u+w "${LIBUNIX_ARM_GCC}"
  COMMAND "${ARM_AR}" d "${LIBUNIX_ARM_GCC}" unwind-arm.o libunwind.o pr-support.o unwind-c.o
  DEPENDS "${_libgcc}"
  COMMENT "Building libgcc-app-arm.a (libgcc without the ARM unwinder)"
  VERBATIM)
set (LIBUNIX_ARM_LIBS "${LIBUNIX_ARM_CRT0}" "${LIBUNIX_ARM_LIB}" "${LIBUNIX_ARM_GCC}")
set (LIBUNIX_ARM_DEPS ${LIBUNIX_ARM_LIBS})
# RISC-V libgcc without its DWARF unwinder, for C++ apps (the OS or
# rv_sup has the one unwinder; its unwind-dw2-fde.o cannot live in an app).
execute_process (
  COMMAND "${RV_GCC}" ${RV_ARCH} -print-libgcc-file-name
  OUTPUT_VARIABLE _rv_libgcc OUTPUT_STRIP_TRAILING_WHITESPACE)
set (LIBUNIX_RV_GCC "${APPS_DIR}/libunix-rv/libgcc-app-rv.a")
add_custom_command (
  OUTPUT "${LIBUNIX_RV_GCC}"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${APPS_DIR}/libunix-rv"
  COMMAND "${CMAKE_COMMAND}" -E copy "${_rv_libgcc}" "${LIBUNIX_RV_GCC}"
  COMMAND chmod u+w "${LIBUNIX_RV_GCC}"
  COMMAND "${RV_AR}" d "${LIBUNIX_RV_GCC}" unwind-dw2.o unwind-dw2-fde.o unwind-sjlj.o unwind-c.o
  DEPENDS "${_rv_libgcc}"
  COMMENT "Building libgcc-app-rv.a (libgcc without the RISC-V unwinder)"
  VERBATIM)
set (LIBUNIX_RV_LIBS "${LIBUNIX_RV_CRT0}" "${LIBUNIX_RV_LIB}" -lgcc)
set (LIBUNIX_RV_DEPS "${LIBUNIX_RV_CRT0}" "${LIBUNIX_RV_LIB}")
set (LIBUNIX_ARM_CXX_LIBS ${LIBUNIX_ARM_LIBS})
set (LIBUNIX_RV_CXX_LIBS "${LIBUNIX_RV_CRT0}" "${LIBUNIX_RV_LIB}" "${LIBUNIX_RV_GCC}")
set (ARM_STRIP -R .ARM.attributes)
set (RV_STRIP -R .riscv.attributes)

# app_elf (<name> ARM|RV FAT <NAME.ELF> [LANG C|CXX] SOURCES <src...>
#          DEPENDS <hdr...> [INCLUDES <dir...>])
# builds ${APPS_DIR}/<name>.ELF: an app with main (argc, argv), linked with
# crt0, libunix and libgcc into one relocatable object (-r; app_elf.ld
# merges its sections), then stripped of what the loader does not use.
# The OS loader places and links it at exec.
function (app_elf name isa)
  cmake_parse_arguments (G "" "FAT;LANG" "SOURCES;DEPENDS;INCLUDES" ${ARGN})
  if (NOT G_LANG)
    set (G_LANG C)
  endif ()
  if (G_LANG STREQUAL "CXX")
    set (_cc "${${isa}_CXX}")
    set (_std -std=gnu++20 -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit)
    set (_libs ${LIBUNIX_${isa}_CXX_LIBS})
  else ()
    set (_cc "${${isa}_GCC}")
    set (_std -std=gnu11)
    set (_libs ${LIBUNIX_${isa}_LIBS})
  endif ()
  set (_inc "")
  foreach (_i ${G_INCLUDES})
    list (APPEND _inc "-I${_i}")
  endforeach ()
  set (full "${APPS_DIR}/${name}.elf.full")
  set (out "${APPS_DIR}/${name}.ELF")
  add_custom_command (
    OUTPUT "${out}"
    COMMAND "${_cc}" ${${isa}_ELF_CPU} ${ELF_COMMON} ${_std}
            -I${LIBUNIX} -I${LITE} ${_inc} -r -Wl,--force-group-allocation
            -T${LITE}/apps/app_elf.ld ${G_SOURCES} ${_libs} -o "${full}"
    COMMAND "${${isa}_OBJCOPY}" --strip-unneeded -R .comment ${${isa}_STRIP}
            "${full}" "${out}"
    DEPENDS ${G_SOURCES} ${G_DEPENDS} ${LIBUNIX_${isa}_DEPS}
            ${LIBUNIX_${isa}_GCC} "${LITE}/apps/app_elf.ld"
    COMMENT "Building app ${G_FAT} (${isa}, .ELF)"
    VERBATIM)
  set (SEED_APPS ${SEED_APPS} "${G_FAT}=${out}" PARENT_SCOPE)
  set (SEED_BINS ${SEED_BINS} "${out}" PARENT_SCOPE)
endfunction ()

# The built-in apps, all .ELF: <FAT name>:<build name>:<ISA>:<kind>, in the
# order they are installed (the file is <FAT name>.elf: name-arm, name-riscv).
# kind: lite = tests/rp2350-unix-lite/apps{,_rv}, mat = tests/rp2350-unix-mixt/solver.
set (BUILTIN_APPS
  hello-arm:hello:ARM:lite vmem-arm:vmem:ARM:lite smp-arm:smpapp:ARM:lite
  prod-arm:prod:ARM:lite cons-arm:cons:ARM:lite quiet-arm:quiet:ARM:lite case-arm:case:ARM:lite
  hello-riscv:hello_rv:RV:lite prod-riscv:prod_rv:RV:lite cons-riscv:cons_rv:RV:lite
  case-riscv:case_rv:RV:lite vmem-riscv:vmem_rv:RV:lite smp-riscv:smpapp_rv:RV:lite
  quiet-riscv:quiet_rv:RV:lite
  mat-arm:mat_arm:ARM:mat mat-riscv:mat_rv:RV:mat
  smp_mat_cpp_arm:smp_mat_cpp_arm:ARM:matcpp
  smp_mat_cpp_rv:smp_mat_cpp_rv:RV:matcpp
  shm_cpp_prod-arm:shm_cpp_prod_arm:ARM:shmcpp
  shm_cpp_cons-riscv:shm_cpp_cons_riscv:RV:shmcpp)

# APPS: which of them go into the image and onto the SD card. "all" (the
# default), "none", or names like "hello-arm mat-riscv.elf" (spaces or
# commas; case and the .elf extension do not matter).
set (_all "")
foreach (_e ${BUILTIN_APPS})
  string (REPLACE ":" ";" _e "${_e}")
  list (GET _e 0 _f)
  list (APPEND _all "${_f}")
endforeach ()
string (TOLOWER "${APPS}" _want)
string (REGEX REPLACE "[ ,]+" ";" _want "${_want}")
string (REGEX REPLACE "\\.elf(;|$)" "\\1" _want "${_want}")
list (REMOVE_ITEM _want "")
if (_want STREQUAL "all")
  set (_want ${_all})
elseif (_want STREQUAL "none")
  set (_want "")
endif ()
foreach (_w ${_want})
  if (NOT _w IN_LIST _all)
    string (REPLACE ";" " " _list "${_all}")
    message (FATAL_ERROR "APPS: unknown app '${_w}'. Known: all none ${_list}")
  endif ()
endforeach ()

set (SEED_SUP "")
set (SEED_APPS "")
set (SEED_BINS "")

if (CMAKE_SYSTEM_PROCESSOR STREQUAL "riscv")
  sup_bin (arm_sup ARM
             SOURCES "${MIXT}/arm_sup/arm_entry.S" "${MIXT}/arm_sup/arm_sup.c"
                     "${MIXT}/arm_sup/arm_rt.c" "${MIXT}/arm_sup/arm_exports.c"
             DEPENDS "${MIXT}/shared/guest_bridge.h" "${MIXT}/shared/arm_sup_exports.h" "${OS_CONFIG_H}"
                     "${LITE}/unix_abi.h" "${MIXT}/arm_sup/arm_sup.ld"
             FLAGS ${ARM_SUP_CFLAGS} -T${MIXT}/arm_sup/arm_sup.ld -Wl,--no-warn-rwx-segments
             LIBS -lsupc++ -lc_nano -lgcc)
  set (SEED_HEADER "${CMAKE_CURRENT_BINARY_DIR}/gen/seed_apps_rv.h")
else ()
  # The C++ runtime of RISC-V guests: libsupc++, newlib nano and libgcc's
  # DWARF unwinder. Its frame lookup (unwind-dw2-fde.o) is taken apart with
  # malloc/free renamed (rv_rt.c: it gets no memory, so it never sorts a
  # table into a task's heap); register/deregister are wrapped (the list
  # of each task).
  execute_process (
    COMMAND "${RV_GCC}" ${RV_ARCH} -print-libgcc-file-name
    OUTPUT_VARIABLE _rv_libgcc OUTPUT_STRIP_TRAILING_WHITESPACE)
  set (_rv_fde "${APPS_DIR}/rv_sup_fde/unwind-dw2-fde.o")
  add_custom_command (
    OUTPUT "${_rv_fde}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${APPS_DIR}/rv_sup_fde"
    COMMAND "${CMAKE_COMMAND}" -E chdir "${APPS_DIR}/rv_sup_fde" "${RV_AR}" x "${_rv_libgcc}" unwind-dw2-fde.o
    COMMAND "${RV_OBJCOPY}" --redefine-sym malloc=rt_fde_malloc --redefine-sym free=rt_fde_free "${_rv_fde}"
    DEPENDS "${_rv_libgcc}"
    COMMENT "Extracting libgcc's unwind-dw2-fde.o for rv_sup"
    VERBATIM)
  sup_bin (rv_sup RV XIP
             SOURCES "${LITE}/rv_sup/rv_entry.S" "${LITE}/rv_sup/rv_sup.c"
                     "${LITE}/rv_sup/rv_rt.c" "${LITE}/rv_sup/rv_exports.c"
             DEPENDS "${LITE}/rv_sup/rv_bridge.h" "${LITE}/unix_abi.h" "${OS_CONFIG_H}"
                     "${LITE}/rv_sup/rv_sup.ld" "${MIXT}/shared/rv_sup_exports.h" "${_rv_fde}"
             FLAGS ${RV_SUP_CFLAGS} -ffunction-sections -fdata-sections -Wl,--gc-sections
                   -T${LITE}/rv_sup/rv_sup.ld -Wl,--no-warn-rwx-segments
                   -Wl,--wrap=__register_frame_info -Wl,--wrap=__deregister_frame_info
                   -Wl,--wrap=_Unwind_Find_FDE -Wl,--wrap=_Unwind_DeleteException
                   -Wl,--undefined=rv_sup_export_tab
             LIBS "${_rv_fde}" -lsupc++ -lc_nano -lgcc)
  set (SEED_HEADER "${CMAKE_CURRENT_BINARY_DIR}/gen/seed_apps.h")
endif ()

foreach (_e ${BUILTIN_APPS})
  string (REPLACE ":" ";" _e "${_e}")
  list (GET _e 0 _f)
  list (GET _e 1 _n)
  list (GET _e 2 _isa)
  list (GET _e 3 _kind)
  if (NOT _f IN_LIST _want)
    continue ()
  endif ()
  set (_lang_arg "")
  if (_kind STREQUAL "mat")
    set (_src "${MIXT}/solver/${_n}.c")
    set (_dep "${MIXT}/solver/mat_common.h" "${LITE}/unix_abi.h")
  elseif (_kind STREQUAL "matcpp")
    set (_src "${MIXT}/solver/smp_mat_cpp.cpp")
    set (_dep "${MIXT}/solver/mat_common.h" "${LITE}/unix_abi.h")
    set (_lang_arg LANG CXX)
  elseif (_kind STREQUAL "shmcpp")
    if (_isa STREQUAL "ARM")
      set (_src "${MIXT}/shm_cpp/prod.cpp")
    else ()
      set (_src "${MIXT}/shm_cpp/cons.cpp")
    endif ()
    set (_dep "${MIXT}/shm_cpp/shm_cpp.h" "${LITE}/unix_abi.h")
    set (_lang_arg LANG CXX)
  elseif (_isa STREQUAL "ARM")
    set (_src "${LITE}/apps/${_n}.c")
    set (_dep "${LITE}/unix_abi.h" "${LITE}/apps/ipc_ring.h")
  else ()
    set (_src "${LITE}/apps_rv/${_n}.c")
    set (_dep "${LITE}/unix_abi.h" "${LITE}/apps/ipc_ring.h")
  endif ()
  # main (argc, argv) with libunix; native on the root of its ISA, a guest
  # on Core 1 of the other root.
  app_elf (${_n} ${_isa} FAT "${_f}.elf" ${_lang_arg} SOURCES "${_src}"
           DEPENDS ${_dep} "${LIBUNIX}/unix.h")
endforeach ()

# EXTRA_APPS: your own prebuilt apps and libraries (absolute paths,
# separated by ';'), installed under their file name (e.g. myapp-arm.elf,
# mylib-arm.lib).
set (_extra ${EXTRA_APPS})
list (REMOVE_ITEM _extra "")
foreach (_x ${_extra})
  if (NOT IS_ABSOLUTE "${_x}" OR NOT EXISTS "${_x}")
    message (FATAL_ERROR "EXTRA_APPS: '${_x}' is not an existing absolute path.")
  endif ()
  get_filename_component (_f "${_x}" NAME)
  list (APPEND SEED_APPS "${_f}=${_x}")
  list (APPEND SEED_BINS "${_x}")
endforeach ()

# The largest seeded app file. Apps are streamed from FAT into the flash
# app store (their code is no longer staged in the PSRAM app area), so an
# app is limited by the flash app store and by the kernel image fitting
# below it (the linker script checks __os_app_store_base), not by RAM.
math (EXPR _app_max "${CFG_APP_STORE_MB} * 1024 * 1024")
add_custom_command (
  OUTPUT "${SEED_HEADER}"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/gen"
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/cmake/seed-apps.py"
          "${SEED_HEADER}" --max "${_app_max}" ${SEED_SUP} ${SEED_APPS}
  DEPENDS ${SEED_BINS} "${PROJECT_SOURCE_DIR}/cmake/seed-apps.py"
  COMMENT "Generating ${SEED_HEADER}"
  VERBATIM)
