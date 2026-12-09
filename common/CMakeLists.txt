# common/ — спільні заголовки (header-only): LineBuffer, send_all, протокол, журнал, io.
add_library(ib_common INTERFACE)
target_include_directories(ib_common INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})
find_package(Threads REQUIRED)
target_link_libraries(ib_common INTERFACE Threads::Threads)
