cmake_minimum_required(VERSION 3.16)

# This project is built inside the vitasdk Docker image (see scripts/build.sh).
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake"
        CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "VITASDK is not set. Build with ./scripts/build.sh")
  endif()
endif()

project(ecds C CXX)
include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

set(VITA_APP_NAME  "Extreme Car Driving")
set(VITA_TITLEID   "ECDS00001")
set(VITA_VERSION   "01.01")

# --- tunables --------------------------------------------------------------
set(ECD_LOG_HOST "255.255.255.255" CACHE STRING "PC IP that receives debug logs")
set(ECD_LOG_PORT "18194"         CACHE STRING "UDP port for debug logs")
option(ECD_VERBOSE_LOG "Compile in per-frame LOGV() output" OFF)
option(ECD_RELEASE "Public build: log to the memory card only, no network" OFF)
option(ECD_MONO_SMOKE "Initialise Mono ourselves and self-test it (milestone 2) instead of starting Unity" OFF)

set(CMAKE_C_STANDARD 99)
add_compile_options(
  -Wall -Wextra -Wno-unused-parameter
  -fno-strict-aliasing
  -mtune=cortex-a9 -mfpu=neon
)
# -g keeps the DWARF needed to symbolise psp2core dumps. vita-elf-create
# strips it before packaging.
add_compile_options(-g -O2 -fno-omit-frame-pointer)

add_compile_definitions(
  ECD_LOG_HOST="${ECD_LOG_HOST}"
  ECD_LOG_PORT=${ECD_LOG_PORT}
)
if(ECD_VERBOSE_LOG)
  add_compile_definitions(ECD_VERBOSE_LOG=1)
endif()
if(ECD_RELEASE)
  add_compile_definitions(ECD_RELEASE=1)
endif()
if(ECD_MONO_SMOKE)
  add_compile_definitions(ECD_MONO_SMOKE=1)
endif()

include_directories(src)

enable_language(ASM)

file(GLOB_RECURSE ECD_SOURCES
  ${CMAKE_SOURCE_DIR}/src/*.c
  ${CMAKE_SOURCE_DIR}/src/*.cpp
  ${CMAKE_SOURCE_DIR}/src/*.S
)

# FalsoJNI (MIT): the fake JavaVM/JNIEnv, strings and arrays. Its method
# and field handling is replaced by src/jni/unity_jni.c. FALSOJNI_DEBUGLEVEL
# 2 = warnings and errors (to sceClibPrintf only).
set(FALSOJNI_SOURCES
  ${CMAKE_SOURCE_DIR}/third_party/falso_jni/FalsoJNI.c
  ${CMAKE_SOURCE_DIR}/third_party/falso_jni/FalsoJNI_ImplBridge.c
  ${CMAKE_SOURCE_DIR}/third_party/falso_jni/FalsoJNI_Logger.c
  ${CMAKE_SOURCE_DIR}/third_party/falso_jni/converter.c
)
set_source_files_properties(${FALSOJNI_SOURCES} PROPERTIES COMPILE_OPTIONS "-w")
list(APPEND ECD_SOURCES ${FALSOJNI_SOURCES})
include_directories(${CMAKE_SOURCE_DIR}/third_party/falso_jni)
add_compile_definitions(FALSOJNI_DEBUGLEVEL=2)

# The C# add-on is embedded in src/game/mod_blob.S.
set_source_files_properties(${CMAKE_SOURCE_DIR}/src/game/mod_blob.S PROPERTIES
  COMPILE_OPTIONS "-I${CMAKE_SOURCE_DIR}"
  OBJECT_DEPENDS ${CMAKE_SOURCE_DIR}/mod/ecds_mod.dll)

add_executable(${PROJECT_NAME} ${ECD_SOURCES})

# vitaGL ships a C++ shader translator, so the final link goes through the
# C++ driver even though the loader is C.
set_target_properties(${PROJECT_NAME} PROPERTIES LINKER_LANGUAGE CXX)

target_link_libraries(${PROJECT_NAME}
  vitaGL
  vitashark
  SceShaccCgExt
  mathneon
  taihen_stub
  kubridge_stub_weak
  SceShaccCg_stub
  z
  m
  pthread
  SceSysmem_stub
  SceGxm_stub
  SceDisplay_stub
  SceSysmodule_stub
  SceCtrl_stub
  SceTouch_stub
  SceMotion_stub
  SceAudio_stub
  SceCommonDialog_stub
  SceKernelDmacMgr_stub
  SceAppMgr_stub
  SceAppUtil_stub
  ScePower_stub
  SceNet_stub
  SceNetCtl_stub
  SceIme_stub
  ScePhotoExport_stub_weak
  SceVshBridge_stub
)

vita_create_self(eboot.bin ${PROJECT_NAME} UNSAFE)

# ATTRIBUTE2=12 unlocks the extended memory budget (the newlib heap in
# src/main.c does not fit in the default one).
set(VITA_MKSFOEX_FLAGS "${VITA_MKSFOEX_FLAGS} -d ATTRIBUTE2=12")

vita_create_vpk(ECDS.vpk ${VITA_TITLEID} eboot.bin
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE ${CMAKE_SOURCE_DIR}/sce_sys/icon0.png                     sce_sys/icon0.png
  FILE ${CMAKE_SOURCE_DIR}/sce_sys/livearea/contents/bg.png      sce_sys/livearea/contents/bg.png
  FILE ${CMAKE_SOURCE_DIR}/sce_sys/livearea/contents/startup.png sce_sys/livearea/contents/startup.png
  FILE ${CMAKE_SOURCE_DIR}/sce_sys/livearea/contents/template.xml sce_sys/livearea/contents/template.xml
  FILE ${CMAKE_SOURCE_DIR}/LICENSE                licenses/LICENSE.txt
  FILE ${CMAKE_SOURCE_DIR}/licenses/README.txt    licenses/README.txt
  FILE ${CMAKE_SOURCE_DIR}/licenses/GPL-3.0.txt   licenses/GPL-3.0.txt
  FILE ${CMAKE_SOURCE_DIR}/licenses/LGPL-3.0.txt  licenses/LGPL-3.0.txt
  FILE ${CMAKE_SOURCE_DIR}/licenses/LGPL-2.1.txt  licenses/LGPL-2.1.txt
  FILE ${CMAKE_SOURCE_DIR}/licenses/math-neon.txt licenses/math-neon.txt
  FILE ${CMAKE_SOURCE_DIR}/third_party/bladeslinger-LICENSE licenses/bladeslinger.txt
  FILE ${CMAKE_SOURCE_DIR}/third_party/falso_jni/LICENSE    licenses/falso_jni.txt
)
