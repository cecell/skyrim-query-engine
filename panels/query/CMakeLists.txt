# skqe_panel_query.dll: SkQE's query + record view panel. A separate CMake project
# (Qt only here, never in skqe's own build): it builds skqe's library again with the
# dynamic CRT (/MD) that SkQE and Qt use, and the panel DLL on top.
#
#   build.cmd            (vcvars 14.44, Qt 6.8.3 msvc2022_64, Ninja, Release)
cmake_minimum_required(VERSION 3.21)
project(skqe_panel_query LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)


set(SKQE_PANEL_SDK "C:/projects/skqe-panel-sdk" CACHE PATH "The SkQE panel SDK (include/skqe_panel_api.h)")

# skqe's library: /MD, data files built in (the panel has no exe folder of its own),
# no writer, no tests.
set(SKQE_DYNAMIC_CRT ON CACHE BOOL "" FORCE)
set(SKQE_EMBED_DATA ON CACHE BOOL "" FORCE)
set(SKQE_EDIT OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../.. skqe EXCLUDE_FROM_ALL)

find_package(Qt6 6.8 REQUIRED COMPONENTS Widgets)

add_library(skqe_panel_query SHARED query_panel.cpp query_results.cpp query_results.h query_data.cpp query_data.h)
target_include_directories(skqe_panel_query PRIVATE ${SKQE_PANEL_SDK}/include)
target_link_libraries(skqe_panel_query PRIVATE skqe Qt6::Widgets)
target_compile_definitions(skqe_panel_query PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(skqe_panel_query PRIVATE /utf-8 /W3 /EHsc)
set_target_properties(skqe_panel_query PROPERTIES PREFIX "" AUTOMOC ON
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
add_custom_command(TARGET skqe_panel_query POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/skqe.query.strings.json
            $<TARGET_FILE_DIR:skqe_panel_query>/skqe.query.strings.json)

# A console check of the data layer alone (no Qt): query_data_check <plugins.db> [assets.db]
add_executable(query_data_check query_data_check.cpp query_data.cpp)
target_link_libraries(query_data_check PRIVATE skqe)
target_compile_options(query_data_check PRIVATE /utf-8 /W3 /EHsc)
set_target_properties(query_data_check PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
