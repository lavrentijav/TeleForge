cmake_minimum_required(VERSION 3.16)
project(archive_recovery_test LANGUAGES C CXX)
find_package(OpenSSL REQUIRED)
enable_testing()
add_executable(archive_recovery_test
    main.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_archive_event.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_archive_recovery.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_archive_recovery_crypto.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_archive_crypto.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_profile_archive.cpp
    ../../Telegram/SourceFiles/tfc/libs/sqlite/sqlite3.c
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_archive_recovery_sqlite.cpp)
target_include_directories(archive_recovery_test PRIVATE ../../Telegram/SourceFiles)
target_compile_features(archive_recovery_test PRIVATE cxx_std_17)
target_link_libraries(archive_recovery_test PRIVATE OpenSSL::Crypto ${CMAKE_DL_LIBS})
find_package(Threads REQUIRED)
target_link_libraries(archive_recovery_test PRIVATE Threads::Threads)
if(WIN32)
    target_link_libraries(archive_recovery_test PRIVATE crypt32 ws2_32)
endif()
add_test(NAME archive_recovery COMMAND archive_recovery_test)
