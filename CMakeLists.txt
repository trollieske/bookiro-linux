cmake_minimum_required(VERSION 3.24)
project(bookiro LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 DBus Multimedia ShaderTools Test)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
option(BOOKIRO_STREAM_NAME "Tell podcast hosts that it is Bookiro that plays, see src/caller.cpp" ON)
file(GLOB bookiro_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
if(NOT BOOKIRO_STREAM_NAME)
  list(REMOVE_ITEM bookiro_sources ${CMAKE_SOURCE_DIR}/src/caller.cpp)
endif()
list(REMOVE_ITEM bookiro_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
add_library(bookiro_core STATIC ${bookiro_sources})
target_include_directories(bookiro_core PUBLIC src)
target_link_libraries(bookiro_core PUBLIC
  Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::DBus Qt6::Multimedia)
target_compile_options(bookiro_core PUBLIC -Wall -Wextra)
if(BOOKIRO_STREAM_NAME)
  target_compile_definitions(bookiro_core PUBLIC BOOKIRO_STREAM_NAME)
  target_link_options(bookiro_core PUBLIC -Wl,--export-dynamic-symbol=avformat_open_input)
endif()

# The interface is compiled when Bookiro is built, so a start doesn't parse it.
# It is part of the library, and loads as qrc:/Bookiro/Main.qml in the app and the
# tests alike. A new .qml or .js file in src/ needs no line here or anywhere:
# Card.qml is simply Card { } in the others.
file(GLOB bookiro_qml RELATIVE ${CMAKE_SOURCE_DIR} CONFIGURE_DEPENDS src/*.qml src/*.js)
foreach(file ${bookiro_qml})
  get_filename_component(name ${file} NAME)
  set_source_files_properties(${file} PROPERTIES QT_RESOURCE_ALIAS ${name})
endforeach()
qt_add_qml_module(bookiro_core
  URI Bookiro
  RESOURCE_PREFIX /
  OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/qml/Bookiro
  NO_PLUGIN
  QML_FILES ${bookiro_qml})

# The shaders are compiled from their source in every build, by the qsb of the
# Qt that Bookiro is built with. No compiled shader is kept in the repository.
file(GLOB bookiro_shaders RELATIVE ${CMAKE_SOURCE_DIR} CONFIGURE_DEPENDS src/shaders/*.frag src/shaders/*.vert)
set(bookiro_shader_names ${bookiro_shaders})
list(TRANSFORM bookiro_shader_names REPLACE "^src/(.*)$" "\\1.qsb")
qt_add_shaders(bookiro_core bookiro_shaders
  PREFIX /Bookiro
  FILES ${bookiro_shaders}
  OUTPUTS ${bookiro_shader_names})

# The whole library: nothing calls the compiled interface by name, so the linker
# would drop it, and Bookiro would quietly parse the QML at run time instead.
add_executable(bookiro src/main.cpp src/resources.qrc)
target_link_libraries(bookiro PRIVATE $<LINK_LIBRARY:WHOLE_ARCHIVE,bookiro_core>)

enable_testing()
add_executable(bookiro_tests tests/bookiro_tests.cpp src/resources.qrc)
target_link_libraries(bookiro_tests PRIVATE $<LINK_LIBRARY:WHOLE_ARCHIVE,bookiro_core> Qt6::Test)
add_test(NAME bookiro_tests COMMAND bookiro_tests)
set_tests_properties(bookiro_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)
# Presses every control in every view, by hand and by keyboard. It takes minutes,
# so it runs only when asked for: bin/test -C Sweep -L sweep -j12
add_test(NAME sweep_fingers CONFIGURATIONS Sweep COMMAND bookiro_tests aFingerOpensAsksAndScrolls aFingerScrollsWithoutOpening enterChoosesWhatHasTheKeyboard)
set_tests_properties(sweep_fingers PROPERTIES LABELS sweep TIMEOUT 900
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QTEST_FUNCTION_TIMEOUT=900000;BOOKIRO_SWEEP=all")
foreach(view 1300 900 480 compact)
  add_test(NAME sweep_${view}_look CONFIGURATIONS Sweep COMMAND bookiro_tests everyControlDoesWhatItSays)
  set_tests_properties(sweep_${view}_look PROPERTIES LABELS sweep TIMEOUT 900
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QTEST_FUNCTION_TIMEOUT=900000;BOOKIRO_SWEEP=${view} look 1/1")
  foreach(how mouse touch enter space keypad)
    foreach(part 1 2 3)
      set(name sweep_${view}_${how}_${part})
      add_test(NAME ${name} CONFIGURATIONS Sweep COMMAND bookiro_tests everyControlDoesWhatItSays)
      set_tests_properties(${name} PROPERTIES LABELS sweep TIMEOUT 900
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QTEST_FUNCTION_TIMEOUT=900000;BOOKIRO_SWEEP=${view} ${how} ${part}/3")
    endforeach()
  endforeach()
endforeach()
# Listens on a sound server of its own, and skips where there is none.
add_executable(sound_tests tests/sound_tests.cpp tests/ears.h src/resources.qrc)
target_link_libraries(sound_tests PRIVATE $<LINK_LIBRARY:WHOLE_ARCHIVE,bookiro_core> Qt6::Test)
target_compile_definitions(sound_tests PRIVATE PODCAST_HOST="${CMAKE_SOURCE_DIR}/tests/podcast_host.py")
add_test(NAME sound_tests COMMAND sound_tests)
set_tests_properties(sound_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen TIMEOUT 400)
# The reader's controls at every size: bin/test -C Sweep -L sweep
add_test(NAME sweep_reader CONFIGURATIONS Sweep COMMAND bookiro_tests readerControlsDoWhatTheySay)
set_tests_properties(sweep_reader PROPERTIES LABELS sweep TIMEOUT 900
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QTEST_FUNCTION_TIMEOUT=900000;BOOKIRO_SWEEP=all")

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(TARGETS bookiro RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES share/bookiro.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/bookiro.png DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/512x512/apps)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/bookiro)
add_test(NAME media_worker COMMAND python3 -B ${CMAKE_SOURCE_DIR}/tests/test_worker.py)
add_test(NAME servers COMMAND python3 -B ${CMAKE_SOURCE_DIR}/tests/test_servers.py)

# Draws the interface on the real graphics chip without a window. See tests/gpu/run.
option(BOOKIRO_GPU "Build the off-screen graphics harness" OFF)
if(BOOKIRO_GPU)
  add_subdirectory(tests/gpu)
endif()
