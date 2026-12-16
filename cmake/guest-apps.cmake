# The apps the OS carries in flash and installs on the SD card at boot
# (HELLO.ELF, MAT-ARM.ELF, ...), plus the guest supervisor for the other ISA
# (rv_sup on the ARM root, arm_sup on the RISC-V root), and the header
# seed_apps.h / seed_apps_rv.h that holds them.
#
# They are freestanding position-independent binaries, no kernel, no libc,
# and half of them are for the other ISA than the root, so they are built
# with custom commands calling both compilers: the xPacks of package.json,
# in xpacks/.bin (`xpm install`).

set (XPACKS_BIN "${PROJECT_SOURCE_DIR}/xpacks/.bin")
foreach (_tool ARM_GCC:arm-none-eabi-gcc ARM_OBJCOPY:arm-none-eabi-objcopy
               ARM_AR:arm-none-eabi-ar
               RV_GCC:riscv-none-elf-gcc RV_OBJCOPY:riscv-none-elf-objcopy
               RV_AR:riscv-none-elf-ar)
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
set (ARM_SUP_CFLAGS ${ARM_CPU} -Os -ffreestanding -nostdlib -Wall -Wextra)
set (ARM_APP_CFLAGS ${ARM_SUP_CFLAGS} -fPIC -std=gnu11)
set (ARM_APP_LDFLAGS -T${LITE}/apps/app.ld -nostdlib -Wl,--build-id=none)

set (RV_ARCH -march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32)
set (RV_SUP_CFLAGS ${RV_ARCH} -Os -ffreestanding -nostdlib -Wall -Wextra)
set (RV_APP_CFLAGS ${RV_SUP_CFLAGS} -fPIC -std=gnu11)
set (RV_APP_LDFLAGS -T${LITE}/apps_rv/app_rv.ld -nostdlib -Wl,--build-id=none
                    -Wl,--no-warn-rwx-segments)

# guest_bin (<name> ARM|RV [FAT <NAME.BIN>] SOURCES <src...> DEPENDS <hdr...>
#            FLAGS <...> LIBS <...>) builds ${APPS_DIR}/<name>.bin. With FAT,
# it is an app installed on the SD card as NAME.BIN (SEED_APPS); without,
# it is the guest supervisor (SEED_SUP), not a file.
function (guest_bin name isa)
  cmake_parse_arguments (G "" "FAT" "SOURCES;DEPENDS;FLAGS;LIBS" ${ARGN})
  if (isa STREQUAL "ARM")
    set (cc "${ARM_GCC}")
    set (objcopy "${ARM_OBJCOPY}")
  else ()
    set (cc "${RV_GCC}")
    set (objcopy "${RV_OBJCOPY}")
  endif ()
  set (elf "${APPS_DIR}/${name}.elf")
  set (bin "${APPS_DIR}/${name}.bin")
  add_custom_command (
    OUTPUT "${bin}"
    COMMAND "${cc}" ${G_FLAGS} ${G_SOURCES} -o "${elf}" ${G_LIBS}
    COMMAND "${objcopy}" -O binary "${elf}" "${bin}"
    DEPENDS ${G_SOURCES} ${G_DEPENDS}
    COMMENT "Building guest app ${name}.bin (${isa})"
    VERBATIM)
  if (G_FAT)
    set (SEED_APPS ${SEED_APPS} "${G_FAT}=${bin}" PARENT_SCOPE)
  else ()
    set (SEED_SUP "--sup" "${name}=${bin}" PARENT_SCOPE)
  endif ()
  set (SEED_BINS ${SEED_BINS} "${bin}" PARENT_SCOPE)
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
# RISC-V: -lgcc as it is (its unwinder is in libgcc_eh.a).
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
set (LIBUNIX_RV_LIBS "${LIBUNIX_RV_CRT0}" "${LIBUNIX_RV_LIB}" -lgcc)
set (LIBUNIX_RV_DEPS "${LIBUNIX_RV_CRT0}" "${LIBUNIX_RV_LIB}")
set (ARM_STRIP -R .ARM.attributes)
set (RV_STRIP -R .riscv.attributes)

