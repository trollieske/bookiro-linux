# Not part of the suite or of the app: only with -DBOOKIRO_GPU=ON, see run.
find_package(Qt6 REQUIRED COMPONENTS GuiPrivate)
add_executable(bookiro_gpu gpu.cpp ${CMAKE_SOURCE_DIR}/src/resources.qrc)
target_link_libraries(bookiro_gpu PRIVATE $<LINK_LIBRARY:WHOLE_ARCHIVE,bookiro_core> Qt6::GuiPrivate)
