cmake_minimum_required(VERSION 3.10)
set(CMAKE_TOOLCHAIN_FILE "$ENV{PSPDEV}/psp/share/pspdev.cmake" CACHE PATH "toolchain file")
project(kdeconnect-psp C ASM)

# One compile, two outputs. Every source file is compiled once into the
# kdc-app object library; only the final link differs:
#   kdeconnect-psp      ELF-backed EBOOT.PBP   -> build/standalone/EBOOT.PBP
#   kdeconnect-psp-prx  unencrypted PRX        -> build/psplink/kdeconnect-psp.prx
# All runtime files use paths relative to the launch folder (the SDK start-up
# code sets the working directory there), so the same objects work next to the
# EBOOT on the memory stick and next to the PRX on host0:/ under PSPLink.

# --- kirk-rng (vendored in vendor/kirk-rng): kernel helper that exposes the
#     KIRK hardware generator ------------------------------------------------
set(KIRK_DIR ${CMAKE_CURRENT_SOURCE_DIR}/vendor/kirk-rng)
add_subdirectory(${KIRK_DIR}/kernel kernel)

add_custom_command(
  OUTPUT kcall.S
  COMMAND psp-build-exports -s ${KIRK_DIR}/kernel/exports.exp > kcall.S
  DEPENDS kcall_prx
  WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
  COMMENT "Generating kcall imports"
)

add_custom_command(
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/embedded.c
  COMMAND xxd -i ${CMAKE_CURRENT_BINARY_DIR}/kernel/kcall.prx > ${CMAKE_CURRENT_BINARY_DIR}/embedded.c
  COMMAND sed -i 's/unsigned char [^[]*/unsigned char embedded_kcall/' ${CMAKE_CURRENT_BINARY_DIR}/embedded.c
  COMMAND sed -i 's/unsigned int [^ ]*_len/unsigned int embedded_kcall_len/' ${CMAKE_CURRENT_BINARY_DIR}/embedded.c
  DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/kernel/kcall.prx
  DEPENDS kcall_prx
  COMMENT "Embedding kcall.prx into C file"
)

add_custom_target(kcall_files DEPENDS kcall.S)

add_library(kdc-kcall-lib STATIC
  ${KIRK_DIR}/kcall-loader.c
  ${CMAKE_CURRENT_BINARY_DIR}/embedded.c
  ${CMAKE_CURRENT_BINARY_DIR}/kcall.S
)
add_dependencies(kdc-kcall-lib kcall_prx kcall_files)
target_compile_options(kdc-kcall-lib PRIVATE -Os -G0 -Wall -fno-pic)
target_include_directories(kdc-kcall-lib PUBLIC ${KIRK_DIR} ${KIRK_DIR}/app)

# --- the application --------------------------------------------------------
# Compiled once; both executables below reuse these object files.
add_library(kdc-app OBJECT
  src/main.c
  src/ui.c
  src/kdc_log.c
  src/kdc_mem.c
  src/kdc_store.c
  src/kdc_storage.c
  src/kdc_net.c
  src/kdc_tls.c
  src/kdc_link.c
  src/kdc_share.c src/kdc_xfer.c src/menu.c src/kdc_recover.c src/kdc_wr.c
)
target_compile_options(kdc-app PRIVATE -O2 -G0 -Wall -fno-pic)
target_include_directories(kdc-app PRIVATE ${KIRK_DIR} ${KIRK_DIR}/app)

# Third-party libs first (mbedtls, cjson, intrafont from psp-packages), then the SDK libs
# in the same order as the SDK's own build.mak. psputility, psprtc,
# pspnet_inet, pspnet_resolver, pspsdk and pspuser are already part of the
# toolchain's implicit link line: naming them here splits their import stubs
# around the implicit copies and breaks psp-fixup-imports (stubs out of order,
# libraries "not yet linked" at run time).
set(KDC_LIBS
  kdc-kcall-lib
  mbedtls mbedx509 mbedcrypto
  cjson
  intrafont
  pspgu pspge pspdisplay pspctrl
  pspnet pspnet_apctl
  m
)

# kdc_mem.c counts failed allocations through these wrappers.
set(KDC_LINK_OPTS -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free)

# Standalone: ELF packed into EBOOT.PBP.
add_executable(kdeconnect-psp $<TARGET_OBJECTS:kdc-app>)
set_target_properties(kdeconnect-psp PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/standalone)
target_link_libraries(kdeconnect-psp ${KDC_LIBS})
target_link_options(kdeconnect-psp PRIVATE ${KDC_LINK_OPTS})
create_pbp_file(TARGET kdeconnect-psp TITLE "KDE Connect")

# PSPLink: same objects, PRX link. (The SDK macro also packs the PRX into an
# EBOOT.PBP next to it; that file is unused and is kept out of the way.)
add_executable(kdeconnect-psp-prx $<TARGET_OBJECTS:kdc-app>)
set_target_properties(kdeconnect-psp-prx PROPERTIES
  OUTPUT_NAME kdeconnect-psp
  RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/psplink)
target_link_libraries(kdeconnect-psp-prx ${KDC_LIBS})
target_link_options(kdeconnect-psp-prx PRIVATE ${KDC_LINK_OPTS})
create_pbp_file(TARGET kdeconnect-psp-prx TITLE "KDE Connect" BUILD_PRX
                OUTPUT_DIR ${CMAKE_BINARY_DIR}/psplink/unused)
