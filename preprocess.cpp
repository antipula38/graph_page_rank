#include "preprocess.hpp"

// Этап 2: построение блочного представления графа
using namespace ooc;

namespace {

// Сравнивает два ребра в порядке
bool sort_edge_less(const SortEdge& left, const SortEdge& right) {
    if (left.destination_block != right.destination_block) {
        return left.destination_block < right.destination_block;
    }
    if (left.source_block != right.source_block) {
        return left.source_block < right.source_block;
    }
    if (left.source_local != right.source_local) {
        return left.source_local < right.source_local;
    }
    return left.destination_local < right.destination_local;
}

// Проверяет, представляют ли две записи одно и то же ориентированное ребро
bool sort_edge_equal(const SortEdge& left, const SortEdge& right) {
    return left.source_block == right.source_block &&
           left.destination_block == right.destination_block &&
           left.source_local == right.source_local &&
           left.destination_local == right.destination_local;
}

// Потоково переводит плотные глобальные ID в координаты block, local
void create_sort_edges(
    const fs::path& normalized,
    const fs::path& output_path,
    const NormalizeMeta& meta,
    std::uint32_t block_vertices) {

    std::ifstream input(normalized / "dense_edges.bin", std::ios::binary);
    std::ofstream output(output_path, std::ios::binary | std::ios::trunc);

    if (!input || !output) {
        fail("Не удалось открыть dense_edges.bin или временный файл");
    }

    DenseEdge edge{};
    std::uint64_t count = 0;

    // Читаем по одному DenseEdge, записываем соответствующий SortEdge
    while (read_bin(input, edge)) {
        if (edge.from >= meta.vertex_count || edge.to >= meta.vertex_count) {
            fail("dense_edges.bin содержит неверный ID");
        }

        // Глобальный ID раскладывается на номер блока и локальный индекс
        write_bin(
            output,
            SortEdge{
                edge.from / block_vertices,
                edge.to / block_vertices,
                edge.from % block_vertices,
                edge.to % block_vertices});
        ++count;
    }

    if (count != meta.edge_count) {
        fail("Количество рёбер не совпадает с normalize_meta.bin");
    }
}

// Последовательно записывает индекс чанков для каждого destination блока
class RangeWriter {
public:
    RangeWriter(const fs::path& path, std::uint32_t block_count)
        : block_count_(block_count), output_(path, std::ios::binary | std::ios::trunc) {
        if (!output_) {
            fail("Не удалось создать destination_ranges.bin");
        }
    }

    // Записывает диапазон непустого блока
    void write_nonempty(
        std::uint32_t destination_block,
        std::uint64_t first_chunk,
        std::uint64_t chunk_count) {

        if (destination_block < next_block_ || chunk_count == 0) {
            fail("Некорректный порядок destination-блоков");
        }

        while (next_block_ < destination_block) {
            write_bin(output_, DestinationRange{first_chunk, 0});
            ++next_block_;
        }

        write_bin(output_, DestinationRange{first_chunk, chunk_count});
        ++next_block_;
    }