# app_elf (<name> ARM|RV FAT <NAME.ELF> SOURCES <src...> DEPENDS <hdr...>)
# builds ${APPS_DIR}/<name>.ELF: a C app with main (argc, argv), linked with
# crt0, libunix and libgcc into one relocatable object (-r; app_elf.ld
# merges its sections), then stripped of what the loader does not use.
# The OS loader places and links it at exec.
function (app_elf name isa)
  cmake_parse_arguments (G "" "FAT" "SOURCES;DEPENDS" ${ARGN})
  set (full "${APPS_DIR}/${name}.elf.full")
  set (out "${APPS_DIR}/${name}.ELF")
  add_custom_command (
    OUTPUT "${out}"
    COMMAND "${${isa}_GCC}" ${${isa}_ELF_CPU} ${ELF_COMMON} -std=gnu11
            -I${LIBUNIX} -I${LITE} -r -Wl,--force-group-allocation
            -T${LITE}/apps/app_elf.ld ${G_SOURCES} ${LIBUNIX_${isa}_LIBS} -o "${full}"
    COMMAND "${${isa}_OBJCOPY}" --strip-unneeded -R .comment ${${isa}_STRIP}
            "${full}" "${out}"
    DEPENDS ${G_SOURCES} ${G_DEPENDS} ${LIBUNIX_${isa}_DEPS} "${LITE}/apps/app_elf.ld"
    COMMENT "Building app ${G_FAT} (${isa}, .ELF)"
    VERBATIM)
  set (SEED_APPS ${SEED_APPS} "${G_FAT}=${out}" PARENT_SCOPE)
  set (SEED_BINS ${SEED_BINS} "${out}" PARENT_SCOPE)
endfunction ()

# The built-in apps: <FAT name>:<build name>:<ISA>:<kind>, in the order they
# are installed. kind: lite = tests/rp2350-unix-lite/apps{,_rv}, mat = solver.
set (BUILTIN_APPS
  HELLO:hello:ARM:lite VMEM:vmem:ARM:lite SMPAPP:smpapp:ARM:lite
  PROD:prod:ARM:lite CONS:cons:ARM:lite QUIET:quiet:ARM:lite CASE:case:ARM:lite
  H-RV:hello_rv:RV:lite PROD-RV:prod_rv:RV:lite CONS-RV:cons_rv:RV:lite
  CASE-RV:case_rv:RV:lite VMEM-RV:vmem_rv:RV:lite SMP-RV:smpapp_rv:RV:lite
  QUIET-RV:quiet_rv:RV:lite
  MAT-ARM:mat_arm:ARM:mat MAT-RV:mat_rv:RV:mat)

# APPS: which of them go into the image and onto the SD card. "all" (the
# default), "none", or names like "HELLO MAT-ARM mat-rv.bin" (spaces or
# commas; case and .BIN / .ELF do not matter).
set (_all "")
foreach (_e ${BUILTIN_APPS})
  string (REPLACE ":" ";" _e "${_e}")
  list (GET _e 0 _f)
  list (APPEND _all "${_f}")
endforeach ()
string (TOUPPER "${APPS}" _want)
string (REGEX REPLACE "[ ,]+" ";" _want "${_want}")
string (REGEX REPLACE "\\.(BIN|ELF)(;|$)" "\\2" _want "${_want}")
list (REMOVE_ITEM _want "")
if (_want STREQUAL "ALL")
  set (_want ${_all})
