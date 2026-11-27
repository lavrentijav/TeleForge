cmake_minimum_required(VERSION 3.16)
project(archive_factory_test LANGUAGES C CXX)
enable_testing()
add_executable(archive_factory_test main.cpp
    ../../Telegram/SourceFiles/tfc/features/archive/archive_connector_factory.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_archive_pg.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_archive_sqlite.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_cloud_outbox.cpp
    ../../Telegram/SourceFiles/tfc/libs/sqlite/sqlite3.c)
target_include_directories(archive_factory_test PRIVATE ../../Telegram/SourceFiles)
target_compile_features(archive_factory_test PRIVATE cxx_std_17)
# The MySQL connector needs the client library; the factory is tested without it.
target_compile_definitions(archive_factory_test PRIVATE TELEFORGE_ARCHIVE_NO_MYSQL=1)
if(UNIX)
    find_package(Threads REQUIRED)
    target_link_libraries(archive_factory_test PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
endif()
add_test(NAME archive_factory COMMAND archive_factory_test)
