# SPDX-License-Identifier: Apache-2.0
# Modified for btop-xe: Intel accelerator and power monitoring.

include(FetchContent)
FetchContent_Declare(
  googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG v1.17.0
  FIND_PACKAGE_ARGS NAMES GTest
)
FetchContent_MakeAvailable(googletest)

add_library(libbtop_test)
target_include_directories(libbtop_test PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(libbtop_test libbtop GTest::gtest_main)

add_executable(btop_test cpu_names.cpp tools.cpp)
target_link_libraries(btop_test libbtop_test)

include(GoogleTest)
gtest_discover_tests(btop_test)

add_executable(panels_test panels.cpp)
target_compile_options(panels_test PRIVATE -UNDEBUG)
if(LINUX AND BTOP_GPU)
  target_compile_definitions(panels_test PRIVATE GPU_SUPPORT)
endif()
add_test(NAME panels COMMAND panels_test)

if(LINUX)
  add_executable(intel_metrics_test intel_metrics.cpp)
  target_compile_options(intel_metrics_test PRIVATE -UNDEBUG)
  target_link_libraries(intel_metrics_test PRIVATE Threads::Threads)
  add_test(NAME intel_metrics COMMAND intel_metrics_test)
endif()