    // Дописывает диапазоны всех оставшихся пустых destination блоков
    void finish(std::uint64_t total_chunks) {
        while (next_block_ < block_count_) {
            write_bin(output_, DestinationRange{total_chunks, 0});
            ++next_block_;
        }
    }

private:
    // Показывает, диапазон какого блока должен быть записан следующим
    std::uint32_t block_count_;
    std::uint32_t next_block_ = 0;
    std::ofstream output_;
};

// Статистика после удаления дубликатов и разбиения на чанки
struct GraphBuildStats {
    std::uint64_t unique_edges;
    std::uint64_t chunk_count;
};

// В одном проходе по отсортированным рёбрам: удаляем дубликаты, 
// формируем чанки, индекс destination блоков и список исходных вершин
GraphBuildStats build_graph_files(
    const fs::path& sorted_edges,
    const fs::path& output,
    const fs::path& source_ids,
    std::uint32_t block_vertices,
    std::uint32_t chunk_edges,
    std::uint32_t block_count) {

    std::ifstream input(sorted_edges, std::ios::binary);
    std::ofstream edges(output / "edges.bin", std::ios::binary | std::ios::trunc);
    std::ofstream chunks(output / "chunks.bin", std::ios::binary | std::ios::trunc);
    std::ofstream sources(source_ids, std::ios::binary | std::ios::trunc);
    RangeWriter ranges(output / "destination_ranges.bin", block_count);

    if (!input || !edges || !chunks || !sources) {
        fail("Не удалось создать файлы графа");
    }

    std::vector<Edge> chunk_buffer;
    chunk_buffer.reserve(chunk_edges);

    std::uint64_t unique_edges = 0;
    std::uint64_t chunk_count = 0;
    std::uint64_t edge_offset = 0;

    bool have_previous = false;
    SortEdge previous{};

    bool have_pair = false;
    std::uint32_t current_source_block = 0;
    std::uint32_t current_destination_block = 0;

    std::uint64_t destination_first_chunk = 0;
    std::uint64_t destination_chunk_count = 0;

    // Записывает текущий ограниченный буфер чанка на диск
    auto flush_chunk = [&]() {
        if (chunk_buffer.empty()) {
            return;
        }

        edges.write(
            reinterpret_cast<const char*>(chunk_buffer.data()),
            static_cast<std::streamsize>(chunk_buffer.size() * sizeof(Edge)));
        if (!edges) {
            fail("Ошибка записи edges.bin");
        }

        write_bin(
            chunks,
            Chunk{
                current_source_block,
                current_destination_block,
                edge_offset,
                static_cast<std::uint32_t>(chunk_buffer.size())});

        edge_offset += chunk_buffer.size() * sizeof(Edge);
        ++chunk_count;
        ++destination_chunk_count;
        chunk_buffer.clear();
    };

    // Фиксирует диапазон чанков завершённого destination блока
    auto finish_destination = [&]() {
        if (have_pair) {
            ranges.write_nonempty(
                current_destination_block,
                destination_first_chunk,
                destination_chunk_count);
        }
    };

    SortEdge edge{};
    while (read_bin(input, edge)) {
        // Удаляем дубликаты
        if (have_previous && sort_edge_equal(edge, previous)) {
            continue;
        }
        previous = edge;
        have_previous = true;

        if (!have_pair) {
            current_source_block = edge.source_block;
            current_destination_block = edge.destination_block;
            destination_first_chunk = chunk_count;
            destination_chunk_count = 0;
            have_pair = true;
        } else {
            const bool destination_changed =
                edge.destination_block != current_destination_block;
            const bool source_changed =
                edge.source_block != current_source_block;

            // При смене E_ij завершаем текущий чанк
            if (destination_changed || source_changed) {
                flush_chunk();

                if (destination_changed) {
                    finish_destination();
                    current_destination_block = edge.destination_block;
                    destination_first_chunk = chunk_count;
                    destination_chunk_count = 0;
                }

                current_source_block = edge.source_block;
            }
        }

        if (chunk_buffer.size() == chunk_edges) {
            flush_chunk();
        }

        chunk_buffer.push_back(
            Edge{edge.source_local, edge.destination_local});

        const std::uint64_t source64 =
            static_cast<std::uint64_t>(edge.source_block) * block_vertices +
            edge.source_local;

        if (source64 > std::numeric_limits<std::uint32_t>::max()) {
            fail("Некорректный source ID после разбиения на блоки");
        }
        write_bin(sources, static_cast<std::uint32_t>(source64));
        ++unique_edges;
    }

    flush_chunk();
    finish_destination();
    ranges.finish(chunk_count);

    if (unique_edges == 0) {
        fail("После удаления дубликатов граф оказался пустым");
    }

    return {unique_edges, chunk_count};
}

// Строит плотный массив исходящих степеней размером N
void build_outdegree(
    const fs::path& sorted_source_ids,
    const fs::path& output,
    std::uint64_t vertex_count) {

    std::ifstream input(sorted_source_ids, std::ios::binary);
    std::ofstream degrees(
        output / "outdegree.bin",
        std::ios::binary | std::ios::trunc);

    if (!input || !degrees) {
        fail("Не удалось создать outdegree.bin");
    }

    std::uint64_t next_vertex = 0;
    bool have_current = false;
    std::uint32_t current_vertex = 0;
    std::uint64_t current_degree = 0;

    auto write_degree = [&](std::uint32_t vertex, std::uint64_t degree) {
        if (vertex >= vertex_count || vertex < next_vertex) {
            fail("Повреждён отсортированный список source ID");
        }

        while (next_vertex < vertex) {
            write_bin(degrees, std::uint64_t{0});
            ++next_vertex;
        }

        write_bin(degrees, degree);
        ++next_vertex;
    };

    std::uint32_t vertex = 0;
    // Группируем одинаковые source ID, получаем степень вершины
    while (read_bin(input, vertex)) {
        if (!have_current) {
            current_vertex = vertex;
            current_degree = 1;
            have_current = true;
        } else if (vertex == current_vertex) {
            ++current_degree;
        } else {
            write_degree(current_vertex, current_degree);
            current_vertex = vertex;
            current_degree = 1;
        }
    }

    if (have_current) {
        write_degree(current_vertex, current_degree);
    }

    while (next_vertex < vertex_count) {
        write_bin(degrees, std::uint64_t{0});
        ++next_vertex;
    }
}

}

