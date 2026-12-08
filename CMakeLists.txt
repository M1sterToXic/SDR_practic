cmake_minimum_required(VERSION 3.16)
project(PlutoSDR C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

option(BUILD_GUI "Сборка визуального приёмника ImGui/ImPlot (rx_gui)" ON)

# Основные зависимости
find_package(SoapySDR REQUIRED)
find_package(Threads REQUIRED)

# Исполняемые файлы передатчика и консольного приёмника
add_executable(tx src/tx.cpp)
target_link_libraries(tx PRIVATE ${SoapySDR_LIBRARIES} Threads::Threads)

add_executable(rx src/rx.cpp)
target_link_libraries(rx PRIVATE ${SoapySDR_LIBRARIES} Threads::Threads)

# Визуальный интерфейс приёмника (Dear ImGui + ImPlot + SDL2 + OpenGL3)
if(BUILD_GUI)
    find_package(SDL2 REQUIRED)
    find_package(OpenGL REQUIRED)

    include(FetchContent)

    FetchContent_Declare(
        imgui
        GIT_REPOSITORY https://github.com/ocornut/imgui.git
        GIT_TAG        v1.91.5
        GIT_SHALLOW    TRUE
    )
    FetchContent_Declare(
        implot
        GIT_REPOSITORY https://github.com/epezent/implot.git
        GIT_TAG        v0.16
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(imgui implot)

    add_library(imgui_implot STATIC
        ${imgui_SOURCE_DIR}/imgui.cpp
        ${imgui_SOURCE_DIR}/imgui_draw.cpp
        ${imgui_SOURCE_DIR}/imgui_tables.cpp
        ${imgui_SOURCE_DIR}/imgui_widgets.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl2.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp
        ${implot_SOURCE_DIR}/implot.cpp
        ${implot_SOURCE_DIR}/implot_items.cpp
    )
    target_include_directories(imgui_implot PUBLIC
        ${imgui_SOURCE_DIR}
        ${imgui_SOURCE_DIR}/backends
        ${implot_SOURCE_DIR}
        ${SDL2_INCLUDE_DIRS}
    )
    target_link_libraries(imgui_implot PUBLIC ${SDL2_LIBRARIES} OpenGL::GL)

    add_executable(rx_gui src/rx_gui.cpp)
    target_link_libraries(rx_gui PRIVATE
        ${SoapySDR_LIBRARIES}
        imgui_implot
        Threads::Threads
    )
endif()
