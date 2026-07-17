#include "pagerank.hpp"
#include <atomic>
#include <cmath>
#include <iomanip>
#include <omp.h>

using namespace ooc;

// Этап 3: вычисление PageRank
namespace {

// План использования оперативной памят
struct MemoryPlan {
    int threads;
    std::uint64_t estimated_bytes;
};

// Оценивает рабочую память и выбирает максимально допустимое число потоков
MemoryPlan choose_memory_plan(
    int requested_threads,
    std::uint64_t memory_mb,
    const GraphMeta& meta) {

    const std::uint64_t budget = mib(memory_mb);
    const std::uint64_t reserve = mib(16);
    const std::uint64_t block = meta.block_vertices;
    const std::uint64_t chunk = meta.chunk_edges;

    // Первый проход одновременно держит блок rank, outdegree, contribution
    const std::uint64_t contribution_pass = 24ULL * block;

    for (int threads = requested_threads; threads >= 1; --threads) {
        // Второй проход: current/next блоки, для каждого потока 
        // partial, source block, edge buffer + небольшой резерв
        const std::uint64_t destination_pass =
            16ULL * block +
            static_cast<std::uint64_t>(threads) *
                (16ULL * block + sizeof(Edge) * chunk + mib(1)) +
            static_cast<std::uint64_t>(threads) * 4 * sizeof(Chunk);

        const std::uint64_t estimate =
            reserve + std::max(contribution_pass, destination_pass);

        if (estimate <= budget) {
            return {threads, estimate};
        }
    }

    fail(
        "Даже один поток не помещается в бюджет. "
        "Уменьшите block-vertices или chunk-edges");
}

// Создаёт файл и заполняет каждую вершину значением 1/N
void create_rank_file(
    const fs::path& path,
    std::uint64_t vertex_count,
    std::uint32_t block_vertices) {

    const int fd = open_fd(path, O_CREAT | O_TRUNC | O_RDWR);
    resize_file(fd, vertex_count * sizeof(double));

    std::vector<double> block(
        block_vertices,
        1.0 / static_cast<double>(vertex_count));

    // Последовательно рассматриваем вершины блоками
    for (std::uint64_t begin = 0;
         begin < vertex_count;
         begin += block_vertices) {

        const std::size_t count = static_cast<std::size_t>(
            std::min<std::uint64_t>(
                block_vertices,
                vertex_count - begin));

        pwrite_all(
            fd,
            block.data(),
            count * sizeof(double),
            begin * sizeof(double));
    }

    ::close(fd);
}

// Создаёт файл заданного размера для записи double
void create_empty_double_file(
    const fs::path& path,
    std::uint64_t vertex_count) {

    const int fd = open_fd(path, O_CREAT | O_TRUNC | O_RDWR);
    resize_file(fd, vertex_count * sizeof(double));
    ::close(fd);
}

// Вычисляет вклад каждой вершины в её исходящие рёбра
double build_contributions(
    const GraphMeta& meta,
    double damping,
    int threads,
    int rank_fd,
    int degree_fd,
    int contribution_fd) {

    std::vector<double> rank(meta.block_vertices);
    std::vector<double> contribution(meta.block_vertices);
    std::vector<std::uint64_t> degree(meta.block_vertices);

    double dangling_mass = 0.0;

    for (std::uint64_t begin = 0;
         begin < meta.vertex_count;
         begin += meta.block_vertices) {

        const std::size_t count = static_cast<std::size_t>(
            std::min<std::uint64_t>(
                meta.block_vertices,
                meta.vertex_count - begin));

        if (!pread_all(
                rank_fd,
                rank.data(),
                count * sizeof(double),
                begin * sizeof(double)) ||
            !pread_all(
                degree_fd,
                degree.data(),
                count * sizeof(std::uint64_t),
                begin * sizeof(std::uint64_t))) {
            fail("Ошибка чтения rank или outdegree");
        }

        double block_dangling = 0.0;

        // Элементы блока независимы, можно параллелить
#pragma omp parallel for num_threads(threads) schedule(static) reduction(+ : block_dangling)
        for (std::int64_t index = 0;
             index < static_cast<std::int64_t>(count);
             ++index) {

            const std::size_t local = static_cast<std::size_t>(index);

            if (degree[local] == 0) {
                block_dangling += rank[local];
                contribution[local] = 0.0;
            } else {
                contribution[local] =
                    damping * rank[local] /
                    static_cast<double>(degree[local]);
            }
        }

        dangling_mass += block_dangling;

        pwrite_all(
            contribution_fd,
            contribution.data(),
            count * sizeof(double),
            begin * sizeof(double));
    }

    return dangling_mass;
}

// Контрольные значения одной итерации
struct IterationResult {
    double difference;
    double sum;
};

// Выполняет одну итерацию PageRank по всем destination блокам
IterationResult run_iteration(
    const GraphMeta& meta,
    double damping,
    int threads,
    int edges_fd,
    int chunks_fd,
    int ranges_fd,
    int degree_fd,
    int current_fd,
    int next_fd,
    int contribution_fd) {

    const double dangling_mass = build_contributions(
        meta,
        damping,
        threads,
        current_fd,
        degree_fd,
        contribution_fd);

    const double base =
        (1.0 - damping) / static_cast<double>(meta.vertex_count) +
        damping * dangling_mass / static_cast<double>(meta.vertex_count);

    // Читаем описатели чанков частями
    const std::size_t descriptor_batch =
        static_cast<std::size_t>(threads) * 4;

    std::vector<Chunk> descriptors(descriptor_batch);
    std::vector<double> partial(
        static_cast<std::size_t>(threads) * meta.block_vertices);
    std::vector<double> source_blocks(
        static_cast<std::size_t>(threads) * meta.block_vertices);
    std::vector<Edge> edge_buffers(
        static_cast<std::size_t>(threads) * meta.chunk_edges);
    std::vector<double> current_block(meta.block_vertices);
    std::vector<double> next_block(meta.block_vertices);

    double total_difference = 0.0;
    double total_sum = 0.0;

    // В RAM одновременно находится только один destination блок
    for (std::uint32_t destination_block = 0;
         destination_block < meta.block_count;
         ++destination_block) {

        const std::uint64_t destination_begin =
            static_cast<std::uint64_t>(destination_block) *
            meta.block_vertices;

        const std::size_t destination_size = static_cast<std::size_t>(
            std::min<std::uint64_t>(
                meta.block_vertices,
                meta.vertex_count - destination_begin));

        std::fill(
            partial.begin(),
            partial.begin() +
                static_cast<std::size_t>(threads) * destination_size,
            0.0);

        DestinationRange range{};
        if (!pread_all(
                ranges_fd,
                &range,
                sizeof(range),
                static_cast<std::uint64_t>(destination_block) * sizeof(range))) {
            fail("Ошибка чтения destination_ranges.bin");
        }

        if (range.first_chunk + range.chunk_count > meta.chunk_count) {
            fail("Повреждён диапазон чанков");
        }

        // Обрабатываем диапазон чанков пакетами descriptor_batch.
        for (std::uint64_t processed = 0;
             processed < range.chunk_count;
             processed += descriptor_batch) {

            const std::size_t descriptor_count = static_cast<std::size_t>(
                std::min<std::uint64_t>(
                    descriptor_batch,
                    range.chunk_count - processed));

            const std::uint64_t descriptor_offset =
                (range.first_chunk + processed) * sizeof(Chunk);

            if (!pread_all(
                    chunks_fd,
                    descriptors.data(),
                    descriptor_count * sizeof(Chunk),
                    descriptor_offset)) {
                fail("Ошибка чтения chunks.bin");
            }

            std::atomic<bool> failed{false};

#pragma omp parallel for num_threads(threads) schedule(runtime)
            for (std::int64_t descriptor_index = 0;
                 descriptor_index < static_cast<std::int64_t>(descriptor_count);
                 ++descriptor_index) {

                if (failed.load(std::memory_order_relaxed)) {
                    continue;
                }

                const int thread = omp_get_thread_num();
                const Chunk& chunk =
                    descriptors[static_cast<std::size_t>(descriptor_index)];

                if (chunk.destination_block != destination_block ||
                    chunk.source_block >= meta.block_count ||
                    chunk.edge_count == 0 ||
                    chunk.edge_count > meta.chunk_edges) {
                    failed.store(true, std::memory_order_relaxed);
                    continue;
                }

                const std::uint64_t source_begin =
                    static_cast<std::uint64_t>(chunk.source_block) *
                    meta.block_vertices;

                const std::size_t source_size = static_cast<std::size_t>(
                    std::min<std::uint64_t>(
                        meta.block_vertices,
                        meta.vertex_count - source_begin));

                double* local_sum =
                    partial.data() +
                    static_cast<std::size_t>(thread) * destination_size;

                double* source_block =
                    source_blocks.data() +
                    static_cast<std::size_t>(thread) * meta.block_vertices;

                Edge* edge_buffer =
                    edge_buffers.data() +
                    static_cast<std::size_t>(thread) * meta.chunk_edges;

                // Для чанка читается только нужный source блок contributions
                // и соответствующий последовательный участок edges.bin
                if (!pread_all(
                        contribution_fd,
                        source_block,
                        source_size * sizeof(double),
                        source_begin * sizeof(double)) ||
                    !pread_all(
                        edges_fd,
                        edge_buffer,
                        chunk.edge_count * sizeof(Edge),
                        chunk.offset_bytes)) {
                    failed.store(true, std::memory_order_relaxed);
                    continue;
                }

                // Блок накопления вкладов всех рёбер текущего чанка
                for (std::uint32_t edge_index = 0;
                     edge_index < chunk.edge_count;
                     ++edge_index) {

                    const Edge& edge = edge_buffer[edge_index];

                    if (edge.source_local >= source_size ||
                        edge.destination_local >= destination_size) {
                        failed.store(true, std::memory_order_relaxed);
                        break;
                    }

                    local_sum[edge.destination_local] +=
                        source_block[edge.source_local];
                }
            }

            if (failed.load(std::memory_order_relaxed)) {
                fail("Повреждён чанк или произошла ошибка чтения графа");
            }
        }

        if (!pread_all(
                current_fd,
                current_block.data(),
                destination_size * sizeof(double),
                destination_begin * sizeof(double))) {
            fail("Ошибка чтения текущего rank");
        }

        // Объединяем partial всех потоков и считаем L1-разницу и сумму
        double block_difference = 0.0;
        double block_sum = 0.0;

#pragma omp parallel for num_threads(threads) schedule(static) reduction(+ : block_difference, block_sum)
        for (std::int64_t local_vertex = 0;
             local_vertex < static_cast<std::int64_t>(destination_size);
             ++local_vertex) {

            const std::size_t local = static_cast<std::size_t>(local_vertex);
            double value = base;

            // Редуцируем независимые аккумуляторы потоков для одной вершины
            for (int thread = 0; thread < threads; ++thread) {
                value += partial[
                    static_cast<std::size_t>(thread) * destination_size +
                    local];
            }

            next_block[local] = value;
            block_difference += std::abs(value - current_block[local]);
            block_sum += value;
        }

        pwrite_all(
            next_fd,
            next_block.data(),
            destination_size * sizeof(double),
            destination_begin * sizeof(double));

        total_difference += block_difference;
        total_sum += block_sum;
    }

    return {total_difference, total_sum};
}

// Потоково соединяет dense-ранги с исходными int32 ID и записывает CSV
void write_result_csv(
    const fs::path& output_path,
    const fs::path& rank_path,
    const fs::path& graph,
    const GraphMeta& meta) {

    const int rank_fd = open_fd(rank_path, O_RDONLY);
    const int original_fd = open_fd(
        graph / "dense_to_original.bin", O_RDONLY);

    std::ofstream output(output_path);
    if (!output) {
        fail("Не удалось создать итоговый CSV");
    }

    output << "vertex,rank\n" << std::setprecision(17);

    std::vector<double> ranks(meta.block_vertices);
    std::vector<std::int32_t> original_ids(meta.block_vertices);

    for (std::uint64_t begin = 0;
         begin < meta.vertex_count;
         begin += meta.block_vertices) {

        const std::size_t count = static_cast<std::size_t>(
            std::min<std::uint64_t>(
                meta.block_vertices,
                meta.vertex_count - begin));

        if (!pread_all(
                rank_fd,
                ranks.data(),
                count * sizeof(double),
                begin * sizeof(double)) ||
            !pread_all(
                original_fd,
                original_ids.data(),
                count * sizeof(std::int32_t),
                begin * sizeof(std::int32_t))) {
            fail("Ошибка чтения результата PageRank");
        }

        // Записываем строки текущего блока в формате original_id, rank
        for (std::size_t index = 0; index < count; ++index) {
            output
                << original_ids[index] << ','
                << ranks[index] << '\n';
        }
    }

    ::close(rank_fd);
    ::close(original_fd);
}

}