// Подготавливает нормализованный граф к вычислению PageRank
ooc::PreprocessResult ooc::preprocess_graph(const PreprocessOptions& options) {
    // Проверка каталогов, параметров, данных
    if (options.normalized_directory.empty() || options.output_directory.empty()) {
        fail("Не указан входной или выходной каталог preprocess");
    }
    if (options.memory_mb < 32 ||
        options.block_vertices == 0 ||
        options.chunk_edges == 0 ||
        options.merge_fan_in < 2 ||
        options.merge_fan_in > 128) {
        fail("Некорректные параметры preprocess");
    }

    if (static_cast<std::uint64_t>(options.chunk_edges) * sizeof(Edge) >
        sort_buffer_bytes(options.memory_mb)) {
        fail("chunk_edges слишком велик для заданного бюджета памяти");
    }

    const NormalizeMeta normalized = read_normalize_meta(
        options.normalized_directory);
    require_file_size(
        options.normalized_directory / "dense_edges.bin",
        normalized.edge_count * sizeof(DenseEdge));
    require_file_size(
        options.normalized_directory / "dense_to_original.bin",
        normalized.vertex_count * sizeof(std::int32_t));

    const std::uint64_t block_count64 =
        (normalized.vertex_count + options.block_vertices - 1) /
        options.block_vertices;
    if (block_count64 == 0 ||
        block_count64 > std::numeric_limits<std::uint32_t>::max()) {
        fail("Слишком много блоков");
    }
    const auto block_count = static_cast<std::uint32_t>(block_count64);

    // Создаём выходной каталог
    fs::remove_all(options.output_directory);
    fs::create_directories(options.output_directory);
    const fs::path temp = options.output_directory / "tmp";
    fs::create_directories(temp);

    const fs::path sort_edges = temp / "sort_edges.bin";
    const fs::path sorted_edges = temp / "sort_edges_sorted.bin";
    const fs::path source_ids = temp / "source_ids.bin";
    const fs::path sorted_source_ids = temp / "source_ids_sorted.bin";

    // Шаг 1. Преобразуем рёбра в координаты блоков E_ij
    create_sort_edges(
        options.normalized_directory,
        sort_edges,
        normalized,
        options.block_vertices);

    const std::uint64_t sort_memory = sort_buffer_bytes(options.memory_mb);

    // Шаг 2. Внешне сортируем рёбра по destination, source блокам
    external_sort_binary<SortEdge>(
        sort_edges,
        sorted_edges,
        temp / "sort_graph_edges",
        sort_memory,
        options.merge_fan_in,
        sort_edge_less);

    // Шаг 3. Удаляем дубликаты и формируем чанки
    const GraphBuildStats stats = build_graph_files(
        sorted_edges,
        options.output_directory,
        source_ids,
        options.block_vertices,
        options.chunk_edges,
        block_count);

    // Шаг 4. Сортируем source ID уникальных рёбер
    external_sort_binary<std::uint32_t>(
        source_ids,
        sorted_source_ids,
        temp / "sort_source_ids",
        sort_memory,
        options.merge_fan_in,
        std::less<std::uint32_t>{});

    // Шаг 5. Подсчитываем степень вершин
    build_outdegree(
        sorted_source_ids,
        options.output_directory,
        normalized.vertex_count);

    // Сохраняем отображение dense -> original
    fs::copy_file(
        options.normalized_directory / "dense_to_original.bin",
        options.output_directory / "dense_to_original.bin",
        fs::copy_options::overwrite_existing);

    // Проверка созданных файлов
    require_file_size(
        options.output_directory / "edges.bin",
        stats.unique_edges * sizeof(Edge));
    require_file_size(
        options.output_directory / "chunks.bin",
        stats.chunk_count * sizeof(Chunk));
    require_file_size(
        options.output_directory / "destination_ranges.bin",
        block_count * sizeof(DestinationRange));
    require_file_size(
        options.output_directory / "outdegree.bin",
        normalized.vertex_count * sizeof(std::uint64_t));

    write_graph_meta(
        options.output_directory / "graph_meta.bin",
        GraphMeta{
            options.block_vertices,
            options.chunk_edges,
            block_count,
            normalized.vertex_count,
            stats.unique_edges,
            stats.chunk_count});

    // Удаляем временные runs
    fs::remove_all(temp);

    const std::uint64_t removed_duplicates =
        normalized.edge_count - stats.unique_edges;

    std::cout
        << "Предобработка завершена\n"
        << "Уникальных рёбер: " << stats.unique_edges << '\n'
        << "Удалено дубликатов: " << removed_duplicates << '\n'
        << "Блоков: " << block_count << '\n'
        << "Чанков: " << stats.chunk_count << '\n';

    return PreprocessResult{
        stats.unique_edges,
        removed_duplicates,
        block_count,
        stats.chunk_count};
}
