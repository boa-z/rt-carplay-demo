cmake_minimum_required(VERSION 3.20)
project(carplay_client_example LANGUAGES C)

find_package(carplay-client CONFIG REQUIRED)
add_executable(carplay-client-example main.c)
target_compile_features(carplay-client-example PRIVATE c_std_11)
target_link_libraries(carplay-client-example PRIVATE carplay::client)
