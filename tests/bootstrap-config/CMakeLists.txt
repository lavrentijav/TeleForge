cmake_minimum_required(VERSION 3.16)
project(bootstrap_config_test LANGUAGES CXX)
find_package(OpenSSL REQUIRED)
enable_testing()
add_executable(bootstrap_config_test
    main.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_bootstrap_config.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_bootstrap_crypto.cpp)
target_include_directories(bootstrap_config_test PRIVATE ../../Telegram/SourceFiles)
target_compile_features(bootstrap_config_test PRIVATE cxx_std_17)
target_link_libraries(bootstrap_config_test PRIVATE OpenSSL::Crypto)
if(WIN32)
    target_link_libraries(bootstrap_config_test PRIVATE crypt32 ws2_32)
endif()
add_test(NAME bootstrap_config COMMAND bootstrap_config_test)
add_executable(bootstrap_note_test note.cpp)
target_include_directories(bootstrap_note_test PRIVATE ../../Telegram/SourceFiles)
target_compile_features(bootstrap_note_test PRIVATE cxx_std_17)
add_test(NAME bootstrap_note COMMAND bootstrap_note_test)
