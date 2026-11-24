cmake_minimum_required(VERSION 3.10)
set(CMAKE_TOOLCHAIN_FILE "$ENV{PSPDEV}/psp/share/pspdev.cmake" CACHE PATH "toolchain file")
project(kdeconnect-psp C ASM)

# Standalone ELF-backed EBOOT.PBP by default; BUILD_PSPLINK=ON builds an
# unencrypted PRX that loads from host0:/ (runtime files also live on host0:/).
option(BUILD_PSPLINK "Build as a PSPLink PRX (host0:/ paths)" OFF)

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
if(BUILD_PSPLINK)
  target_compile_definitions(kdc-kcall-lib PRIVATE KIRK_PSPLINK_HOST0=1)
else()
  target_compile_definitions(kdc-kcall-lib PRIVATE KIRK_STANDALONE=1)
endif()

# --- the application --------------------------------------------------------
add_executable(kdeconnect-psp
  src/main.c
  src/ui.c
  src/kdc_log.c
  src/kdc_store.c
  src/kdc_storage.c
  src/kdc_net.c
  src/kdc_tls.c
  src/kdc_link.c
  src/kdc_share.c
)

target_compile_options(kdeconnect-psp PRIVATE -O2 -G0 -Wall -fno-pic)

# Third-party libs first (mbedtls, cjson, intrafont from psp-packages), then the SDK libs
# in the same order as the SDK's own build.mak. psputility, psprtc,
# pspnet_inet, pspnet_resolver, pspsdk and pspuser are already part of the
# toolchain's implicit link line: naming them here splits their import stubs
# around the implicit copies and breaks psp-fixup-imports (stubs out of order,
# libraries "not yet linked" at run time).
target_link_libraries(kdeconnect-psp
  kdc-kcall-lib
  mbedtls mbedx509 mbedcrypto
  cjson
  intrafont
  pspgu pspge pspdisplay pspctrl
  pspnet pspnet_apctl
  m
)

if(BUILD_PSPLINK)
  target_compile_definitions(kdeconnect-psp PRIVATE KDC_PSPLINK=1)
  create_pbp_file(TARGET kdeconnect-psp TITLE "KDE Connect" BUILD_PRX)
else()
  create_pbp_file(TARGET kdeconnect-psp TITLE "KDE Connect")
endif()
