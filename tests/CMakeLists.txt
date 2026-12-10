add_executable(basin_tests
  main.cpp
  core_test.cpp
  model_test.cpp
  scenario_test.cpp
  binary_test.cpp
)

# Programs the binary-mode tests run under ptrace. They sit next to
# toy_server in the top of the build tree, where BinaryService looks.
add_executable(probe fixtures/probe.c)
target_link_libraries(probe PRIVATE Threads::Threads)
set_target_properties(probe PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
add_dependencies(basin_tests probe toy_server)
target_link_libraries(basin_tests PRIVATE basin_core)
target_compile_definitions(basin_tests PRIVATE BASIN_SCENARIO_DIR="${CMAKE_SOURCE_DIR}/scenarios")
add_test(NAME basin_tests COMMAND basin_tests)
