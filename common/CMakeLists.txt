# Спільна бібліотека протоколу й вводу-виводу (common/).
# Заголовки line_buffer.h, net_io.h, protocol.h, journal.h використовує і сервер
# (через include-шлях); ib_common додає клієнтську частину: io.cpp, protocol.cpp.
add_library(ib_common STATIC io.cpp protocol.cpp)
target_include_directories(ib_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(ib_common PRIVATE -Wall -Wextra)
target_link_libraries(ib_common PUBLIC Threads::Threads)
