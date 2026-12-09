cmake_minimum_required(VERSION 3.16)
project(ideaboard CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug)
endif()

# Усі програми — в один каталог build/bin: сервер шукає tally поруч із собою.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

find_package(Threads REQUIRED)

# --- BoardServer (Бекенд-1) ---
add_executable(server
  server/main.cpp
  server/server.cpp
  server/board.cpp
  server/helper_link.cpp
)
target_include_directories(server PRIVATE common server)
target_compile_options(server PRIVATE -Wall -Wextra)
target_link_libraries(server PRIVATE Threads::Threads)
add_subdirectory(loadtest)
add_subdirectory(tally)

# --- Клієнти (Фронт-1, Фронт-2) ---
add_subdirectory(common)        # ib_common: спільні заголовки
add_subdirectory(client_core)   # ib_client_core (+ ib_qt_client, якщо є Qt 6)
add_subdirectory(client_cli)    # консольний клієнт build/bin/client

# GUI збирається лише за наявності Qt 6 (sudo apt install qt6-base-dev).
find_package(Qt6 QUIET COMPONENTS Widgets)
if(Qt6_FOUND)
  add_subdirectory(gui)         # build/bin/ideaboard_gui
else()
  message(STATUS "Qt6 Widgets not found: GUI is not built")
endif()
