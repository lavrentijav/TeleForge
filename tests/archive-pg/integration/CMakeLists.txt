cmake_minimum_required(VERSION 3.16)
project(archive_pg_integration LANGUAGES CXX)
find_package(PostgreSQL REQUIRED)
add_executable(archive_pg_integration main.cpp
    ../../../Telegram/SourceFiles/tfc/features/sync/teleforge_archive_pg.cpp)
target_include_directories(archive_pg_integration PRIVATE ../../../Telegram/SourceFiles)
target_link_libraries(archive_pg_integration PRIVATE PostgreSQL::PostgreSQL)
target_compile_definitions(archive_pg_integration PRIVATE TELEFORGE_WITH_POSTGRES=1)
target_compile_features(archive_pg_integration PRIVATE cxx_std_17)
