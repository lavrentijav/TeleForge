cmake_minimum_required(VERSION 3.16)
project(archive_mysql_test LANGUAGES CXX)
enable_testing()

set(ARCHIVE_SRC ../../Telegram/SourceFiles/tfc/features/sync/teleforge_archive_mysql.cpp)

# Always built: the not-compiled branch (no TELEFORGE_WITH_MYSQL) must throw.
add_executable(archive_mysql_stub_test main.cpp ${ARCHIVE_SRC})
target_include_directories(archive_mysql_stub_test PRIVATE ../../Telegram/SourceFiles)
target_compile_features(archive_mysql_stub_test PRIVATE cxx_std_17)
add_test(NAME archive_mysql_stub COMMAND archive_mysql_stub_test)

# Real-database test: only when the client header and library are found.
file(GLOB _mysql_hdr_hints
    "C:/Program Files/MariaDB */include/mysql"
    "C:/Program Files/MySQL/MySQL Server */include"
    "C:/Program Files/MySQL/Connector C */include"
    "D:/TeleForge/Libraries/win64/*/include/mysql"
    "C:/vcpkg/installed/x64-windows/include/mysql")
file(GLOB _mysql_lib_hints
    "C:/Program Files/MariaDB */lib"
    "C:/Program Files/MySQL/MySQL Server */lib"
    "C:/Program Files/MySQL/Connector C */lib"
    "D:/TeleForge/Libraries/win64/*/lib"
    "C:/vcpkg/installed/x64-windows/lib")
find_path(MYSQL_INCLUDE_DIR NAMES mysql.h
    HINTS ${_mysql_hdr_hints} PATH_SUFFIXES mysql mariadb)
find_library(MYSQL_LIBRARY NAMES libmariadb mariadb libmysql mysqlclient
    HINTS ${_mysql_lib_hints})

if(MYSQL_INCLUDE_DIR AND MYSQL_LIBRARY)
    message(STATUS "archive-mysql: real-database test enabled: ${MYSQL_LIBRARY}")
    get_filename_component(_mysql_include_parent "${MYSQL_INCLUDE_DIR}" DIRECTORY)
    add_executable(archive_mysql_test main.cpp ${ARCHIVE_SRC})
    target_include_directories(archive_mysql_test PRIVATE
        ../../Telegram/SourceFiles "${MYSQL_INCLUDE_DIR}" "${_mysql_include_parent}")
    target_compile_definitions(archive_mysql_test PRIVATE TELEFORGE_WITH_MYSQL=1)
    target_compile_features(archive_mysql_test PRIVATE cxx_std_17)
    target_link_libraries(archive_mysql_test PRIVATE "${MYSQL_LIBRARY}")
    if(WIN32)
        get_filename_component(_mysql_libdir "${MYSQL_LIBRARY}" DIRECTORY)
        file(GLOB _mysql_dlls "${_mysql_libdir}/*.dll")
        foreach(_dll ${_mysql_dlls})
            add_custom_command(TARGET archive_mysql_test POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_dll}"
                    "$<TARGET_FILE_DIR:archive_mysql_test>")
        endforeach()
    endif()
    add_test(NAME archive_mysql COMMAND archive_mysql_test)
else()
    message(STATUS "archive-mysql: no MySQL/MariaDB client found; building only the stub test")
endif()
