cmake_minimum_required(VERSION 3.16)
project(archive_search_test LANGUAGES C CXX)
enable_testing()
add_executable(archive_search_test main.cpp
    ../../Telegram/SourceFiles/tfc/features/archive/archive_search.cpp
    ../../Telegram/SourceFiles/tfc/features/archive/archive_text_normalize.cpp
    ../../Telegram/SourceFiles/tfc/libs/sqlite/sqlite3.c)
# The bundled amalgamation ships FTS5 but only builds it with this define.
set_source_files_properties(../../Telegram/SourceFiles/tfc/libs/sqlite/sqlite3.c
    PROPERTIES COMPILE_DEFINITIONS SQLITE_ENABLE_FTS5=1)
target_include_directories(archive_search_test PRIVATE ../../Telegram/SourceFiles)
target_compile_features(archive_search_test PRIVATE cxx_std_17)
if(MSVC)
    target_compile_options(archive_search_test PRIVATE /utf-8)
endif()
if(UNIX)
    find_package(Threads REQUIRED)
    target_link_libraries(archive_search_test PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
endif()
add_test(NAME archive_search COMMAND archive_search_test)
