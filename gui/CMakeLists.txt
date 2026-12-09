cmake_minimum_required(VERSION 3.16)
project(side-scroll-gui LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Widgets DBus)

add_executable(side-scroll-gui main.cpp)
target_link_libraries(side-scroll-gui PRIVATE Qt6::Widgets Qt6::DBus)
