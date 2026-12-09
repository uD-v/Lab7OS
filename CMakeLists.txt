# GUI-клієнт IdeaBoard (Фронт-2). Qt використовується ЛИШЕ для інтерфейсу;
# уся мережа — через ib_qt_client (обгортка Фронт-1 над POSIX-сокетами).
#
# У кореневому CMakeLists.txt мають бути рядки (порядок важливий):
#   add_subdirectory(client_core)   # створює ib_qt_client
#   add_subdirectory(gui)

find_package(Qt6 REQUIRED COMPONENTS Widgets)
find_package(Threads REQUIRED)

set(CMAKE_AUTOMOC ON)   # потрібен для Q_OBJECT у main_window.h

add_executable(ideaboard_gui
  main.cpp
  main_window.h
  main_window.cpp
)
target_compile_options(ideaboard_gui PRIVATE -Wall -Wextra)
target_link_libraries(ideaboard_gui PRIVATE ib_qt_client Qt6::Widgets Threads::Threads)
