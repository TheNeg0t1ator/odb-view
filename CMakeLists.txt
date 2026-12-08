cmake_minimum_required(VERSION 3.21)
project(odbview_cpp VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)

# --- Qt-free core: archive / .Z / parsers / loader / search ------------------
add_library(odbcore STATIC
  src/core/archive.cpp
  src/core/parsers.cpp
  src/core/loader.cpp
  src/core/search.cpp
  src/core/connect.cpp
)
target_include_directories(odbcore PUBLIC src)
target_link_libraries(odbcore PUBLIC ZLIB::ZLIB Threads::Threads)
target_compile_definitions(odbcore PUBLIC _USE_MATH_DEFINES)

if(MINGW)
  # self-contained executables: no libstdc++/libgcc/winpthread DLLs needed
  set(STATIC_RT -static-libgcc -static-libstdc++ -Wl,-Bstatic,--whole-archive -lwinpthread -Wl,--no-whole-archive,-Bdynamic)
endif()

# --- synthetic boards for tests and demos -----------------------------------
add_library(odbsynth STATIC src/synth/synth.cpp)
target_link_libraries(odbsynth PUBLIC odbcore)

# --- console tools: check / dump --------------------------------------------
add_executable(odbview-cli src/cli/main.cpp)
target_link_libraries(odbview-cli PRIVATE odbcore odbsynth ${STATIC_RT})

# --- tests: synthetic boards only ------------------------------------------
add_executable(odbview-tests tests/tests.cpp)
target_include_directories(odbview-tests PRIVATE src)
target_link_libraries(odbview-tests PRIVATE odbsynth ${STATIC_RT})
target_compile_definitions(odbview-tests PRIVATE ODBVIEW_CLI="$<TARGET_FILE:odbview-cli>")
add_dependencies(odbview-tests odbview-cli)
enable_testing()
add_test(NAME odbview-tests COMMAND odbview-tests)

# --- GUI: Qt Widgets + OpenGL ----------------------------------------------
find_package(Qt6 COMPONENTS Widgets OpenGL OpenGLWidgets QUIET)
if(Qt6_FOUND)
  set(CMAKE_AUTOMOC ON)
  add_executable(odbview WIN32
    src/gfx/tessellate.cpp
    src/gfx/board_gl.cpp
    src/ui/main_window.cpp
    src/ui/main.cpp
  )
  target_link_libraries(odbview PRIVATE odbcore Qt6::Widgets Qt6::OpenGL Qt6::OpenGLWidgets ${STATIC_RT})
else()
  message(WARNING "Qt6 not found: only odbview-cli will be built")
endif()
