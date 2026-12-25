cmake_minimum_required(VERSION 3.20)
project(Ghost LANGUAGES CXX)

if(NOT WIN32)
  message(FATAL_ERROR "Ghost is Windows-only")
endif()

if(NOT MSVC)
  message(FATAL_ERROR "Ghost builds with MSVC (Visual Studio 2022, C++ x64/x86 tools)")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

cmake_policy(SET CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(GHOST_EMBED_HELPER "Embed the other-architecture engine into Ghost.exe so one exe handles x64 and x86 targets (Visual Studio generators)" ON)
option(GHOST_HELPER_ONLY "Build only the headless CLI engine (used for the embedded helper)" OFF)

set(JAX_CORE_SOURCES
  src/common.h
  src/common.cpp
  src/processes.h
  src/processes.cpp
  src/pe.h
  src/pe.cpp
  src/target_process.h
  src/target_process.cpp
  src/injector.h
  src/injector.cpp
  src/manualmap.h
  src/manualmap.cpp
  src/helper.h
  src/helper.cpp
  src/settings.h
  src/scrambler.h
  src/scrambler.cpp
  src/cli.h
  src/cli.cpp
)

set(JAX_GUI_SOURCES
  src/background.h
  src/background.cpp
  src/gui.h
  src/gui_internal.h
  src/gui.cpp
  src/gui_render.cpp
  src/result_dialog.h
  src/result_dialog.cpp
  src/settings_dialog.h
  src/settings_dialog.cpp
)

if(GHOST_HELPER_ONLY)
  set(GHOST_MAIN_SOURCE src/helper_main.cpp)
  set(GHOST_RES_SOURCES res/helper.rc res/app.manifest res/jax_resources.h)
  set(GHOST_EXTRA_SOURCES)
  set(GHOST_LIBS user32 shell32)
else()
  set(GHOST_MAIN_SOURCE src/main.cpp)
  set(GHOST_RES_SOURCES res/app.rc res/app.manifest res/app.ico res/background.png res/jax_resources.h)
  set(GHOST_EXTRA_SOURCES ${JAX_GUI_SOURCES})
  set(GHOST_LIBS user32 gdi32 comctl32 comdlg32 shell32 gdiplus windowscodecs ole32)
endif()

add_executable(Ghost WIN32 ${JAX_CORE_SOURCES} ${GHOST_EXTRA_SOURCES} ${GHOST_MAIN_SOURCE} ${GHOST_RES_SOURCES})
target_include_directories(Ghost PRIVATE src)
target_compile_definitions(Ghost PRIVATE UNICODE _UNICODE)
target_compile_options(Ghost PRIVATE
  /W4 /permissive- /utf-8 /Zc:inline /GR- /EHsc
  $<$<CONFIG:Release>:/O1;/Gy;/Gw;/GL;/guard:cf->
)
target_link_libraries(Ghost PRIVATE ${GHOST_LIBS})
target_link_options(Ghost PRIVATE
  /MANIFEST:NO
  $<$<CONFIG:Release>:/LTCG;/OPT:REF;/OPT:ICF;/INCREMENTAL:NO>
  $<$<CONFIG:Debug>:/INCREMENTAL:NO>
)
set_target_properties(Ghost PROPERTIES OUTPUT_NAME "Ghost")

if(GHOST_EMBED_HELPER)
  if(NOT CMAKE_GENERATOR MATCHES "Visual Studio")
    message(WARNING "GHOST_EMBED_HELPER needs a Visual Studio generator; building a single-architecture Ghost.exe. "
                    "Use -G \"Visual Studio 17 2022\" -A x64 (or -A Win32) to get one exe for both architectures.")
  else()
    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
      set(GHOST_HELPER_PLATFORM "Win32")
      set(GHOST_HELPER_ARCH "x86")
    else()
      set(GHOST_HELPER_PLATFORM "x64")
      set(GHOST_HELPER_ARCH "x64")
    endif()
    set(GHOST_HELPER_BUILD_DIR "${CMAKE_BINARY_DIR}/helper-${GHOST_HELPER_ARCH}")
    set(GHOST_HELPER_OUTPUT "${CMAKE_BINARY_DIR}/embedded/ghost-helper-${GHOST_HELPER_ARCH}.exe")
    set(GHOST_HELPER_RC "${CMAKE_BINARY_DIR}/generated/embedded_helper.rc")

    add_custom_command(
      OUTPUT "${GHOST_HELPER_OUTPUT}"
      COMMAND "${CMAKE_COMMAND}" -S "${CMAKE_SOURCE_DIR}" -B "${GHOST_HELPER_BUILD_DIR}" -G "${CMAKE_GENERATOR}"
              -A "${GHOST_HELPER_PLATFORM}" -DGHOST_EMBED_HELPER=OFF -DGHOST_HELPER_ONLY=ON
      COMMAND "${CMAKE_COMMAND}" --build "${GHOST_HELPER_BUILD_DIR}" --config "$<CONFIG>"
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/embedded"
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${GHOST_HELPER_BUILD_DIR}/$<CONFIG>/Ghost.exe"
              "${GHOST_HELPER_OUTPUT}"
      DEPENDS ${JAX_CORE_SOURCES} src/helper_main.cpp res/helper.rc res/app.manifest res/jax_resources.h CMakeLists.txt
      COMMENT "Building the embedded ${GHOST_HELPER_ARCH} helper engine"
      VERBATIM
    )
    add_custom_target(GhostEmbeddedHelper DEPENDS "${GHOST_HELPER_OUTPUT}")
    add_dependencies(Ghost GhostEmbeddedHelper)
    file(GENERATE OUTPUT "${GHOST_HELPER_RC}" CONTENT "300 RCDATA \"${GHOST_HELPER_OUTPUT}\"\n")
    set_source_files_properties("${GHOST_HELPER_RC}" PROPERTIES GENERATED TRUE OBJECT_DEPENDS "${GHOST_HELPER_OUTPUT}")
    target_sources(Ghost PRIVATE "${GHOST_HELPER_RC}")
    target_compile_definitions(Ghost PRIVATE GHOST_HAS_EMBEDDED_HELPER=1)
    message(STATUS "Ghost will embed the ${GHOST_HELPER_ARCH} helper engine from ${GHOST_HELPER_OUTPUT}")
  endif()
endif()
