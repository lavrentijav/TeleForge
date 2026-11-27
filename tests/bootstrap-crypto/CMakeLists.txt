cmake_minimum_required(VERSION 3.16)
project(bootstrap_crypto_test LANGUAGES CXX)
find_package(OpenSSL REQUIRED)
enable_testing()
add_executable(bootstrap_crypto_test
    main.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_bootstrap_crypto.cpp)
target_include_directories(bootstrap_crypto_test PRIVATE ../../Telegram/SourceFiles)
target_compile_features(bootstrap_crypto_test PRIVATE cxx_std_17)
target_link_libraries(bootstrap_crypto_test PRIVATE OpenSSL::Crypto)
add_test(NAME bootstrap_crypto COMMAND bootstrap_crypto_test)
