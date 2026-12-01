cmake_minimum_required(VERSION 3.16)
project(PlutoSDR C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_BUILD_TYPE Debug)

# Ищем библиотеку SoapySDR
find_package(SoapySDR REQUIRED)

# Добавляем исполняемые файлы передатчика и приёмника
add_executable(tx src/tx.cpp)
target_link_libraries(tx ${SoapySDR_LIBRARIES})

add_executable(rx src/rx.cpp)
target_link_libraries(rx ${SoapySDR_LIBRARIES})
