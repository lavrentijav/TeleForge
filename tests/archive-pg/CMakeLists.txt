cmake_minimum_required(VERSION 3.16)
project(archive_pg_test LANGUAGES CXX)
enable_testing()
add_executable(archive_pg_test main.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_archive_pg.cpp)
target_include_directories(archive_pg_test PRIVATE . ../../Telegram/SourceFiles)
target_compile_definitions(archive_pg_test PRIVATE TELEFORGE_WITH_POSTGRES=1)
target_compile_features(archive_pg_test PRIVATE cxx_std_17)
add_test(NAME archive_pg COMMAND archive_pg_test)
