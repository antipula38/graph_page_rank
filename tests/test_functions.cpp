#include "pipeline.hpp"

#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#include <unistd.h>

namespace {

namespace fs = std::filesystem;

// Проверяет условие теста
void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

// Читает итоговый CSV и возвращает отображение исходный ID -> rank
std::map<std::int32_t, double> read_ranks(const fs::path& path) {
    std::ifstream input(path);
    require(static_cast<bool>(input), "Не удалось открыть результат PageRank");

    std::string line;
    std::getline(input, line);

    std::map<std::int32_t, double> ranks;
    while (std::getline(input, line)) {
        const std::size_t comma = line.find(',');
        require(comma != std::string::npos, "Некорректная строка результата");

        const auto vertex = static_cast<std::int32_t>(
            std::stoll(line.substr(0, comma)));
        const double rank = std::stod(line.substr(comma + 1));
        ranks[vertex] = rank;
    }
    return ranks;
}

// Считает эталонный PageRank полностью в памяти
std::map<std::int32_t, double> reference_pagerank(
    const std::vector<std::int32_t>& vertices,
    const std::vector<std::pair<std::int32_t, std::int32_t>>& edges,
    double damping = 0.85) {

    std::map<std::int32_t, std::size_t> index;
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        index[vertices[i]] = i;
    }

    std::vector<std::uint64_t> outdegree(vertices.size(), 0);
    for (const auto& [source, destination] : edges) {
        (void)destination;
        ++outdegree[index.at(source)];
    }

    std::vector<double> rank(vertices.size(), 1.0 / vertices.size());

    // Выполняем итерации до очень строгой сходимости эталонного решения
    for (std::size_t iteration = 0; iteration < 10000; ++iteration) {
        double dangling = 0.0;
        for (std::size_t i = 0; i < vertices.size(); ++i) {
            if (outdegree[i] == 0) {
                dangling += rank[i];
            }
        }

        std::vector<double> next(
            vertices.size(),
            (1.0 - damping) / vertices.size() +
                damping * dangling / vertices.size());

        for (const auto& [source, destination] : edges) {
            next[index.at(destination)] +=
                damping * rank[index.at(source)] /
                static_cast<double>(outdegree[index.at(source)]);
        }

        double difference = 0.0;
        for (std::size_t i = 0; i < rank.size(); ++i) {
            difference += std::abs(next[i] - rank[i]);
        }

        rank = std::move(next);
        if (difference <= 1e-14) {
            break;
        }
    }

    std::map<std::int32_t, double> result;
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        result[vertices[i]] = rank[i];
    }
    return result;
}

// Проверяет отрицательные и разреженные ID, дубликат, dangling-вершины,
// изолированную вершину и совпадение с эталонным PageRank
void test_small_graph(const fs::path& root) {
    const fs::path edges = root / "edges.csv";
    const fs::path vertices = root / "vertices.csv";
    const fs::path work = root / "small_work";
    const fs::path output = root / "small_rank.csv";

    // Блок подготовки CSV рёбер тестового графа
    {
        std::ofstream file(edges);
        file
            << "from,to\n"
            << "-7,100\n"
            << "-7,5000\n"
            << "100,5000\n"
            << "42,5000\n"
            << "5000,-7\n"
            << "777,5000\n"
            << "777,5000\n";
    }
    {
        std::ofstream file(vertices);
        file << "vertex\n9999\n";
    }
    ooc::PipelineOptions options;
    options.input_edges = edges;
    options.vertices_file = vertices;
    options.work_directory = work;
    options.output_csv = output;
    options.memory_mb = 32;
    options.merge_fan_in = 4;
    options.block_vertices = 2;
    options.chunk_edges = 2;
    options.threads = 4;
    options.epsilon = 1e-12;
    options.max_iterations = 300;
    options.deterministic = true;

    const ooc::PipelineResult pipeline =
        ooc::run_pagerank_pipeline(options);

    require(pipeline.normalize.vertex_count == 6, "Неверное число вершин");
    require(pipeline.preprocess.unique_edge_count == 6, "Дубликат не удалён");
    require(pipeline.preprocess.removed_duplicate_count == 1, "Неверное число дубликатов");
    require(pipeline.pagerank.converged, "PageRank не сошёлся");

    const std::vector<std::int32_t> vertex_list = {
        -7, 42, 100, 777, 5000, 9999};
    const std::vector<std::pair<std::int32_t, std::int32_t>> unique_edges = {
        {-7, 100},
        {-7, 5000},
        {100, 5000},
        {42, 5000},
        {5000, -7},
        {777, 5000}};

    const auto expected = reference_pagerank(vertex_list, unique_edges);
    const auto actual = read_ranks(output);

    require(actual.size() == vertex_list.size(), "В результате потеряны вершины");

    double sum = 0.0;
    double maximum_error = 0.0;
    // Сравниваем значение каждой вершины и проверяем сумму
    for (const std::int32_t vertex : vertex_list) {
        sum += actual.at(vertex);
        maximum_error = std::max(
            maximum_error,
            std::abs(actual.at(vertex) - expected.at(vertex)));
    }

    require(std::abs(sum - 1.0) < 1e-10, "Сумма PageRank не равна 1");
    require(maximum_error < 1e-10, "PageRank не совпал с эталоном");
}

