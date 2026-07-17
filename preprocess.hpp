#pragma once
#include "common.hpp"

namespace ooc {

// Параметры подготовки нормализованного графа к PageRank
struct PreprocessOptions {
    // Каталог, созданный normalize_graph()
    fs::path normalized_directory;

    // Каталог, куда будут записаны файлы блочного графа
    fs::path output_directory;

    // Максимальный бюджет памяти этапа в MB
    std::uint64_t memory_mb = 128;

    // Максимальное число вершин в одном блоке
    std::uint32_t block_vertices = 65536;

    // Максимальное число рёбер в одном чанке
    std::uint32_t chunk_edges = 16384;

    // Максимальное число сортировочных runs, объединяемых за один проход
    std::size_t merge_fan_in = 64;
};

// Статистика сформированного графа
struct PreprocessResult {
    // Число рёбер после удаления повторяющихся пар (from, to)
    std::uint64_t unique_edge_count = 0;

    // Сколько дубликатов было исключено.
    std::uint64_t removed_duplicate_count = 0;

    // Число блоков вершин
    std::uint32_t block_count = 0;

    // Общее число чанков рёбер
    std::uint64_t chunk_count = 0;
};

PreprocessResult preprocess_graph(const PreprocessOptions& options);

}
