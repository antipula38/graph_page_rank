#include "pipeline.hpp"

#include <iostream>


int main() {
    try {
        ooc::PipelineOptions options;

        // 1. Входные и выходные пути
        
        options.input_edges = "edges.csv";

        // Пустой путь означает, что все вершины берутся только из рёбер.
        options.vertices_file = ooc::fs::path{};

        // Здесь будут созданы подкаталоги normalized и graph
        options.work_directory = "ooc_work";

        // Итоговая таблица с исходными ID и PageRank.
        options.output_csv = "pagerank.csv";

        // 2. Ограничение памяти

        options.memory_mb = 128;

        //  3. Внешняя сортировка и разбиение графа

        // Максимальное число временных runs
        options.merge_fan_in = 64;

        // Размер блока вершин
        options.block_vertices = 65536;

        // Максимальный размер чанка
        options.chunk_edges = 16384;

        // 4. Параметры PageRank.

        // Желаемое число потоков
        // При недостатке памяти автоматически уменьшится это значение
        options.threads = 4;

        // Стандартный коэффициент затухания
        options.damping = 0.85;

        // Итерации прекращаются, когда сумма абсолютных изменений
        // рангов становится не больше epsilon или произведено max_iterations итераций
        options.epsilon = 1e-16;
        options.max_iterations = 1000;

        // false включает динамическое распределение чанков
        // true делает статическое расписание
        options.deterministic = false;

        // Один вызов запускает нормализацию, подготовку и PageRank
        const ooc::PipelineResult result =
            ooc::run_pagerank_pipeline(options);

        // Выводим компактную сводку
        std::cout
            << "\nВесь алгоритм завершён\n"
            << "Вершин: " << result.normalize.vertex_count << '\n'
            << "Уникальных рёбер: "
            << result.preprocess.unique_edge_count << '\n'
            << "Итераций PageRank: "
            << result.pagerank.iterations << '\n';

        // Код 0 означает сходимость. Код 2 сообщает, что программа
        // корректно выполнила max_iterations, но epsilon не достигнут
        return result.pagerank.converged ? 0 : 2;

    // Блок централизованной обработки ошибок всех трёх этапов
    } catch (const std::exception& error) {
        std::cerr << "Ошибка: " << error.what() << '\n';
        return 1;
    }
}
