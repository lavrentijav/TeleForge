cmake_minimum_required(VERSION 3.16)
project(archive_sqlite_test LANGUAGES C CXX)
enable_testing()
add_executable(archive_sqlite_test main.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_archive_sqlite.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_cloud_outbox.cpp
    ../../Telegram/SourceFiles/tfc/libs/sqlite/sqlite3.c)
target_include_directories(archive_sqlite_test PRIVATE ../../Telegram/SourceFiles)
target_compile_features(archive_sqlite_test PRIVATE cxx_std_17)
if(UNIX)
    find_package(Threads REQUIRED)
    target_link_libraries(archive_sqlite_test PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
endif()
add_test(NAME archive_sqlite COMMAND archive_sqlite_test)
