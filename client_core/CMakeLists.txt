add_library(ib_client_core STATIC client_core.cpp)
target_include_directories(ib_client_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(ib_client_core PUBLIC ib_common)

# Qt-адаптер для GUI: збирається, лише якщо знайдено Qt 6.
# GUI (Фронт-2) підключає:  target_link_libraries(ideaboard_gui PRIVATE ib_qt_client Qt6::Widgets)
find_package(Qt6 QUIET COMPONENTS Core)
if(Qt6_FOUND)
    add_library(ib_qt_client STATIC qt/qt_client.cpp qt/qt_client.h)
    set_target_properties(ib_qt_client PROPERTIES AUTOMOC ON)
    target_include_directories(ib_qt_client PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/qt)
    target_link_libraries(ib_qt_client PUBLIC ib_client_core Qt6::Core)

    add_executable(qt_check qt/qt_check.cpp)
    target_link_libraries(qt_check PRIVATE ib_qt_client)
else()
    message(STATUS "Qt6 not found: ib_qt_client is not built (sudo apt install qt6-base-dev)")
endif()
