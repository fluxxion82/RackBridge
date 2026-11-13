cmake_minimum_required(VERSION 3.21)
project(rackbridge_engine CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
file(GLOB ENGINE_SRC CONFIGURE_DEPENDS src/*.cpp)
add_library(rackbridge_engine STATIC ${ENGINE_SRC})
target_include_directories(rackbridge_engine PUBLIC include PRIVATE third_party)
target_compile_options(rackbridge_engine PRIVATE -Wall -Wextra -Wpedantic)
# The io-thread entry points are annotated RB_NONBLOCKING (rackbridge/nonblocking.h): let the compiler verify them.
include(CheckCXXCompilerFlag)
check_cxx_compiler_flag(-Wfunction-effects RB_ENGINE_HAVE_WFUNCTION_EFFECTS)
if(RB_ENGINE_HAVE_WFUNCTION_EFFECTS)
  set_source_files_properties(src/renderer.cpp src/clock_generator.cpp src/cycle_anchor.cpp src/pitch.cpp src/voice_allocator.cpp src/routes.cpp
                              src/modulators.cpp src/live_timeline.cpp
                              PROPERTIES COMPILE_OPTIONS "-Werror=function-effects")
endif()

# M7 v9 (Task 9c): the device-timeline filter runs on the io threads (the timing tap's, the engine's).
if(RB_ENGINE_HAVE_WFUNCTION_EFFECTS)
  set_source_files_properties(src/timeline_filter.cpp PROPERTIES COMPILE_OPTIONS "-Werror=function-effects")
endif()

if(PROJECT_IS_TOP_LEVEL)   # the bridge adds this directory as a subproject and runs its own tests
  enable_testing()
  find_package(Threads REQUIRED)
  file(GLOB TEST_SRC CONFIGURE_DEPENDS tests/*.cpp)
  add_executable(engine_tests ${TEST_SRC})
  target_include_directories(engine_tests PRIVATE third_party)
  target_link_libraries(engine_tests PRIVATE rackbridge_engine Threads::Threads)
  add_test(NAME engine_tests COMMAND engine_tests)
  add_executable(engine_rt_alloc_test tests/rt_alloc/test_rt_alloc.cpp)
  target_include_directories(engine_rt_alloc_test PRIVATE third_party)
  target_link_libraries(engine_rt_alloc_test PRIVATE rackbridge_engine)
  target_compile_options(engine_rt_alloc_test PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME engine_rt_alloc_test COMMAND engine_rt_alloc_test)
endif()