elseif (_want STREQUAL "NONE")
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
  guest_bin (arm_sup ARM
             SOURCES "${MIXT}/arm_sup/arm_entry.S" "${MIXT}/arm_sup/arm_sup.c"
             DEPENDS "${MIXT}/shared/guest_bridge.h" "${LITE}/unix_abi.h"
                     "${MIXT}/arm_sup/arm_sup.ld"
             FLAGS ${ARM_SUP_CFLAGS} -T${MIXT}/arm_sup/arm_sup.ld -Wl,--no-warn-rwx-segments
             LIBS -lgcc)
  set (SEED_HEADER "${CMAKE_CURRENT_BINARY_DIR}/gen/seed_apps_rv.h")
else ()
  guest_bin (rv_sup RV
             SOURCES "${LITE}/rv_sup/rv_entry.S" "${LITE}/rv_sup/rv_sup.c"
             DEPENDS "${LITE}/rv_sup/rv_bridge.h" "${LITE}/unix_abi.h"
                     "${LITE}/rv_sup/rv_sup.ld"
             FLAGS ${RV_SUP_CFLAGS} -T${LITE}/rv_sup/rv_sup.ld -Wl,--no-warn-rwx-segments
             LIBS -lgcc)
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
  if (_kind STREQUAL "mat")
    set (_src "${MIXT}/solver/${_n}.c")
    set (_dep "${MIXT}/solver/mat_common.h" "${LITE}/unix_abi.h")
  elseif (_isa STREQUAL "ARM")
    set (_src "${LITE}/apps/${_n}.c")
    set (_dep "${LITE}/unix_abi.h" "${LITE}/apps/ipc_ring.h")
  else ()
    set (_src "${LITE}/apps_rv/${_n}.c")
    set (_dep "${LITE}/unix_abi.h" "${LITE}/apps/ipc_ring.h")
  endif ()
  if (_isa STREQUAL "ARM" OR _kind STREQUAL "mat")
    # .ELF apps (main (argc, argv), libunix): every ARM app, and the RISC-V
    # solver (tests/rp2350-unix-mixt). Native on the root of their ISA,
    # guests on Core 1 of the other root.
    app_elf (${_n} ${_isa} FAT "${_f}.ELF" SOURCES "${_src}"
             DEPENDS ${_dep} "${LIBUNIX}/unix.h")
  else ()
    # The RISC-V apps of tests/rp2350-unix-lite: still flat .BIN files.
    guest_bin (${_n} RV FAT "${_f}.BIN" SOURCES "${_src}"
               DEPENDS ${_dep} "${LITE}/rv_sup/rv_bridge.h" "${LITE}/apps_rv/app_rv.ld"
               FLAGS ${RV_APP_CFLAGS} ${RV_APP_LDFLAGS} LIBS -lgcc)
  endif ()
endforeach ()

# EXTRA_APPS: your own prebuilt apps (absolute paths, separated by ';'),
# installed under their file name in upper case (8.3, e.g. MYAPP.BIN).
set (_extra ${EXTRA_APPS})
list (REMOVE_ITEM _extra "")
foreach (_x ${_extra})
  if (NOT IS_ABSOLUTE "${_x}" OR NOT EXISTS "${_x}")
    message (FATAL_ERROR "EXTRA_APPS: '${_x}' is not an existing absolute path.")
  endif ()
  get_filename_component (_f "${_x}" NAME)
  string (TOUPPER "${_f}" _f)
  list (APPEND SEED_APPS "${_f}=${_x}")
  list (APPEND SEED_BINS "${_x}")
endforeach ()

# The largest app file: exec reads it into the slot's image area and main
# stack (APP_IMAGE_KB + 16 KB), main.cpp.
math (EXPR _app_max "${APP_IMAGE_KB} * 1024 + 16384 - 1")
add_custom_command (
  OUTPUT "${SEED_HEADER}"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/gen"
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/cmake/seed-apps.py"
          "${SEED_HEADER}" --max "${_app_max}" ${SEED_SUP} ${SEED_APPS}
  DEPENDS ${SEED_BINS} "${PROJECT_SOURCE_DIR}/cmake/seed-apps.py"
  COMMENT "Generating ${SEED_HEADER}"
  VERBATIM)
