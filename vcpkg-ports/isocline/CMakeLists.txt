# Build recipe for the isocline overlay port: src/isocline.c is a single TU that #includes the rest.
cmake_minimum_required(VERSION 3.20)
project(isocline LANGUAGES C)

add_library(isocline STATIC ../src/isocline.c)
set_target_properties(isocline PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
target_compile_definitions(isocline PRIVATE IC_NO_DEBUG_MSG)
target_include_directories(isocline PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../include>
    $<INSTALL_INTERFACE:include>)

include(GNUInstallDirs)
install(TARGETS isocline EXPORT isocline-targets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(FILES ../include/isocline.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT isocline-targets NAMESPACE isocline:: FILE isoclineConfig.cmake
    DESTINATION share/isocline)
