cmake_minimum_required(VERSION 3.16)
project(cloud_outbox_test LANGUAGES C CXX)
enable_testing()
add_executable(cloud_outbox_test
    main.cpp
    ../../Telegram/SourceFiles/tfc/features/sync/teleforge_cloud_outbox.cpp
    ../../Telegram/SourceFiles/tfc/libs/sqlite/sqlite3.c)
target_include_directories(cloud_outbox_test PRIVATE ../../Telegram/SourceFiles)
target_compile_features(cloud_outbox_test PRIVATE cxx_std_17)
if(UNIX)
    find_package(Threads REQUIRED)
    target_link_libraries(cloud_outbox_test PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
endif()
add_test(NAME cloud_outbox COMMAND cloud_outbox_test)