void test_hypernode(const fs::path& root) {
    constexpr std::int32_t hub = -2000000000;
    constexpr std::int32_t leaf_count = 20000;

    const fs::path edges = root / "hyper_edges.csv";
    const fs::path normalized = root / "hyper_normalized";
    const fs::path graph = root / "hyper_graph";
    const fs::path output = root / "hyper_rank.csv";

    // Блок подготовки CSV рёбер тестового графа
    {
        std::ofstream file(edges);
        file << "from,to\n";
        for (std::int32_t leaf = 1; leaf <= leaf_count; ++leaf) {
            file << hub << ',' << leaf << '\n';
            file << leaf << ',' << hub << '\n';
        }
    }

    ooc::NormalizeOptions normalize;
    normalize.input_edges = edges;
    normalize.output_directory = normalized;
    normalize.memory_mb = 32;
    normalize.merge_fan_in = 4;
    ooc::normalize_graph(normalize);

    ooc::PreprocessOptions preprocess;
    preprocess.normalized_directory = normalized;
    preprocess.output_directory = graph;
    preprocess.memory_mb = 32;
    preprocess.block_vertices = 1024;
    preprocess.chunk_edges = 256;
    preprocess.merge_fan_in = 4;
    const ooc::PreprocessResult graph_result =
        ooc::preprocess_graph(preprocess);

    require(
        graph_result.chunk_count >=
            static_cast<std::uint64_t>(2 * ((leaf_count + 255) / 256)),
        "Гиперузел не был разделён на достаточное число чанков");

    ooc::PageRankOptions pagerank;
    pagerank.graph_directory = graph;
    pagerank.output_csv = output;
    pagerank.memory_mb = 32;
    pagerank.threads = 4;
    pagerank.epsilon = 1e-10;
    pagerank.max_iterations = 200;
    const ooc::PageRankResult rank_result =
        ooc::calculate_pagerank(pagerank);

    require(rank_result.converged, "PageRank гиперузлового графа не сошёлся");

    const auto ranks = read_ranks(output);
    require(ranks.size() == static_cast<std::size_t>(leaf_count + 1),
            "Неверное число вершин гиперузлового графа");

    double sum = 0.0;
    std::int32_t best_vertex = 0;
    double best_rank = -1.0;
    // Блок проверки нормировки и поиска вершины с максимальным рангом
    for (const auto& [vertex, rank] : ranks) {
        sum += rank;
        if (rank > best_rank) {
            best_rank = rank;
            best_vertex = vertex;
        }
    }

    require(std::abs(sum - 1.0) < 1e-9, "Сумма rank гиперузла не равна 1");
    require(best_vertex == hub, "Гиперузел не получил максимальный PageRank");
}

}

// Запускает все автоматические тесты
int main() {
    const fs::path root = fs::temp_directory_path() /
        ("ooc_pagerank_functions_test_" + std::to_string(::getpid()));

    try {
        fs::remove_all(root);
        fs::create_directories(root);

        test_small_graph(root);
        test_hypernode(root);

        fs::remove_all(root);
        std::cout << "Все тесты функций пройдены\n";
        return 0;
    } catch (const std::exception& error) {
        fs::remove_all(root);
        std::cerr << "Ошибка теста: " << error.what() << '\n';
        return 1;
    }
}
