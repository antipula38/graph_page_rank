#pragma once

#include "common.hpp"

namespace ooc {

// Нормализация преобразует произвольные исходные int32 ID вершин в плотный диапазон 0..N-1
struct NormalizeOptions {
    // CSV-файл рёбер формата: from,to.
    fs::path input_edges;

    // Каталог, куда будут записаны dense_edges.bin,
    // dense_to_original.bin и normalize_meta.bin.
    fs::path output_directory;

    // CSV-файл со всеми вершинами
    fs::path vertices_file;

    // Максимальный бюджет памяти этапа в MB
    std::uint64_t memory_mb = 128;

    // Сколько отсортированных файлов можно объединять за один проход
    std::size_t merge_fan_in = 64;
};

// Краткая статистика, возвращаемая после нормализации
struct NormalizeResult {
    // Число уникальных вершин после объединения ID
    std::uint64_t vertex_count = 0;

    // Число строк-рёбер во входном CSV до удаления дубликатов
    std::uint64_t edge_count = 0;

    // Число непустых строк
    std::uint64_t explicit_vertex_rows = 0;
};

NormalizeResult normalize_graph(const NormalizeOptions& options);

}
