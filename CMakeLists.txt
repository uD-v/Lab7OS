cmake_minimum_required(VERSION 3.16)
project(ideaboard CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug)
endif()

find_package(Threads REQUIRED)

# --- BoardServer (Бекенд-1) ---
# ТИМЧАСОВО: helper_link_stub.cpp — заглушка без IPC.
# Коли Бекенд-2 додасть server/helper_link.cpp, замінити тут stub на нього
# і додати add_executable(tally ...) для TallyService.
add_executable(server
  server/main.cpp
  server/server.cpp
  server/board.cpp
  server/helper_link_stub.cpp
)
target_include_directories(server PRIVATE common server)
target_compile_options(server PRIVATE -Wall -Wextra)
target_link_libraries(server PRIVATE Threads::Threads)
add_subdirectory(loadtest)
