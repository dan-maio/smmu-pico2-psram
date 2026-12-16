# The apps the OS carries in flash and installs on the SD card at boot
# (HELLO.BIN, MAT-ARM.BIN, ...), plus the guest supervisor for the other ISA
# (rv_sup on the ARM root, arm_sup on the RISC-V root), and the header
# seed_apps.h / seed_apps_rv.h that holds them.
#
# They are freestanding position-independent binaries, no kernel, no libc,
# and half of them are for the other ISA than the root, so they are built
# with custom commands calling both compilers: the xPacks of package.json,
# in xpacks/.bin (`xpm install`).

set (XPACKS_BIN "${PROJECT_SOURCE_DIR}/xpacks/.bin")
foreach (_tool ARM_GCC:arm-none-eabi-gcc ARM_OBJCOPY:arm-none-eabi-objcopy
               RV_GCC:riscv-none-elf-gcc RV_OBJCOPY:riscv-none-elf-objcopy)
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

# guest_bin (<name> ARM|RV SOURCES <src...> DEPENDS <hdr...> FLAGS <...> LIBS <...>)
# builds ${APPS_DIR}/<name>.bin and appends it to SEED_ARGS / SEED_BINS.
function (guest_bin name isa)
  cmake_parse_arguments (G "" "" "SOURCES;DEPENDS;FLAGS;LIBS" ${ARGN})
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
  set (SEED_ARGS ${SEED_ARGS} "${name}=${bin}" PARENT_SCOPE)
  set (SEED_BINS ${SEED_BINS} "${bin}" PARENT_SCOPE)
endfunction ()

set (SEED_ARGS "")
set (SEED_BINS "")

macro (arm_apps)
  foreach (a hello vmem smpapp prod cons quiet case)
    guest_bin (${a} ARM SOURCES "${LITE}/apps/${a}.c"
               DEPENDS "${LITE}/unix_abi.h" "${LITE}/apps/ipc_ring.h" "${LITE}/apps/app.ld"
               FLAGS ${ARM_APP_CFLAGS} ${ARM_APP_LDFLAGS})
  endforeach ()
endmacro ()

macro (rv_apps)
  foreach (a hello_rv cons_rv prod_rv case_rv vmem_rv smpapp_rv quiet_rv)
    guest_bin (${a} RV SOURCES "${LITE}/apps_rv/${a}.c"
               DEPENDS "${LITE}/unix_abi.h" "${LITE}/rv_sup/rv_bridge.h"
                       "${LITE}/apps/ipc_ring.h" "${LITE}/apps_rv/app_rv.ld"
               FLAGS ${RV_APP_CFLAGS} ${RV_APP_LDFLAGS})
  endforeach ()
endmacro ()

macro (solver_apps)
  guest_bin (mat_arm ARM SOURCES "${MIXT}/solver/mat_arm.c"
             DEPENDS "${MIXT}/solver/mat_common.h" "${LITE}/unix_abi.h" "${LITE}/apps/app.ld"
             FLAGS ${ARM_APP_CFLAGS} ${ARM_APP_LDFLAGS})
  # Hazard3 has no FPU: libgcc's soft-float routines are linked in.
  guest_bin (mat_rv RV SOURCES "${MIXT}/solver/mat_rv.c"
             DEPENDS "${MIXT}/solver/mat_common.h" "${LITE}/unix_abi.h"
                     "${LITE}/rv_sup/rv_bridge.h" "${LITE}/apps_rv/app_rv.ld"
             FLAGS ${RV_APP_CFLAGS} ${RV_APP_LDFLAGS} LIBS -lgcc)
endmacro ()

# The same apps, in the same order, as the old Makefiles' seed lists.
if (CMAKE_SYSTEM_PROCESSOR STREQUAL "riscv")
  guest_bin (arm_sup ARM
             SOURCES "${MIXT}/arm_sup/arm_entry.S" "${MIXT}/arm_sup/arm_sup.c"
             DEPENDS "${MIXT}/shared/guest_bridge.h" "${LITE}/unix_abi.h"
                     "${MIXT}/arm_sup/arm_sup.ld"
             FLAGS ${ARM_SUP_CFLAGS} -T${MIXT}/arm_sup/arm_sup.ld -Wl,--no-warn-rwx-segments
             LIBS -lgcc)
  arm_apps ()
  rv_apps ()
  set (SEED_HEADER "${CMAKE_CURRENT_BINARY_DIR}/gen/seed_apps_rv.h")
else ()
  arm_apps ()
  guest_bin (rv_sup RV
             SOURCES "${LITE}/rv_sup/rv_entry.S" "${LITE}/rv_sup/rv_sup.c"
             DEPENDS "${LITE}/rv_sup/rv_bridge.h" "${LITE}/unix_abi.h"
                     "${LITE}/rv_sup/rv_sup.ld"
             FLAGS ${RV_SUP_CFLAGS} -T${LITE}/rv_sup/rv_sup.ld -Wl,--no-warn-rwx-segments
             LIBS -lgcc)
  rv_apps ()
  set (SEED_HEADER "${CMAKE_CURRENT_BINARY_DIR}/gen/seed_apps.h")
endif ()
solver_apps ()

add_custom_command (
  OUTPUT "${SEED_HEADER}"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/gen"
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/cmake/seed-apps.py"
          "${SEED_HEADER}" ${SEED_ARGS}
  DEPENDS ${SEED_BINS} "${PROJECT_SOURCE_DIR}/cmake/seed-apps.py"
  COMMENT "Generating ${SEED_HEADER}"
  VERBATIM)
