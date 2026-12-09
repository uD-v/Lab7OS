# tally/CMakeLists.txt (Бекенд-2)
# Підключається з кореневого CMakeLists.txt: add_subdirectory(tally)
find_package(Threads REQUIRED)

add_executable(tally main.cpp)
target_compile_options(tally PRIVATE -Wall -Wextra)

# Самоперевірка HelperLink без сервера (T1, T2, T6 у мініатюрі).
add_executable(helper_demo helper_link_demo.cpp ../server/helper_link.cpp)
target_include_directories(helper_demo PRIVATE ../server)
target_compile_options(helper_demo PRIVATE -Wall -Wextra)
target_link_libraries(helper_demo PRIVATE Threads::Threads)
