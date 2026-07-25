add_executable(argus_tests
    test_main.cpp
    test_core.cpp
    test_algorithms.cpp
    test_behaviour.cpp
)

target_link_libraries(argus_tests PRIVATE argus_core)

target_include_directories(argus_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

set_target_properties(argus_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

# One CTest entry for the whole suite. The suite has its own reporting, so
# splitting it into per-test CTest entries would duplicate that for no gain.
add_test(NAME argus_unit_tests
         COMMAND argus_tests
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

set_tests_properties(argus_unit_tests PROPERTIES TIMEOUT 120)
