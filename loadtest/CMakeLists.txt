# loadtest — тестовий клієнт T7. Підключається з кореневого CMakeLists.txt:
#   add_subdirectory(loadtest)
# або збирається окремо:
#   cmake -S loadtest -B build-loadtest -DCMAKE_BUILD_TYPE=Release && cmake --build build-loadtest
cmake_minimum_required(VERSION 3.16)
project(ideaboard_loadtest CXX)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)  # T7 вимірюємо лише в Release (-O2)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Threads REQUIRED)

add_executable(loadtest loadtest.cpp)
target_compile_options(loadtest PRIVATE -Wall -Wextra)
target_link_libraries(loadtest PRIVATE Threads::Threads)
