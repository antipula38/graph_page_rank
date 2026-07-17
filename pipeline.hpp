#pragma once

#include "normalize.hpp"
#include "pagerank.hpp"
#include "preprocess.hpp"

namespace ooc {

// Общие параметры пайплайна
struct PipelineOptions {
    // Исходный CSV рёбер from,to.
    fs::path input_edges;

    // Необязательный CSV всех вершин
    fs::path vertices_file;

    // Рабочий каталог для нормализованного и подготовленного графа
    fs::path work_directory = "ooc_work";

    // Итоговый CSV PageRank.
    fs::path output_csv = "pagerank.csv";

    // Общий лимит памяти для каждого этапа
    std::uint64_t memory_mb = 128;

    // Параметры внешней сортировки и блочного представления
    std::size_t merge_fan_in = 64;
    std::uint32_t block_vertices = 65536;
    std::uint32_t chunk_edges = 16384;

    // Параметры PageRank
    int threads = 4;
    double damping = 0.85;
    double epsilon = 1e-16;
    std::uint32_t max_iterations = 1000;
    bool deterministic = false;
};

// Результаты всех трёх этапов
struct PipelineResult {
    NormalizeResult normalize;
    PreprocessResult preprocess;
    PageRankResult pagerank;
};

// Запускает весь алгоритм одной функцией
PipelineResult run_pagerank_pipeline(const PipelineOptions& options);

}
