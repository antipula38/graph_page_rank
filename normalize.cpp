#include "normalize.hpp"
// Этап 1: нормализация исходных ID.

using namespace ooc;

namespace {

// Внутренняя статистика (для проверки) чтения исходных CSV
struct InputStats {
    std::uint64_t edge_count;
    std::uint64_t explicit_vertex_count;
};

// Сортировка по original собирает все появления одной вершины рядом
bool occurrence_less(const IdOccurrence& left, const IdOccurrence& right) {
    if (left.original != right.original) {
        return left.original < right.original;
    }
    if (left.edge_index != right.edge_index) {
        return left.edge_index < right.edge_index;
    }
    return left.endpoint < right.endpoint;
}

// После назначения dense ID сортируем концы обратно по edge_index
bool endpoint_less(const DenseEndpoint& left, const DenseEndpoint& right) {
    if (left.edge_index != right.edge_index) {
        return left.edge_index < right.edge_index;
    }
    return left.endpoint < right.endpoint;
}

// Каждое появление ID записывается в бинарный файл
InputStats write_occurrences(
    const fs::path& edge_csv,
    const fs::path& vertex_csv,
    const fs::path& occurrence_path) {

    std::ofstream occurrences(
        occurrence_path,
        std::ios::binary | std::ios::trunc);
    std::ifstream edges(edge_csv);

    if (!occurrences || !edges) {
        fail("Не удалось открыть входной CSV или временный файл");
    }

    std::uint64_t edge_count = 0;
    std::uint64_t line_number = 0;
    bool first_nonempty = true;
    std::string line;

    // Читаем ребра
    // Каждая корректная строка создаёт две записи IdOccurrence - для исходного и конечного ID одного ребра
    while (std::getline(edges, line)) {
        ++line_number;
        if (trim(line).empty()) {
            continue;
        }
        // Заголовок допускается только как первая непустая строка файла
        if (first_nonempty && is_edge_header(line)) {
            first_nonempty = false;
            continue;
        }
        first_nonempty = false;

        RawEdge edge{};
        if (!parse_edge(line, edge)) {
            fail(
                "Некорректная строка CSV №" +
                std::to_string(line_number) + ": " + line);
        }

        // Сохраняем два конца ребра отдельно, но с общим edge_index
        write_bin(occurrences, IdOccurrence{edge_count, edge.from, 0});
        write_bin(occurrences, IdOccurrence{edge_count, edge.to, 1});
        ++edge_count;
    }

    if (edge_count == 0) {
        fail("Во входном файле нет рёбер");
    }

    std::uint64_t explicit_vertices = 0;
    // Обрабатывает изолированные вершины
    if (!vertex_csv.empty()) {
        std::ifstream vertices(vertex_csv);
        if (!vertices) {
            fail("Не удалось открыть файл вершин: " + vertex_csv.string());
        }

        line_number = 0;
        first_nonempty = true;

        // Читает по одному ID. Создаёт IdOccurrence с endpoint=2
        while (std::getline(vertices, line)) {
            ++line_number;
        if (trim(line).empty()) {
                continue;
            }
            if (first_nonempty && is_vertex_header(line)) {
                first_nonempty = false;
                continue;
            }
            first_nonempty = false;

            std::int32_t vertex = 0;
            if (!parse_i32(line, vertex)) {
                fail(
                    "Некорректная строка файла вершин №" +
                    std::to_string(line_number) + ": " + line);
            }

            // Добавляет изолированную вершину
            write_bin(occurrences, IdOccurrence{0, vertex, 2});
            ++explicit_vertices;
        }
    }

    return {edge_count, explicit_vertices};
}

// Назначает каждому уникальному исходному ID вершины плотный внутренний ID
std::uint64_t assign_dense_ids(
    const fs::path& sorted_occurrences,
    const fs::path& dense_endpoints,
    const fs::path& reverse_mapping,
    std::uint64_t expected_endpoint_count) {

    std::ifstream input(sorted_occurrences, std::ios::binary);
    std::ofstream endpoints(
        dense_endpoints,
        std::ios::binary | std::ios::trunc);
    std::ofstream reverse(
        reverse_mapping,
        std::ios::binary | std::ios::trunc);

    if (!input || !endpoints || !reverse) {
        fail("Не удалось создать таблицы перенумерации");
    }

    bool have_vertex = false;
    std::int32_t current_original = 0;
    std::uint32_t current_dense = 0;
    std::uint64_t vertex_count = 0;
    std::uint64_t endpoint_count = 0;

    IdOccurrence occurrence{};
    while (read_bin(input, occurrence)) {
        // После сортировки все записи одной исходной вершины идут подряд
        if (!have_vertex || occurrence.original != current_original) {
            if (vertex_count > std::numeric_limits<std::uint32_t>::max()) {
                fail("Слишком много вершин для uint32_t dense ID");
            }

            current_original = occurrence.original;
            current_dense = static_cast<std::uint32_t>(vertex_count);
            write_bin(reverse, current_original);
            ++vertex_count;
            have_vertex = true;
        }

        if (occurrence.endpoint <= 1) {
            write_bin(
                endpoints,
                DenseEndpoint{
                    occurrence.edge_index,
                    current_dense,
                    occurrence.endpoint});
            ++endpoint_count;
        } else if (occurrence.endpoint != 2) {
            fail("Повреждён временный файл ID");
        }
    }

    if (endpoint_count != expected_endpoint_count) {
        fail("Количество концов рёбер не совпало с ожидаемым");
    }

    return vertex_count;
}

// Восстанавливает DenseEdge из двух соседних DenseEndpoint записей
void build_dense_edges(
    const fs::path& sorted_endpoints,
    const fs::path& dense_edges,
    std::uint64_t edge_count) {

    std::ifstream input(sorted_endpoints, std::ios::binary);
    std::ofstream output(dense_edges, std::ios::binary | std::ios::trunc);

    if (!input || !output) {
        fail("Не удалось создать dense_edges.bin");
    }

    for (std::uint64_t expected_edge = 0;
         expected_edge < edge_count;
         ++expected_edge) {

        DenseEndpoint from{};
        DenseEndpoint to{};

        if (!read_bin(input, from) || !read_bin(input, to)) {
            fail("Не хватает концов рёбер после перенумерации");
        }

        if (from.edge_index != expected_edge ||
            to.edge_index != expected_edge ||
            from.endpoint != 0 ||
            to.endpoint != 1) {
            fail("Повреждён порядок концов рёбер после сортировки");
        }

        write_bin(output, DenseEdge{from.dense, to.dense});
    }

    DenseEndpoint extra{};
    if (read_bin(input, extra)) {
        fail("После перенумерации обнаружены лишние концы рёбер");
    }
}

}

