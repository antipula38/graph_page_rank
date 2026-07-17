# Минимальная версия CMake, необходимая для используемых команд проекта.
cmake_minimum_required(VERSION 3.16)

# Объявляем C++-проект с именем ooc_pagerank.
project(ooc_pagerank LANGUAGES CXX)

# Блок настройки языка: используем стандарт C++17 без нестандартных расширений.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Находим OpenMP, который используется для многопоточного PageRank.
find_package(OpenMP REQUIRED)

# Библиотека содержит всю алгоритмическую логику трёх этапов.
# main.cpp не входит в библиотеку, поэтому функции можно использовать
# отдельно в тестах или в другом C++-приложении.
add_library(ooc_pagerank_lib
    normalize.cpp
    preprocess.cpp
    pagerank.cpp
    pipeline.cpp)

# Блок параметров компиляции основной библиотеки:
# -O3 включает оптимизацию, остальные флаги показывают подозрительный код.
target_compile_options(
    ooc_pagerank_lib
    PRIVATE -O3 -Wall -Wextra -Wpedantic)

# Подключаем OpenMP к библиотеке. PUBLIC означает, что зависимость
# автоматически передаётся программам, использующим ooc_pagerank_lib.
target_link_libraries(
    ooc_pagerank_lib
    PUBLIC OpenMP::OpenMP_CXX)

# Разрешаем подключать заголовки проекта через обычные include,
# например: #include "pipeline.hpp".
target_include_directories(
    ooc_pagerank_lib
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# Демонстрационная программа использует единственный main.cpp
# и запускает весь конвейер через run_pagerank_pipeline().
add_executable(ooc_pagerank main.cpp)

# Блок параметров компиляции демонстрационной программы.
target_compile_options(
    ooc_pagerank
    PRIVATE -O3 -Wall -Wextra -Wpedantic)

# Связываем демонстрационную программу с библиотекой алгоритма.
target_link_libraries(
    ooc_pagerank
    PRIVATE ooc_pagerank_lib)

# Включаем поддержку CTest для автоматической проверки проекта.
enable_testing()

# Отдельная тестовая программа вызывает функции библиотеки напрямую.
add_executable(ooc_pagerank_tests tests/test_functions.cpp)

# Для тестов достаточно оптимизации -O2; предупреждения остаются строгими.
target_compile_options(
    ooc_pagerank_tests
    PRIVATE -O2 -Wall -Wextra -Wpedantic)

# Тестовая программа использует ту же библиотеку, что и основная программа.
target_link_libraries(
    ooc_pagerank_tests
    PRIVATE ooc_pagerank_lib)

# Регистрируем тест: команда ctest запустит ooc_pagerank_tests.
add_test(NAME pipeline_functions COMMAND ooc_pagerank_tests)
