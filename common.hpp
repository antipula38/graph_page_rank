#pragma once
#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <queue>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <fcntl.h>
#include <unistd.h>
// Общие типы и  функции проекта
namespace ooc {
namespace fs = std::filesystem;

// Запрещает компилятору добавлять скрытые байты выравнивания
#pragma pack(push, 1)

// Исходное ориентированное ребро из CSV
struct RawEdge {
    std::int32_t from;
    std::int32_t to;
};

// Ребро после перенумерации вершин в плотный диапазон 0...N-1
struct DenseEdge {
    std::uint32_t from;
    std::uint32_t to;
};

// Временная запись о каждом появлении исходного ID вершины
// endpoint: 0 — from, 1 — to, 2 — отдельная вершина из vertices_file
struct IdOccurrence {
    std::uint64_t edge_index;
    std::int32_t original;
    std::uint8_t endpoint;
    std::uint8_t padding[3]{};
};

// Временная запись одного конца ребра после назначения плотного ID
struct DenseEndpoint {
    std::uint64_t edge_index;
    std::uint32_t dense;
    std::uint8_t endpoint;
    std::uint8_t padding[3]{};
};

// Ребро в координатах блочного разбиения
// Пара _block задаёт E_ij, _local — позиции внутри блоков
struct SortEdge {
    std::uint32_t source_block;
    std::uint32_t destination_block;
    std::uint32_t source_local;
    std::uint32_t destination_local;
};

// Ребро внутри конкретной пары блоков E_ij.
struct Edge {
    std::uint32_t source_local;
    std::uint32_t destination_local;
};

// Описание одного ограниченного участка рёбер в файле edges.bin
struct Chunk {
    std::uint32_t source_block;
    std::uint32_t destination_block;
    std::uint64_t offset_bytes;
    std::uint32_t edge_count;
};

// Диапазон чанков одного destination блока
struct DestinationRange {
    std::uint64_t first_chunk;
    std::uint64_t chunk_count;
};

// Данные результата нормализации
struct NormalizeMeta {
    std::uint64_t vertex_count;
    std::uint64_t edge_count;
};

// Данные блочного представления графа
struct GraphMeta {
    std::uint32_t block_vertices;
    std::uint32_t chunk_edges;
    std::uint32_t block_count;
    std::uint64_t vertex_count;
    std::uint64_t edge_count;
    std::uint64_t chunk_count;
};

// Служебный заголовок бинарного файла
// payload_size — ожидаемый размер структуры
struct MetaHeader {
    char magic[8];
    std::uint32_t version;
    std::uint32_t payload_size;
};

// Завершаем режим плотной упаковки структур.
#pragma pack(pop)

// Проверяем размеры всех структур, которые записываются на диск напрямую
static_assert(sizeof(RawEdge) == 8);
static_assert(sizeof(DenseEdge) == 8);
static_assert(sizeof(IdOccurrence) == 16);
static_assert(sizeof(DenseEndpoint) == 16);
static_assert(sizeof(SortEdge) == 16);
static_assert(sizeof(Edge) == 8);
static_assert(sizeof(Chunk) == 20);

[[noreturn]] inline void fail(const std::string& message) {
    throw std::runtime_error(message);
}

// Перевод MB в байты
inline std::uint64_t mib(std::uint64_t value) {
    return value * 1024ULL * 1024ULL;
}

// Возвращает размер файла
inline std::uint64_t file_bytes(const fs::path& path) {
    std::error_code error;
    const auto size = fs::file_size(path, error);
    if (error) {
        fail("Не удалось получить размер файла: " + path.string());
    }
    return size;
}

// Открывает дескриптор
inline int open_fd(const fs::path& path, int flags, mode_t mode = 0644) {
    const int fd = ::open(path.c_str(), flags, mode);
    if (fd < 0) {
        fail("Не удалось открыть " + path.string() + ": " + std::strerror(errno));
    }
    return fd;
}

// Читает ровно bytes байт с заданного смещения
inline bool pread_all(int fd, void* buffer, std::size_t bytes, std::uint64_t offset) {
    auto* destination = static_cast<std::byte*>(buffer);
    std::size_t done = 0;

    while (done < bytes) {
        const ssize_t read_count = ::pread(
            fd,
            destination + done,
            bytes - done,
            static_cast<off_t>(offset + done));

        if (read_count == 0) {
            return false;
        }
        if (read_count < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        done += static_cast<std::size_t>(read_count);
    }
    return true;
}

// Записывает ровно bytes байт по заданному смещению
inline void pwrite_all(int fd, const void* buffer, std::size_t bytes, std::uint64_t offset) {
    const auto* source = static_cast<const std::byte*>(buffer);
    std::size_t done = 0;

    while (done < bytes) {
        const ssize_t written = ::pwrite(
            fd,
            source + done,
            bytes - done,
            static_cast<off_t>(offset + done));

        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            fail("Ошибка pwrite: " + std::string(std::strerror(errno)));
        }
        done += static_cast<std::size_t>(written);
    }
}

// Задаёт размер файла
inline void resize_file(int fd, std::uint64_t bytes) {
    if (::ftruncate(fd, static_cast<off_t>(bytes)) != 0) {
        fail("Ошибка ftruncate");
    }
}

// Записывает одну бинарную запись фиксированного размера
template <class T>
inline void write_bin(std::ofstream& output, const T& value) {
    output.write(reinterpret_cast<const char*>(&value), sizeof(T));
    if (!output) {
        fail("Ошибка записи бинарного файла");
    }
}

// Читает одну бинарную запись
template <class T>
inline bool read_bin(std::ifstream& input, T& value) {
    return static_cast<bool>(
        input.read(reinterpret_cast<char*>(&value), sizeof(T)));
}

// Удаляет краевые пробелы
inline std::string trim(std::string_view text) {
    std::size_t begin = 0;
    std::size_t end = text.size();

    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

// Перевод в нижний регистр (для заголовков)
inline std::string lower_ascii(std::string text) {
    for (char& character : text) {
        character = static_cast<char>(
            std::tolower(static_cast<unsigned char>(character)));
    }
    return text;
}

// Проверяет, является ли строка заголовком CSV рёбер "from,to"
inline bool is_edge_header(const std::string& line) {
    const auto comma = line.find(',');
    if (comma == std::string::npos || line.find(',', comma + 1) != std::string::npos) {
        return false;
    }

    return lower_ascii(trim(std::string_view(line).substr(0, comma))) == "from" &&
           lower_ascii(trim(std::string_view(line).substr(comma + 1))) == "to";
}

// Проверяет, является ли строка заголовком файла вершин
inline bool is_vertex_header(const std::string& line) {
    const std::string value = lower_ascii(trim(line));
    return value == "vertex" || value == "id";
}

// Парсит строку на int32
inline bool parse_i32(const std::string& text, std::int32_t& value) {
    const std::string cleaned = trim(text);
    if (cleaned.empty()) {
        return false;
    }

    long long parsed = 0;
    const auto [position, error] = std::from_chars(
        cleaned.data(), cleaned.data() + cleaned.size(), parsed);

    if (error != std::errc{} || position != cleaned.data() + cleaned.size() ||
        parsed < std::numeric_limits<std::int32_t>::min() ||
        parsed > std::numeric_limits<std::int32_t>::max()) {
        return false;
    }

    value = static_cast<std::int32_t>(parsed);
    return true;
}

// Парсит строку вида from,to.
inline bool parse_edge(const std::string& line, RawEdge& edge) {
    const auto comma = line.find(',');
    if (comma == std::string::npos || line.find(',', comma + 1) != std::string::npos) {
        return false;
    }

    return parse_i32(line.substr(0, comma), edge.from) &&
           parse_i32(line.substr(comma + 1), edge.to);
}

// Записывает данные
template <class T>
inline void write_meta_file(
    const fs::path& path,
    const char magic[8],
    const T& payload) {

    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        fail("Не удалось создать " + path.string());
    }

    MetaHeader header{};
    std::memcpy(header.magic, magic, 8);
    header.version = 1;
    header.payload_size = sizeof(T);

    write_bin(output, header);
    write_bin(output, payload);
}

// Читает данные
template <class T>
inline T read_meta_file(const fs::path& path, const char magic[8]) {
    if (file_bytes(path) != sizeof(MetaHeader) + sizeof(T)) {
        fail("Неверный размер данных: " + path.string());
    }

    std::ifstream input(path, std::ios::binary);
    MetaHeader header{};
    T payload{};

    if (!input || !read_bin(input, header) || !read_bin(input, payload)) {
        fail("Не удалось прочитать " + path.string());
    }

    if (std::memcmp(header.magic, magic, 8) != 0 ||
        header.version != 1 ||
        header.payload_size != sizeof(T)) {
        fail("Несовместимый формат данных: " + path.string());
    }

    return payload;
}

// Записывает данные этапа нормализации
inline void write_normalize_meta(const fs::path& path, const NormalizeMeta& meta) {
    write_meta_file(path, "OOCNORM1", meta);
}

// Читает и проверяет normalize_meta.bin
inline NormalizeMeta read_normalize_meta(const fs::path& directory) {
    return read_meta_file<NormalizeMeta>(
        directory / "normalize_meta.bin", "OOCNORM1");
}

// Записывает данные подготовленного блочного графа
inline void write_graph_meta(const fs::path& path, const GraphMeta& meta) {
    write_meta_file(path, "OOCGRPH1", meta);
}

// Читает и проверяет graph_meta.bin
inline GraphMeta read_graph_meta(const fs::path& directory) {
    return read_meta_file<GraphMeta>(
        directory / "graph_meta.bin", "OOCGRPH1");
}

// Проверяет, что файл соответствует данным.
inline void require_file_size(const fs::path& path, std::uint64_t expected) {
    if (file_bytes(path) != expected) {
        fail("Неверный размер файла " + path.string());
    }
}

// Выделяет основную часть бюджета сортировочному вектору
// 16 MB остаются библиотекам, файловым буферам и служебным объектам
inline std::uint64_t sort_buffer_bytes(std::uint64_t memory_mb) {
    const std::uint64_t budget = mib(memory_mb);
    const std::uint64_t reserve = mib(16);
    return budget > reserve ? budget - reserve : budget / 2;
}

// Сливает несколько отсортированных runs
template <class Record, class Less>
void merge_sorted_files(
    const std::vector<fs::path>& inputs,
    const fs::path& output_path,
    Less less) {

    // Reader хранит входной run и его текущую запись
    struct Reader {
        std::ifstream input;
        Record value{};
    };

    // HeapItem связывает значение с номером run
    struct HeapItem {
        Record value;
        std::size_t reader_index;
    };

    // Cтруктура сравниватель (какой элемент больше)
    struct Greater {
        Less less;

        bool operator()(const HeapItem& left, const HeapItem& right) const {
            return less(right.value, left.value);
        }
    };

    std::vector<Reader> readers(inputs.size());
    std::priority_queue<
        HeapItem,
        std::vector<HeapItem>,
        Greater> heap(Greater{less});

    for (std::size_t index = 0; index < inputs.size(); ++index) {
        readers[index].input.open(inputs[index], std::ios::binary);
        if (!readers[index].input) {
            fail("Не удалось открыть сортировочный run");
        }

        if (read_bin(readers[index].input, readers[index].value)) {
            heap.push({readers[index].value, index});
        }
    }

    std::ofstream output(output_path, std::ios::binary | std::ios::trunc);
    if (!output) {
        fail("Не удалось создать объединённый run");
    }

    // На каждом шаге извлекаем минимальную запись, записываем её в результат
    while (!heap.empty()) {
        const HeapItem item = heap.top();
        heap.pop();
        write_bin(output, item.value);

        Reader& reader = readers[item.reader_index];
        if (read_bin(reader.input, reader.value)) {
            heap.push({reader.value, item.reader_index});
        }
    }
}

// Внешняя сортировка бинарного файла
template <class Record, class Less>
void external_sort_binary(
    const fs::path& input_path,
    const fs::path& output_path,
    const fs::path& temp_directory,
    std::uint64_t memory_bytes,
    std::size_t fan_in,
    Less less) {

    if (fan_in < 2) {
        fail("merge-fan-in должен быть не меньше 2");
    }

    const std::uint64_t input_size = file_bytes(input_path);
    if (input_size % sizeof(Record) != 0) {
        fail("Повреждён бинарный файл для сортировки: " + input_path.string());
    }

    fs::remove_all(temp_directory);
    fs::create_directories(temp_directory);
    const std::uint64_t record_count = input_size / sizeof(Record);
    if (record_count == 0) {
        std::ofstream empty(output_path, std::ios::binary | std::ios::trunc);
        fs::remove_all(temp_directory);
        return;
    }

    // Максимальное число записей, одновременно находящихся в RAM
    const std::uint64_t maximum_capacity = std::max<std::uint64_t>(
        1, memory_bytes / sizeof(Record));
    const std::uint64_t capacity64 = std::min(record_count, maximum_capacity);
    const std::size_t capacity = static_cast<std::size_t>(std::min<std::uint64_t>(
        capacity64,
        std::numeric_limits<std::size_t>::max()));

    std::vector<Record> buffer(capacity);
    std::vector<fs::path> runs;
    std::ifstream input(input_path, std::ios::binary);
    if (!input) {
        fail("Не удалось открыть " + input_path.string());
    }

    // Этап 1: читаем ограниченный кусок, сортируем и записываем run
    std::size_t run_index = 0;
    // Последовательно читаем столько записей, сколько помещается в буфер
    // Каждый считанный кусок становится отдельным отсортированным run
    while (input) {
        input.read(
            reinterpret_cast<char*>(buffer.data()),
            static_cast<std::streamsize>(buffer.size() * sizeof(Record)));

        const std::streamsize bytes_read = input.gcount();
        if (bytes_read == 0) {
            break;
        }
        if (bytes_read % static_cast<std::streamsize>(sizeof(Record)) != 0) {
            fail("Повреждён бинарный файл для сортировки");
        }

        const std::size_t count =
            static_cast<std::size_t>(bytes_read) / sizeof(Record);
        std::sort(buffer.begin(), buffer.begin() + count, less);

        const fs::path run_path =
            temp_directory / ("run_" + std::to_string(run_index++) + ".bin");
        std::ofstream run(run_path, std::ios::binary | std::ios::trunc);
        if (!run) {
            fail("Не удалось создать сортировочный run");
        }
        run.write(
            reinterpret_cast<const char*>(buffer.data()),
            static_cast<std::streamsize>(count * sizeof(Record)));
        if (!run) {
            fail("Ошибка записи сортировочного run");
        }
        runs.push_back(run_path);
    }

    // Этап 2: объединяем runs группами не больше fan_in
    std::size_t pass = 0;
    // Повторяем проходы слияния, пока не останется один общий run
    while (runs.size() > 1) {
        std::vector<fs::path> next_runs;
        for (std::size_t begin = 0; begin < runs.size(); begin += fan_in) {
            const std::size_t end = std::min(runs.size(), begin + fan_in);
            std::vector<fs::path> group(runs.begin() + begin, runs.begin() + end);

            const fs::path merged = temp_directory /
                ("merge_" + std::to_string(pass) + "_" +
                 std::to_string(next_runs.size()) + ".bin");

            merge_sorted_files<Record>(group, merged, less);
            next_runs.push_back(merged);

            for (const fs::path& path : group) {
                fs::remove(path);
            }
        }

        runs = std::move(next_runs);
        ++pass;
    }
    fs::remove(output_path);
    fs::rename(runs.front(), output_path);
    fs::remove_all(temp_directory);
}

}