// Выполняет полный этап нормализации исходного графа
ooc::NormalizeResult ooc::normalize_graph(const NormalizeOptions& options) {
    // Блок проверки обязательных путей
    if (options.input_edges.empty() || options.output_directory.empty()) {
        fail("Не указан входной файл или выходной каталог");
    }
    // Блок проверки параметров внешней сортировки и памяти
    if (options.memory_mb < 32 ||
        options.merge_fan_in < 2 ||
        options.merge_fan_in > 128) {
        fail("Требуется memory_mb >= 32 и 2 <= merge_fan_in <= 128");
    }

    // Создаем каталог результатов
    fs::remove_all(options.output_directory);
    fs::create_directories(options.output_directory);
    const fs::path temp = options.output_directory / "tmp";
    fs::create_directories(temp);

    const fs::path occurrences = temp / "occurrences.bin";
    const fs::path sorted_occurrences = temp / "occurrences_sorted.bin";
    const fs::path dense_endpoints = temp / "dense_endpoints.bin";
    const fs::path sorted_endpoints = temp / "dense_endpoints_sorted.bin";

    // Шаг 1. Переводим текстовый ввод в бинарный поток появлений ID
    const InputStats input_stats = write_occurrences(
        options.input_edges,
        options.vertices_file,
        occurrences);

    // Шаг 2. Сортируем появления по исходным ID
    const std::uint64_t sort_memory = sort_buffer_bytes(options.memory_mb);

    external_sort_binary<IdOccurrence>(
        occurrences,
        sorted_occurrences,
        temp / "sort_occurrences",
        sort_memory,
        options.merge_fan_in,
        occurrence_less);

    // Шаг 3. Назначаем ID 0..N-1
    const std::uint64_t vertex_count = assign_dense_ids(
        sorted_occurrences,
        dense_endpoints,
        options.output_directory / "dense_to_original.bin",
        input_stats.edge_count * 2);

    // Шаг 4. Сортируем DenseEndpoint по номеру исходного ребра и по концу ребра
    external_sort_binary<DenseEndpoint>(
        dense_endpoints,
        sorted_endpoints,
        temp / "sort_endpoints",
        sort_memory,
        options.merge_fan_in,
        endpoint_less);

    // Шаг 5. СТроим плотные ориентированные рёбра
    build_dense_edges(
        sorted_endpoints,
        options.output_directory / "dense_edges.bin",
        input_stats.edge_count);

    // Проверяем, что выходные файлы содержат ожидаемое число записей
    require_file_size(
        options.output_directory / "dense_edges.bin",
        input_stats.edge_count * sizeof(DenseEdge));
    require_file_size(
        options.output_directory / "dense_to_original.bin",
        vertex_count * sizeof(std::int32_t));

    write_normalize_meta(
        options.output_directory / "normalize_meta.bin",
        NormalizeMeta{vertex_count, input_stats.edge_count});

    // Временные runs больше не нужны
    fs::remove_all(temp);

    std::cout
        << "Нормализация завершена\n"
        << "Вершин: " << vertex_count << '\n'
        << "Рёбер во входе: " << input_stats.edge_count << '\n';

    if (!options.vertices_file.empty()) {
        std::cout
            << "Строк в отдельном файле вершин: "
            << input_stats.explicit_vertex_count << '\n';
    }

    return NormalizeResult{
        vertex_count,
        input_stats.edge_count,
        input_stats.explicit_vertex_count};
}