// Вычисляет PageRank по подготовленному блочному графу
ooc::PageRankResult ooc::calculate_pagerank(const PageRankOptions& options) {
    // Блок проверки
    if (options.graph_directory.empty() || options.output_csv.empty()) {
        fail("Не указан каталог графа или итоговый CSV");
    }
    if (options.memory_mb < 32 ||
        options.threads <= 0 ||
        options.damping <= 0.0 ||
        options.damping >= 1.0 ||
        options.epsilon <= 0.0 ||
        options.max_iterations == 0) {
        fail("Некорректные параметры PageRank");
    }

    const GraphMeta meta = read_graph_meta(options.graph_directory);
    if (meta.vertex_count == 0 ||
        meta.block_vertices == 0 ||
        meta.chunk_edges == 0 ||
        meta.block_count == 0) {
        fail("Некорректные метаданные графа");
    }

    require_file_size(
        options.graph_directory / "edges.bin",
        meta.edge_count * sizeof(Edge));
    require_file_size(
        options.graph_directory / "chunks.bin",
        meta.chunk_count * sizeof(Chunk));
    require_file_size(
        options.graph_directory / "destination_ranges.bin",
        meta.block_count * sizeof(DestinationRange));
    require_file_size(
        options.graph_directory / "outdegree.bin",
        meta.vertex_count * sizeof(std::uint64_t));
    require_file_size(
        options.graph_directory / "dense_to_original.bin",
        meta.vertex_count * sizeof(std::int32_t));

    const int available_threads = std::max(1, omp_get_max_threads());
    // Число потоков уменьшается при недостатке памяти
    const MemoryPlan plan = choose_memory_plan(
        std::min(options.threads, available_threads),
        options.memory_mb,
        meta);

    omp_set_dynamic(0);
    omp_set_schedule(
        options.deterministic ? omp_sched_static : omp_sched_dynamic,
        1);

    // Открываем файлы один раз
    const int edges_fd = open_fd(
        options.graph_directory / "edges.bin", O_RDONLY);
    const int chunks_fd = open_fd(
        options.graph_directory / "chunks.bin", O_RDONLY);
    const int ranges_fd = open_fd(
        options.graph_directory / "destination_ranges.bin", O_RDONLY);
    const int degree_fd = open_fd(
        options.graph_directory / "outdegree.bin", O_RDONLY);

    // rank_a и rank_b меняются ролями после каждой итерации без копирования
    const fs::path work = options.graph_directory / "pagerank_work";
    fs::remove_all(work);
    fs::create_directories(work);

    fs::path current_path = work / "rank_a.bin";
    fs::path next_path = work / "rank_b.bin";
    const fs::path contribution_path = work / "contribution.bin";

    create_rank_file(
        current_path,
        meta.vertex_count,
        meta.block_vertices);
    create_empty_double_file(next_path, meta.vertex_count);
    create_empty_double_file(contribution_path, meta.vertex_count);

    int current_fd = open_fd(current_path, O_RDWR);
    int next_fd = open_fd(next_path, O_RDWR);
    const int contribution_fd = open_fd(contribution_path, O_RDWR);

    bool converged = false;
    std::uint32_t completed_iterations = 0;
    IterationResult last_result{0.0, 1.0};

    std::cout
        << "Потоков: " << plan.threads << '\n'
        << "Оценка рабочей памяти: "
        << plan.estimated_bytes / 1024.0 / 1024.0
        << " MiB из " << options.memory_mb << " MiB\n";

    // Итерации продолжаются до epsilon или max_iterations.
    for (std::uint32_t iteration = 1;
         iteration <= options.max_iterations;
         ++iteration) {

        last_result = run_iteration(
            meta,
            options.damping,
            plan.threads,
            edges_fd,
            chunks_fd,
            ranges_fd,
            degree_fd,
            current_fd,
            next_fd,
            contribution_fd);

        completed_iterations = iteration;

        std::cout
            << "Итерация " << iteration
            << ": L1=" << last_result.difference
            << ", сумма=" << last_result.sum << '\n';

        if (!std::isfinite(last_result.sum) ||
            std::abs(last_result.sum - 1.0) > 1e-8) {
            fail("Сумма PageRank отличается от 1");
        }

        // Следующий rank становится текущим
        std::swap(current_fd, next_fd);
        std::swap(current_path, next_path);

        if (last_result.difference <= options.epsilon) {
            converged = true;
            break;
        }
    }

    // Блок освобождения всех дескрипторов после завершения итераций
    ::close(current_fd);
    ::close(next_fd);
    ::close(contribution_fd);
    ::close(edges_fd);
    ::close(chunks_fd);
    ::close(ranges_fd);
    ::close(degree_fd);

    // После вычислений возвращаем исходные int32 ID и записываем CSV
    write_result_csv(
        options.output_csv,
        current_path,
        options.graph_directory,
        meta);
    fs::remove_all(work);

    std::cout
        << (converged
                ? "PageRank сошёлся\n"
                : "Достигнут предел итераций\n")
        << "Результат: " << options.output_csv << '\n';

    return PageRankResult{
        converged,
        completed_iterations,
        last_result.difference,
        last_result.sum,
        plan.threads,
        plan.estimated_bytes};
}
