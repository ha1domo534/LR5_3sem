cmake_minimum_required(VERSION 3.20)
project(lr5_translator CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
add_compile_options(-Wall -Wextra -Wpedantic)

find_package(CURL REQUIRED)
find_package(Threads REQUIRED)

add_library(lr5 src/translator.cpp src/decorators.cpp src/document.cpp)
target_include_directories(lr5 PUBLIC include)
target_link_libraries(lr5 PUBLIC CURL::libcurl)

add_executable(translator apps/translator_app.cpp)
target_link_libraries(translator PRIVATE lr5)

option(LR5_TESTS "Собирать тесты (GoogleTest)" ON)
if(LR5_TESTS)
  include(FetchContent)
  FetchContent_Declare(googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)
  enable_testing()
  add_executable(lr5_tests tests/lr5_tests.cpp)
  target_link_libraries(lr5_tests PRIVATE lr5 GTest::gtest_main Threads::Threads)
  include(GoogleTest)
  gtest_discover_tests(lr5_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
endif()
