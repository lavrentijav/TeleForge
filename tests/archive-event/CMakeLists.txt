cmake_minimum_required(VERSION 3.16)
project(archive_event_test LANGUAGES CXX)
enable_testing()
add_executable(archive_event_test
    main.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_archive_event.cpp)
target_include_directories(archive_event_test PRIVATE ../../Telegram/SourceFiles)
target_compile_features(archive_event_test PRIVATE cxx_std_17)
add_test(NAME archive_event COMMAND archive_event_test)
add_executable(archive_batch_test
    batch.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_archive_event.cpp)
target_include_directories(archive_batch_test PRIVATE ../../Telegram/SourceFiles)
target_compile_features(archive_batch_test PRIVATE cxx_std_17)
add_test(NAME archive_batch COMMAND archive_batch_test)
