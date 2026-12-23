cmake_minimum_required(VERSION 3.15)
project(androidauto_client_example LANGUAGES C)

find_package(androidauto-client CONFIG REQUIRED)
add_executable(androidauto-client-example main.c)
target_compile_features(androidauto-client-example PRIVATE c_std_11)
target_link_libraries(androidauto-client-example PRIVATE androidauto::client)
