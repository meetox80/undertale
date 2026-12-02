cmake_minimum_required(VERSION 3.16)
project(undertale_builder C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(ENGINES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../build" CACHE PATH "build folder holding the console engines to embed")
set(SHARED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../shared")

add_executable(undertale_embed tools/embed.c)

set(GEN ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${GEN})
set(ENGINE_BLOBS)
foreach(pair "psp/EBOOT.PBP:embedded_psp_eboot" "vita/eboot.bin:embedded_vita_eboot" "vita/param.sfo:embedded_vita_sfo"
             "3ds/undertale.3dsx:embedded_3ds_engine" "3ds/undertale-forwarder.elf:embedded_3ds_forwarder" "wii/undertale.dol:embedded_wii_dol"
             "wiiu/undertale.rpx:embedded_wiiu_rpx" "ps3/EBOOT.BIN:embedded_ps3_eboot" "ps2/UNDERTALE.ELF:embedded_ps2_elf" "xenon/xenon.elf:embedded_xenon_elf" "nds/undertale.nds:embedded_nds_engine")
  string(REPLACE ":" ";" parts ${pair})
  list(GET parts 0 engine_file)
  list(GET parts 1 engine_sym)
  if(EXISTS ${ENGINES_DIR}/${engine_file})
    add_custom_command(OUTPUT ${GEN}/${engine_sym}.c
      COMMAND undertale_embed ${ENGINES_DIR}/${engine_file} ${GEN}/${engine_sym}.c ${engine_sym}
      DEPENDS undertale_embed ${ENGINES_DIR}/${engine_file})
  else()
    file(WRITE ${GEN}/${engine_sym}.c "#include <stddef.h>\nconst unsigned char ${engine_sym}[1] = {0};\nconst size_t ${engine_sym}_size = 0;\n")
  endif()
  list(APPEND ENGINE_BLOBS ${GEN}/${engine_sym}.c)
endforeach()

add_custom_command(OUTPUT ${GEN}/embedded_banner_template.c
  COMMAND undertale_embed ${CMAKE_CURRENT_SOURCE_DIR}/assets/banner.bin ${GEN}/embedded_banner_template.c embedded_banner_template
  DEPENDS undertale_embed ${CMAKE_CURRENT_SOURCE_DIR}/assets/banner.bin)
set(ASSET_BLOBS ${GEN}/embedded_banner_template.c)
foreach(pair "undertale.usage:embedded_usage_undertale" "deltarune-chapter1.usage:embedded_usage_deltarune_chapter1")
  string(REPLACE ":" ";" parts ${pair})
  list(GET parts 0 usage_file)
  list(GET parts 1 usage_sym)
  add_custom_command(OUTPUT ${GEN}/${usage_sym}.c
    COMMAND undertale_embed ${CMAKE_CURRENT_SOURCE_DIR}/assets/usage/${usage_file} ${GEN}/${usage_sym}.c ${usage_sym}
    DEPENDS undertale_embed ${CMAKE_CURRENT_SOURCE_DIR}/assets/usage/${usage_file})
  list(APPEND ASSET_BLOBS ${GEN}/${usage_sym}.c)
endforeach()

file(GLOB BUILDER_SRC CONFIGURE_DEPENDS src/*.c)
list(APPEND BUILDER_SRC ${SHARED_DIR}/buf.c ${SHARED_DIR}/bz.c ${SHARED_DIR}/qoi.c)
set_source_files_properties(src/stb_image_impl.c src/stb_vorbis_impl.c third_party/miniz.c PROPERTIES COMPILE_OPTIONS -w)

add_executable(undertale-builder ${BUILDER_SRC} third_party/miniz.c ${ENGINE_BLOBS} ${ASSET_BLOBS})
target_include_directories(undertale-builder PRIVATE src third_party ${SHARED_DIR})
target_compile_definitions(undertale-builder PRIVATE _DEFAULT_SOURCE _FILE_OFFSET_BITS=64 MINIZ_NO_STDIO)
target_compile_options(undertale-builder PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
if(WIN32)
  target_link_libraries(undertale-builder PRIVATE ole32 shell32 user32 gdi32 advapi32 uuid comctl32)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(undertale-builder PRIVATE Threads::Threads m)
endif()

set(LIB_SRC ${BUILDER_SRC})
list(FILTER LIB_SRC EXCLUDE REGEX "/main\\.c$")
add_executable(undertale-builder-tests tests/test.c ${LIB_SRC} third_party/miniz.c ${ENGINE_BLOBS} ${ASSET_BLOBS})
target_include_directories(undertale-builder-tests PRIVATE src third_party ${SHARED_DIR})
target_compile_definitions(undertale-builder-tests PRIVATE _DEFAULT_SOURCE _FILE_OFFSET_BITS=64 MINIZ_NO_STDIO)
if(WIN32)
  target_link_libraries(undertale-builder-tests PRIVATE ole32 shell32 user32 gdi32 advapi32 uuid comctl32)
else()
  target_link_libraries(undertale-builder-tests PRIVATE Threads::Threads m)
endif()
enable_testing()
add_test(NAME builder COMMAND undertale-builder-tests)
