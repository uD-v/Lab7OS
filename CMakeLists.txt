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
add_subdirectory(common)       # ib_common
add_subdirectory(client_core)  # ib_client_core; з Qt 6 — ще ib_qt_client і qt_check
add_subdirectory(client_cli)   # client

# GUI потребує Qt 6 Widgets (sudo apt install qt6-base-dev). Без Qt решта
# проєкту збирається, а GUI просто пропускається.
find_package(Qt6 QUIET COMPONENTS Widgets)
if(Qt6Widgets_FOUND AND TARGET ib_qt_client)
  add_subdirectory(gui)        # ideaboard_gui
else()
  message(STATUS "Qt6 Widgets not found: GUI is not built (sudo apt install qt6-base-dev)")
endif()
