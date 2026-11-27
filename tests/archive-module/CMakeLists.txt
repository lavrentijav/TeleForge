cmake_minimum_required(VERSION 3.16)
project(archive_module_test LANGUAGES C CXX)
find_package(OpenSSL REQUIRED)
enable_testing()
add_executable(archive_module_test main.cpp
    ../../Telegram/SourceFiles/tfc/features/archive/archive_module.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_journal_cloud_bridge.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_profile_archive.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_archive_recovery.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_cloud_drain.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_cloud_outbox.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_archive_crypto.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_archive_event.cpp
    ../../Telegram/SourceFiles/tfc/libs/sqlite/sqlite3.c)
target_include_directories(archive_module_test PRIVATE ../../Telegram/SourceFiles)
target_compile_features(archive_module_test PRIVATE cxx_std_17)
target_link_libraries(archive_module_test PRIVATE OpenSSL::Crypto)
if(UNIX)
    find_package(Threads REQUIRED)
    target_link_libraries(archive_module_test PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
endif()
if(WIN32)
    target_link_libraries(archive_module_test PRIVATE crypt32 ws2_32)
endif()
add_test(NAME archive_module COMMAND archive_module_test)
