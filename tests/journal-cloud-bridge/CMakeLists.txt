cmake_minimum_required(VERSION 3.16)
project(journal_cloud_bridge_test LANGUAGES C CXX)
find_package(OpenSSL REQUIRED)
enable_testing()
add_executable(journal_cloud_bridge_test main.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_journal_cloud_bridge.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_cloud_drain.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_cloud_outbox.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_archive_crypto.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_archive_event.cpp
    ../../Telegram/SourceFiles/tfc/libs/sqlite/sqlite3.c)
target_include_directories(journal_cloud_bridge_test PRIVATE ../../Telegram/SourceFiles)
target_compile_features(journal_cloud_bridge_test PRIVATE cxx_std_17)
target_link_libraries(journal_cloud_bridge_test PRIVATE OpenSSL::Crypto)
if(UNIX)
    find_package(Threads REQUIRED)
    target_link_libraries(journal_cloud_bridge_test PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
endif()
if(WIN32)
    target_link_libraries(journal_cloud_bridge_test PRIVATE crypt32 ws2_32)
endif()
add_test(NAME journal_cloud_bridge COMMAND journal_cloud_bridge_test)
