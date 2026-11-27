cmake_minimum_required(VERSION 3.16)
project(archive_crypto_test LANGUAGES CXX)
find_package(OpenSSL REQUIRED)
enable_testing()
add_executable(archive_crypto_test
    main.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_archive_crypto.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_archive_event.cpp)
target_include_directories(archive_crypto_test PRIVATE ../../Telegram/SourceFiles)
target_compile_features(archive_crypto_test PRIVATE cxx_std_17)
target_link_libraries(archive_crypto_test PRIVATE OpenSSL::Crypto)
if(WIN32)
    target_link_libraries(archive_crypto_test PRIVATE crypt32 ws2_32)
endif()
add_test(NAME archive_crypto COMMAND archive_crypto_test)
