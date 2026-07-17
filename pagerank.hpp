#pragma once

#include "common.hpp"

namespace ooc {

// Параметры итерационного вычисления PageRank
struct PageRankOptions {
    // Каталог графа, созданный preprocess_graph()
    fs::path graph_directory;

    // Итоговый CSV формата vertex,rank
    fs::path output_csv;

    // Максимальный бюджет оперативной памяти в MB
    std::uint64_t memory_mb = 128;

    // Желаемое число потоков
    int threads = 4;

    // Коэффициент затухания PageRank d
    double damping = 0.85;

    // Критерий остановки по L1-норме между двумя соседними итерациями
    double epsilon = 1e-16;

    // Защита от бесконечного числа итераций
    std::uint32_t max_iterations = 1000;

    // true  -> статическое расписание
    // false -> динамическое расписание
    bool deterministic = false;
};

// Итоговая статистика PageRank
struct PageRankResult {
    // Достигнут ли критерий difference <= epsilon
    bool converged = false;

    // Сколько итераций реально было выполнено
    std::uint32_t iterations = 0;

    // L1-разница на последней итерации
    double final_difference = 0.0;

    // Контрольная сумма всех рангов (должна быть близка к 1)
    double rank_sum = 0.0;

    // Фактически использованное число потоков после проверки памяти
    int used_threads = 0;

    // Верхняя оценка рабочей памяти алгоритма
    std::uint64_t estimated_memory_bytes = 0;
};

// Вычисляет PageRank по подготовленным файлам графа
PageRankResult calculate_pagerank(const PageRankOptions& options);

}
