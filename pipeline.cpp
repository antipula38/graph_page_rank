#include "pipeline.hpp"

namespace ooc {

// Запускает все необходимые функции для вычисления PageRank
PipelineResult run_pagerank_pipeline(const PipelineOptions& options) {
    // Проверяем пути
    if (options.input_edges.empty()) {
        fail("Не указан входной файл рёбер");
    }
    if (options.work_directory.empty()) {
        fail("Не указан рабочий каталог");
    }
    if (options.output_csv.empty()) {
        fail("Не указан итоговый CSV");
    }

    const fs::path normalized = options.work_directory / "normalized";
    const fs::path graph = options.work_directory / "graph";

    // Формируем параметры нормализации из общих параметров
    NormalizeOptions normalize_options;
    normalize_options.input_edges = options.input_edges;
    normalize_options.output_directory = normalized;
    normalize_options.vertices_file = options.vertices_file;
    normalize_options.memory_mb = options.memory_mb;
    normalize_options.merge_fan_in = options.merge_fan_in;

    // Формируем параметры блочной предобработки
    PreprocessOptions preprocess_options;
    preprocess_options.normalized_directory = normalized;
    preprocess_options.output_directory = graph;
    preprocess_options.memory_mb = options.memory_mb;
    preprocess_options.block_vertices = options.block_vertices;
    preprocess_options.chunk_edges = options.chunk_edges;
    preprocess_options.merge_fan_in = options.merge_fan_in;

    // Формируем параметры итерационного PageRank
    PageRankOptions pagerank_options;
    pagerank_options.graph_directory = graph;
    pagerank_options.output_csv = options.output_csv;
    pagerank_options.memory_mb = options.memory_mb;
    pagerank_options.threads = options.threads;
    pagerank_options.damping = options.damping;
    pagerank_options.epsilon = options.epsilon;
    pagerank_options.max_iterations = options.max_iterations;
    pagerank_options.deterministic = options.deterministic;

    PipelineResult result;
    result.normalize = normalize_graph(normalize_options);
    result.preprocess = preprocess_graph(preprocess_options);
    result.pagerank = calculate_pagerank(pagerank_options);
    return result;
}

}
