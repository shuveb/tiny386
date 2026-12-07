# USE_FAST = n/y/pd/jit: fast path in front of the interpreter (../../fast/),
# pd: with pre-decoding; jit: pd plus native code for hot blocks.  Same meaning as in the top-level Makefile.
if(NOT DEFINED USE_FAST)
    if(BOARD STREQUAL "olimexp4pc")
        set(USE_FAST "jit")
    else()
        set(USE_FAST "n")
    endif()
endif()
if(USE_FAST STREQUAL "n")
    set(CPU_SRC "../../i386.c")
elseif(USE_FAST STREQUAL "jit")
    # pre-decoding plus native code for hot blocks (SLJIT, ../../sljit/)
    set(CPU_SRC "../../fast/fast.c")
    set(JIT_SRC "../../sljit/sljitLir.c" "jit_mem.c")
    add_definitions(-DUSE_FAST -DFAST_PD -DFAST_JIT -DJIT_MON -DSLJIT_HAVE_CONFIG_PRE=1)
    # -DJIT_VERIFY=1: every run of native code is redone by the interpreter and compared (fast/fast_jit.h; slow)
    if(JIT_VERIFY)
        add_definitions(-DJIT_VERIFY)
    endif()
elseif(USE_FAST STREQUAL "pd")
    set(CPU_SRC "../../fast/fast.c")
    # global, as in the Makefile: fpu.c needs them too
    add_definitions(-DUSE_FAST -DFAST_PD)
    # -DFAST_VERIFY=1: every instruction of the fast path is redone by the interpreter and compared (fast/fast_verify.h; slow)
    if(FAST_VERIFY)
        add_definitions(-DFAST_VERIFY)
    endif()
else()
    set(CPU_SRC "../../fast/fast.c")
    add_definitions(-DUSE_FAST)
    if(FAST_VERIFY)
        add_definitions(-DFAST_VERIFY)
    endif()
endif()

# The disk manager's web UI: built from ../web (npm run build) into www/ and
# committed there, so that a firmware build needs no Node.
set(WEB_UI_FILES "")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/www/index.html.gz" AND
   EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/www/app.js.gz" AND
   EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/www/app.css.gz")
    set(WEB_UI_FILES EMBED_FILES "www/index.html.gz" "www/app.js.gz" "www/app.css.gz")
    add_definitions(-DWEB_UI_EMBEDDED)
endif()

idf_component_register(SRCS "esp_main.c"
"../../adlib.c"
"../../fmopl.c"
"../../fpu.c"
"${CPU_SRC}"
${JIT_SRC}
"../../i8042.c"
"../../i8254.c"
"../../i8259.c"
"../../ide.c"
"../../ini.c"
"../../pc.c"
"../../misc.c"
"../../pci.c"
"../../vga.c"
"../../vgafont.c"
"../../ne2000.c"
"../../i8257.c"
"../../sb16.c"
"../../pcspk.c"
"wifi.c"
"wifi_none.c"
"lcd_axs15231b.c"
"lcd_st7701.c"
"lcd_hdmi_lt8912b.c"
"hdmi_scale.c"
"drivepanel.c"
"lcd_elecrow7s3.c"
"sdmmc_crc_wrap.c"
"i2s.c"
"storage.c"
"usb_hid.c"
"usb_input.c"
"sysmon.c"
"audiodbg.c"
"perfdbg.c"
"diskmgr.c"
"overlay.c"
"imgfs.c"
"imgio.c"
"mkfat16.c"
"dmsys.c"
"dmconsole.c"
"settings.c"
"eth.c"
"hostclock.c"
"web.c"
${WEB_UI_FILES}
INCLUDE_DIRS "")

if(NOT DEFINED BOARD)
    set(BOARD "jc3248w535")
endif()

message(STATUS "Building for BOARD=${BOARD} USE_FAST=${USE_FAST}")

add_definitions(-include ${CMAKE_CURRENT_SOURCE_DIR}/board_${BOARD}.h)

# Linker wrap for SPI SD CMD59 workaround (elecrow7s3 only)
if(BOARD STREQUAL "elecrow7s3")
    target_link_options(${COMPONENT_LIB} INTERFACE
        -Wl,--wrap=sdmmc_init_spi_crc
        -Wl,--undefined=__wrap_sdmmc_init_spi_crc)
endif()

# -DPD_CHECK_STALE=1 (pd, jit): pre-decoded blocks taken for unchanged are compared with their code and reported
# -DPD_TRACE=1 (pd, jit): a ring of the blocks run last, printed on a 16-bit OUT to port 0 or "dm trace"
if(PD_TRACE)
    add_definitions(-DPD_TRACE)
endif()
if(PD_CHECK_STALE)
    add_definitions(-DPD_CHECK_STALE)
endif()
add_definitions(-DI386_ENABLE_FPU)
add_definitions(-DUSE_FMOPL)

set_source_files_properties("../../adlib.c" PROPERTIES COMPILE_FLAGS "-Wno-all")
set_source_files_properties("../../fmopl.c" PROPERTIES COMPILE_FLAGS "-Wno-all -fsingle-precision-constant")
set_source_files_properties("../../fpu.c" PROPERTIES COMPILE_FLAGS "-Wno-all")
set_source_files_properties("${CPU_SRC}" PROPERTIES COMPILE_FLAGS "-Wno-all -O3")
if(USE_FAST STREQUAL "jit")
    set_source_files_properties("../../sljit/sljitLir.c" PROPERTIES COMPILE_FLAGS "-Wno-all -O2")
endif()
set_source_files_properties("../../i8042.c" PROPERTIES COMPILE_FLAGS "-Wno-all")
set_source_files_properties("../../vga.c" PROPERTIES COMPILE_FLAGS "-Wno-all -O3")
set_source_files_properties("../../pc.c" PROPERTIES COMPILE_FLAGS "-Wno-all -O3")
# the disks: every sector the guest reads or writes goes through these two
set_source_files_properties("../../ide.c" PROPERTIES COMPILE_FLAGS "-O3")
set_source_files_properties("imgio.c" PROPERTIES COMPILE_FLAGS "-O3")
set_source_files_properties("lcd_hdmi_lt8912b.c" PROPERTIES COMPILE_FLAGS "-O3")
set_source_files_properties("hdmi_scale.c" PROPERTIES COMPILE_FLAGS "-O3")
set_source_files_properties("perfdbg.c" PROPERTIES COMPILE_FLAGS "-O2")
set_source_files_properties("../../ne2000.c" PROPERTIES COMPILE_FLAGS "-Wno-all")
set_source_files_properties("../../sb16.c" PROPERTIES COMPILE_FLAGS "-Wno-all")
set_source_files_properties("../../i8257.c" PROPERTIES COMPILE_FLAGS "-Wno-all")

if(NOT EXISTS "../../fmopl.inc")
    message(FATAL_ERROR "Please run `make prepare` first")
endif()
