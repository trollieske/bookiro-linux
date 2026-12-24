cmake_minimum_required(VERSION 3.21)
project(bookiro LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 DBus Test)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
file(GLOB bookiro_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM bookiro_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
add_library(bookiro_core STATIC ${bookiro_sources})
target_include_directories(bookiro_core PUBLIC src)
target_link_libraries(bookiro_core PUBLIC
  Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::DBus)
target_compile_options(bookiro_core PUBLIC -Wall -Wextra)

add_executable(bookiro src/main.cpp src/resources.qrc)
target_link_libraries(bookiro PRIVATE bookiro_core)

# The tests load the real Main.qml, so they carry the resources too.
enable_testing()
add_executable(bookiro_tests tests/bookiro_tests.cpp src/resources.qrc)
target_link_libraries(bookiro_tests PRIVATE bookiro_core Qt6::Test)
add_test(NAME bookiro_tests COMMAND bookiro_tests)
set_tests_properties(bookiro_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(TARGETS bookiro RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES share/bookiro.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/bookiro.png DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/512x512/apps)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/bookiro)
add_test(NAME media_worker COMMAND python3 -B ${CMAKE_SOURCE_DIR}/tests/test_worker.py)

# Native Wayland overlay on Omarchy. Other desktops get a small tool window.
find_package(LayerShellQt QUIET)
if(TARGET LayerShellQt::Interface)
  target_link_libraries(bookiro_core PUBLIC LayerShellQt::Interface)
  target_compile_definitions(bookiro_core PRIVATE BOOKIRO_LAYER_SHELL)
endif()
