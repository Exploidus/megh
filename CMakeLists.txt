cmake_minimum_required(VERSION 3.16)
project(megh VERSION 1.0.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

add_library(megh STATIC
    src/megh_core.c
    src/megh_os.c
    src/megh_sock.c
    src/megh_std.c
)

target_include_directories(megh PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

if(WIN32)
    target_link_libraries(megh PUBLIC ws2_32)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(megh PUBLIC Threads::Threads)
endif()

include(GNUInstallDirs)
install(TARGETS megh ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(FILES include/megh.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

configure_file(megh.pc.in ${CMAKE_CURRENT_BINARY_DIR}/megh.pc @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/megh.pc DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig)
