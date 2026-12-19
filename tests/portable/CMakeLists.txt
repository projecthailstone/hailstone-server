cmake_minimum_required(VERSION 3.20)
project(hailstone_protocol_tests LANGUAGES CXX)

get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
find_package(fmt CONFIG REQUIRED)
find_package(unofficial-sodium CONFIG REQUIRED)
add_subdirectory("${root}/tests/cppunit" cppunit)
set_target_properties(cppunit PROPERTIES ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
add_executable(protocol_tests
    main.cpp
    "${root}/common/hailstone/resume.cpp"
    "${root}/common/hailstone/resync.cpp"
    "${root}/hs-control/auth/roles.cpp"
)
target_compile_features(protocol_tests PRIVATE cxx_std_20)
target_include_directories(protocol_tests PRIVATE "${root}" "${root}/tests")
target_compile_definitions(protocol_tests PRIVATE HS_SOURCE_DIR="${root}")
if(MSVC)
    target_compile_options(protocol_tests PRIVATE /utf-8)
    target_compile_definitions(protocol_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
target_link_libraries(protocol_tests PRIVATE cppunit fmt::fmt unofficial-sodium::sodium)
enable_testing()
add_test(NAME protocol_tests COMMAND protocol_tests)
