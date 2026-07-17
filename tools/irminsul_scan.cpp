#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <queue>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

static constexpr uint32_t ACTION_MAGIC = 0x4c464441;
static constexpr uint32_t STATE_MAGIC = 0x4c464453;
static constexpr uint32_t FORMAT_VERSION = 1;
static constexpr int TZ_OFFSET_SECONDS = 8 * 3600;

static uint64_t mix64(uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

static uint64_t hash_combine(uint64_t a, uint64_t b) {
    return mix64(a ^ (mix64(b) + 0x9e3779b97f4a7c15ULL + (a << 6) + (a >> 2)));
}

struct MappedFile {
    int fd = -1;
    size_t size = 0;
    const uint8_t* data = nullptr;
    explicit MappedFile(const fs::path& path) {
        fd = ::open(path.c_str(), O_RDONLY);
        if (fd < 0) throw std::runtime_error("open failed: " + path.string() + ": " + std::strerror(errno));
        struct stat st{};
        if (::fstat(fd, &st) != 0) throw std::runtime_error("fstat failed: " + path.string());
        size = static_cast<size_t>(st.st_size);
        if (size) {
            void* p = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
            if (p == MAP_FAILED) throw std::runtime_error("mmap failed: " + path.string());
            data = static_cast<const uint8_t*>(p);
            ::madvise(const_cast<uint8_t*>(data), size, MADV_SEQUENTIAL);
        }
    }
    ~MappedFile() {
        if (data) ::munmap(const_cast<uint8_t*>(data), size);
        if (fd >= 0) ::close(fd);
    }
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
};

struct Cursor {
    const uint8_t* begin;
    const uint8_t* p;
    const uint8_t* end;
    bool ok = true;

    Cursor(const uint8_t* data, size_t size) : begin(data), p(data), end(data + size) {}
    size_t offset() const { return static_cast<size_t>(p - begin); }
    size_t remaining() const { return static_cast<size_t>(end - p); }
    bool need(size_t n) {
        if (!ok || remaining() < n) { ok = false; return false; }
        return true;
    }
    uint8_t u8() {
        if (!need(1)) return 0;
        return *p++;
    }
    uint32_t u32() {
        if (!need(4)) return 0;
        uint32_t v = (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
        p += 4;
        return v;
    }
    int32_t i32() { return static_cast<int32_t>(u32()); }
    uint64_t u64() {
        if (!need(8)) return 0;
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
        p += 8;
        return v;
    }
    int64_t i64() { return static_cast<int64_t>(u64()); }
    std::string_view utf8() {
        int32_t n = i32();
        if (!ok || n < 0 || n > 16 * 1024 * 1024 || !need(static_cast<size_t>(n))) { ok = false; return {}; }
        const char* s = reinterpret_cast<const char*>(p);
        p += n;
        return {s, static_cast<size_t>(n)};
    }
    bool skip(size_t n) {
        if (!need(n)) return false;
        p += n;
        return true;
    }
};

struct BasicStats {
    uint64_t count = 0;
    uint64_t bytes = 0;
    uint64_t extra_count = 0;
    uint64_t extra_bytes = 0;
    uint64_t player_count = 0;
    uint64_t item_quantity = 0;
    void add(uint64_t record_bytes, uint64_t extra_len, bool player, uint64_t qty) {
        ++count;
        bytes += record_bytes;
        if (extra_len) { ++extra_count; extra_bytes += extra_len; }
        if (player) ++player_count;
        item_quantity += qty;
    }
};

struct TimeStats {
    uint64_t count = 0;
    uint64_t bytes = 0;
    uint64_t player_count = 0;
    void add(uint64_t nbytes, bool player) { ++count; bytes += nbytes; if (player) ++player_count; }
};

struct PairKey {
    int32_t a = 0, b = 0;
    bool operator==(const PairKey& o) const { return a == o.a && b == o.b; }
};
struct PairHash { size_t operator()(const PairKey& k) const { return hash_combine(uint32_t(k.a), uint32_t(k.b)); } };

struct TimeIdKey {
    int64_t bucket = 0;
    int32_t id = 0;
    bool operator==(const TimeIdKey& o) const { return bucket == o.bucket && id == o.id; }
};
struct TimeIdHash { size_t operator()(const TimeIdKey& k) const { return hash_combine(uint64_t(k.bucket), uint32_t(k.id)); } };

struct ChunkKey {
    int32_t world = 0, x = 0, z = 0;
    bool operator==(const ChunkKey& o) const { return world == o.world && x == o.x && z == o.z; }
    bool operator<(const ChunkKey& o) const { return std::tie(world,x,z) < std::tie(o.world,o.x,o.z); }
};
struct ChunkHash {
    size_t operator()(const ChunkKey& k) const {
        return hash_combine(hash_combine(uint32_t(k.world), uint32_t(k.x)), uint32_t(k.z));
    }
};

struct PositionKey {
    int32_t world = 0, x = 0, y = 0, z = 0;
    bool operator==(const PositionKey& o) const { return world == o.world && x == o.x && y == o.y && z == o.z; }
};
struct PositionHash {
    size_t operator()(const PositionKey& k) const {
        return hash_combine(hash_combine(uint32_t(k.world), uint32_t(k.x)), hash_combine(uint32_t(k.y), uint32_t(k.z)));
    }
};

struct UUIDKey {
    uint64_t hi = 0, lo = 0;
    bool operator==(const UUIDKey& o) const { return hi == o.hi && lo == o.lo; }
};
struct UUIDHash { size_t operator()(const UUIDKey& k) const { return hash_combine(k.hi, k.lo); } };

struct SegmentStats {
    std::string file;
    uint64_t file_bytes = 0;
    uint64_t actions = 0;
    uint64_t action_bytes = 0;
    uint64_t dict_records = 0;
    uint64_t dict_bytes = 0;
    uint64_t v1 = 0, v2 = 0, v3 = 0;
    uint64_t trailing_bytes = 0;
    int64_t min_epoch = std::numeric_limits<int64_t>::max();
    int64_t max_epoch = std::numeric_limits<int64_t>::min();
    int32_t first_id = 0, last_id = 0;
};

class HyperLogLog {
    static constexpr int P = 16;
    std::array<uint8_t, 1 << P> regs{};
public:
    void add(uint64_t h) {
        uint32_t idx = uint32_t(h) & ((1u << P) - 1);
        uint64_t w = h >> P;
        uint8_t rank = w ? uint8_t(std::countl_zero(w) - P + 1) : uint8_t(64 - P + 1);
        regs[idx] = std::max(regs[idx], rank);
    }
    double estimate() const {
        const double m = double(regs.size());
        double sum = 0.0;
        int zeros = 0;
        for (uint8_t r : regs) { sum += std::ldexp(1.0, -int(r)); if (!r) ++zeros; }
        double raw = 0.7213 / (1.0 + 1.079 / m) * m * m / sum;
        if (raw <= 2.5 * m && zeros) return m * std::log(m / zeros);
        return raw;
    }
};

struct TickPeak {
    int64_t bucket = 0;
    uint64_t count = 0;
    uint64_t bytes = 0;
};
struct TickPeakMin { bool operator()(const TickPeak& a, const TickPeak& b) const { return a.count > b.count; } };

static int32_t floor_div16(int32_t v) { return v >= 0 ? v / 16 : -int32_t((uint64_t(-int64_t(v)) + 15) / 16); }

static std::string csv_escape(std::string_view s) {
    bool quote = s.find_first_of(",\"\r\n") != std::string_view::npos;
    if (!quote) return std::string(s);
    std::string out = "\"";
    for (char c : s) { if (c == '\"') out += "\"\""; else out += c; }
    out += '\"';
    return out;
}

static std::string iso_local(int64_t epoch) {
    time_t t = static_cast<time_t>(epoch + TZ_OFFSET_SECONDS);
    std::tm tm{};
    gmtime_r(&t, &tm);
    char buf[40];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S+08:00", &tm);
    return buf;
}

static std::string date_local_from_day(int64_t day) { return iso_local(day * 86400 - TZ_OFFSET_SECONDS).substr(0, 10); }
static std::string hour_local_from_bucket(int64_t hour) { return iso_local(hour * 3600 - TZ_OFFSET_SECONDS).substr(0, 13) + ":00:00+08:00"; }
static std::string minute_local_from_bucket(int64_t minute) { return iso_local(minute * 60 - TZ_OFFSET_SECONDS).substr(0, 16) + ":00+08:00"; }

static uint64_t parse_item_count(std::string_view s) {
    size_t pos = s.find("count:");
    if (pos == std::string_view::npos) pos = s.find("Count:");
    if (pos == std::string_view::npos) return 0;
    pos += 6;
    while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\"')) ++pos;
    uint64_t n = 0;
    bool any = false;
    while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') { any = true; n = n * 10 + uint64_t(s[pos++] - '0'); }
    return any ? n : 0;
}

class Scanner {
public:
    fs::path root, outdir;
    std::vector<fs::path> files;
    std::vector<std::string> dictionary{std::string()};
    std::vector<uint8_t> dictionary_usage{0};
    std::unordered_map<int32_t, BasicStats> by_action, by_world, by_object, by_old_object, by_source;
    std::unordered_map<PairKey, BasicStats, PairHash> by_action_object, by_source_action, transitions;
    std::unordered_map<UUIDKey, BasicStats, UUIDHash> by_player;
    std::unordered_map<UUIDKey, int32_t, UUIDHash> player_name_id;
    std::unordered_map<int64_t, TimeStats> seconds, minutes, hours, days;
    std::unordered_map<TimeIdKey, uint64_t, TimeIdHash> minute_action;
    std::unordered_map<ChunkKey, TimeStats, ChunkHash> chunks;
    std::unordered_map<int32_t, uint64_t> dictionary_bytes_by_first_action, dictionary_entries_by_first_action;
    std::unordered_map<int32_t, uint64_t> dictionary_bytes_by_first_source;
    std::vector<SegmentStats> segments;
    HyperLogLog unique_positions;
    std::array<uint64_t, 32> extra_hist{};
    std::priority_queue<TickPeak, std::vector<TickPeak>, TickPeakMin> tick_peaks;
    int64_t current_tick = std::numeric_limits<int64_t>::min();
    uint64_t current_tick_count = 0, current_tick_bytes = 0;
    uint64_t total_actions = 0, total_action_bytes = 0, total_file_bytes = 0;
    uint64_t dictionary_records = 0, dictionary_bytes = 0, extra_bytes = 0, extra_count = 0;
    uint64_t player_actions = 0, item_quantity = 0;
    uint64_t invalid_dict_refs = 0, invalid_nanos = 0, id_gaps = 0, id_duplicates = 0, timestamp_reversals = 0;
    uint64_t corrupt_segments = 0, trailing_bytes = 0;
    int32_t expected_id = 1, max_action_id = 0;
    int64_t min_epoch = std::numeric_limits<int64_t>::max(), max_epoch = std::numeric_limits<int64_t>::min();
    int64_t previous_epoch_nanos_sec = std::numeric_limits<int64_t>::min();
    int32_t previous_nano = 0;

    explicit Scanner(fs::path r, fs::path o) : root(std::move(r)), outdir(std::move(o)) {
        for (auto& e : fs::directory_iterator(root / "actions")) {
            if (e.is_regular_file() && e.path().filename().string().starts_with("actions-") && e.path().extension() == ".lfda") files.push_back(e.path());
        }
        std::sort(files.begin(), files.end());
        fs::create_directories(outdir);
        seconds.reserve(3'000'000);
        minutes.reserve(100'000);
        chunks.reserve(1'000'000);
        by_action_object.reserve(100'000);
        by_source_action.reserve(10'000);
        transitions.reserve(100'000);
        minute_action.reserve(1'000'000);
    }

    std::string_view dict(int32_t id) {
        if (id <= 0 || static_cast<size_t>(id) >= dictionary.size() || dictionary[id].empty()) { ++invalid_dict_refs; return {}; }
        return dictionary[id];
    }

    uint64_t mark_dictionary_use(int32_t id, uint8_t bit, int32_t action, int32_t source) {
        if (id <= 0 || static_cast<size_t>(id) >= dictionary.size()) return 0;
        if (static_cast<size_t>(id) >= dictionary_usage.size()) dictionary_usage.resize(static_cast<size_t>(id) + 1);
        uint64_t added = 0;
        if (dictionary_usage[id] == 0) {
            uint64_t bytes = 9 + dictionary[id].size();
            dictionary_bytes_by_first_action[action] += bytes;
            ++dictionary_entries_by_first_action[action];
            dictionary_bytes_by_first_source[source] += bytes;
            added = bytes;
        }
        dictionary_usage[id] |= bit;
        return added;
    }

    void flush_tick() {
        if (!current_tick_count) return;
        TickPeak p{current_tick, current_tick_count, current_tick_bytes};
        if (tick_peaks.size() < 200) tick_peaks.push(p);
        else if (p.count > tick_peaks.top().count) { tick_peaks.pop(); tick_peaks.push(p); }
    }

    void process_action(int32_t id, int32_t action, int64_t epoch, int32_t nano, int32_t x, int32_t y, int32_t z,
                        int32_t world, int32_t object, int32_t old_object, int32_t object_state, int32_t old_state,
                        int32_t source,
                        bool has_player, UUIDKey uuid, int32_t player_name, std::string_view extra,
                        uint64_t record_bytes, SegmentStats& ss) {
        if (id != expected_id) {
            if (id < expected_id) ++id_duplicates;
            else id_gaps += uint64_t(id - expected_id);
            expected_id = id + 1;
        } else ++expected_id;
        max_action_id = std::max(max_action_id, id);
        if (nano < 0 || nano >= 1'000'000'000) ++invalid_nanos;
        if (previous_epoch_nanos_sec != std::numeric_limits<int64_t>::min() &&
            (epoch < previous_epoch_nanos_sec || (epoch == previous_epoch_nanos_sec && nano < previous_nano))) ++timestamp_reversals;
        previous_epoch_nanos_sec = epoch; previous_nano = nano;
        min_epoch = std::min(min_epoch, epoch); max_epoch = std::max(max_epoch, epoch);
        ss.min_epoch = std::min(ss.min_epoch, epoch); ss.max_epoch = std::max(ss.max_epoch, epoch);
        if (!ss.first_id) ss.first_id = id;
        ss.last_id = id;
        ++ss.actions; ss.action_bytes += record_bytes;
        ++total_actions; total_action_bytes += record_bytes;
        if (has_player) ++player_actions;
        uint64_t qty = 0;
        std::string_view action_name = dict(action);
        if (action_name.starts_with("item-")) qty = parse_item_count(extra);
        item_quantity += qty;
        uint64_t dictionary_added = 0;
        dictionary_added += mark_dictionary_use(action, 1, action, source);
        dictionary_added += mark_dictionary_use(world, 2, action, source);
        dictionary_added += mark_dictionary_use(object, 4, action, source);
        dictionary_added += mark_dictionary_use(old_object, 8, action, source);
        dictionary_added += mark_dictionary_use(object_state, 16, action, source);
        dictionary_added += mark_dictionary_use(old_state, 32, action, source);
        dictionary_added += mark_dictionary_use(source, 64, action, source);
        dictionary_added += mark_dictionary_use(player_name, 128, action, source);
        uint64_t effective_bytes = record_bytes + dictionary_added;
        if (!extra.empty()) {
            ++extra_count; extra_bytes += extra.size();
            unsigned bin = std::min<unsigned>(31, std::bit_width<uint64_t>(extra.size()));
            ++extra_hist[bin];
        }
        by_action[action].add(record_bytes, extra.size(), has_player, qty);
        by_world[world].add(record_bytes, extra.size(), has_player, qty);
        by_object[object].add(record_bytes, extra.size(), has_player, qty);
        by_old_object[old_object].add(record_bytes, extra.size(), has_player, qty);
        by_source[source].add(record_bytes, extra.size(), has_player, qty);
        by_action_object[{action, object}].add(record_bytes, extra.size(), has_player, qty);
        by_source_action[{source, action}].add(record_bytes, extra.size(), has_player, qty);
        transitions[{old_object, object}].add(record_bytes, extra.size(), has_player, qty);
        if (has_player) {
            by_player[uuid].add(record_bytes, extra.size(), true, qty);
            if (player_name) player_name_id[uuid] = player_name;
        }
        int64_t local = epoch + TZ_OFFSET_SECONDS;
        int64_t sec = local, min = local / 60, hour = local / 3600, day = local / 86400;
        seconds[sec].add(effective_bytes, has_player);
        minutes[min].add(effective_bytes, has_player);
        hours[hour].add(effective_bytes, has_player);
        days[day].add(effective_bytes, has_player);
        ++minute_action[{min, action}];
        ChunkKey ck{world, floor_div16(x), floor_div16(z)};
        chunks[ck].add(effective_bytes, has_player);
        uint64_t ph = PositionHash{}(PositionKey{world,x,y,z});
        unique_positions.add(mix64(ph));
        int64_t tick = epoch * 20 + nano / 50'000'000;
        if (tick != current_tick) { flush_tick(); current_tick = tick; current_tick_count = 0; current_tick_bytes = 0; }
        ++current_tick_count; current_tick_bytes += effective_bytes;
    }

    void scan_one(const fs::path& path) {
        MappedFile mf(path);
        SegmentStats ss;
        ss.file = path.filename().string(); ss.file_bytes = mf.size; total_file_bytes += mf.size;
        Cursor c(mf.data, mf.size);
        if (c.u32() != ACTION_MAGIC || c.u32() != FORMAT_VERSION || !c.ok) {
            ++corrupt_segments; ss.trailing_bytes = mf.size; segments.push_back(ss); return;
        }
        while (c.ok && c.remaining()) {
            size_t rec_start = c.offset();
            uint8_t type = c.u8();
            if (!c.ok) break;
            if (type == 2) {
                int32_t id = c.i32();
                std::string_view value = c.utf8();
                if (!c.ok || id <= 0) break;
                if (static_cast<size_t>(id) >= dictionary.size()) dictionary.resize(static_cast<size_t>(id) + 1);
                if (static_cast<size_t>(id) >= dictionary_usage.size()) dictionary_usage.resize(static_cast<size_t>(id) + 1);
                dictionary[id] = std::string(value);
                ++dictionary_records; ++ss.dict_records;
                uint64_t n = c.offset() - rec_start;
                dictionary_bytes += n; ss.dict_bytes += n;
                continue;
            }
            if (type == 4 || type == 3) {
                int32_t id = c.i32();
                int32_t action = c.i32();
                int64_t epoch = c.i64();
                int32_t nano = c.i32();
                int32_t x = c.i32(), y = c.i32(), z = c.i32();
                int32_t world = c.i32(), object = c.i32(), old_object = c.i32();
                int32_t object_state = c.i32(), old_state = c.i32();
                int32_t source = c.i32();
                bool has_player = c.u8() != 0;
                UUIDKey uuid{};
                if (has_player) { uuid.hi = c.u64(); uuid.lo = c.u64(); }
                int32_t player_name = c.i32();
                std::string_view extra;
                if (type == 4) {
                    bool has_extra = c.u8() != 0;
                    if (has_extra) extra = c.utf8();
                    ++ss.v3;
                } else {
                    int32_t extra_id = c.i32();
                    if (extra_id) extra = dict(extra_id);
                    ++ss.v2;
                }
                if (!c.ok) break;
                process_action(id, action, epoch, nano, x, y, z, world, object, old_object, object_state, old_state, source,
                               has_player, uuid, player_name, extra, c.offset() - rec_start, ss);
                continue;
            }
            if (type == 1) {
                int32_t len = c.i32();
                if (!c.ok || len <= 0 || static_cast<size_t>(len) > c.remaining()) break;
                c.skip(static_cast<size_t>(len));
                ++ss.v1;
                continue;
            }
            c.ok = false;
            break;
        }
        if (!c.ok) {
            ss.trailing_bytes = mf.size - std::min(mf.size, c.offset());
            trailing_bytes += ss.trailing_bytes;
        }
        segments.push_back(std::move(ss));
    }

    void first_pass() {
        auto start = std::chrono::steady_clock::now();
        for (size_t i = 0; i < files.size(); ++i) {
            scan_one(files[i]);
            if ((i + 1) % 5 == 0 || i + 1 == files.size()) {
                std::cerr << "pass1 " << (i + 1) << "/" << files.size() << " actions=" << total_actions << "\n";
            }
        }
        flush_tick();
        double seconds_elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        scan_seconds = seconds_elapsed;
    }

    double scan_seconds = 0.0, detail_scan_seconds = 0.0;
    std::vector<std::pair<ChunkKey, TimeStats>> top_chunks;
    std::vector<std::pair<int64_t, TimeStats>> top_seconds, top_minutes;
    std::unordered_set<ChunkKey, ChunkHash> selected_chunks;
    std::unordered_set<int64_t> selected_seconds, selected_minutes;
    std::unordered_map<PositionKey, BasicStats, PositionHash> hot_positions;
    std::unordered_map<ChunkKey, std::unordered_map<int32_t,uint64_t>, ChunkHash> chunk_actions, chunk_sources, chunk_objects;
    std::unordered_map<int64_t, std::unordered_map<int32_t,uint64_t>> burst_actions, burst_sources, burst_objects;

    template<class K, class V, class H>
    static std::vector<std::pair<K,V>> top_map(const std::unordered_map<K,V,H>& m, size_t n, std::function<uint64_t(const V&)> score) {
        std::vector<std::pair<K,V>> v(m.begin(), m.end());
        if (v.size() > n) {
            std::nth_element(v.begin(), v.begin() + n, v.end(), [&](auto& a, auto& b){ return score(a.second) > score(b.second); });
            v.resize(n);
        }
        std::sort(v.begin(), v.end(), [&](auto& a, auto& b){ return score(a.second) > score(b.second); });
        return v;
    }

    void choose_details() {
        top_chunks = top_map<ChunkKey,TimeStats,ChunkHash>(chunks, 200, [](const TimeStats& s){return s.count;});
        top_seconds = top_map<int64_t,TimeStats,std::hash<int64_t>>(seconds, 200, [](const TimeStats& s){return s.count;});
        top_minutes = top_map<int64_t,TimeStats,std::hash<int64_t>>(minutes, 100, [](const TimeStats& s){return s.count;});
        for (auto& [k,v] : top_chunks) selected_chunks.insert(k);
        for (auto& [k,v] : top_seconds) selected_seconds.insert(k);
        for (auto& [k,v] : top_minutes) selected_minutes.insert(k);
        hot_positions.reserve(2'000'000);
    }

    void detail_action(int64_t epoch, int32_t nano, int32_t x, int32_t y, int32_t z,
                       int32_t action, int32_t world, int32_t object, int32_t source,
                       bool player, uint64_t record_bytes, std::string_view extra) {
        int64_t local = epoch + TZ_OFFSET_SECONDS;
        ChunkKey ck{world, floor_div16(x), floor_div16(z)};
        if (selected_chunks.contains(ck)) {
            hot_positions[{world,x,y,z}].add(record_bytes, extra.size(), player, 0);
            ++chunk_actions[ck][action]; ++chunk_sources[ck][source]; ++chunk_objects[ck][object];
        }
        int64_t sec = local, min = local / 60;
        if (selected_seconds.contains(sec)) {
            ++burst_actions[sec][action]; ++burst_sources[sec][source]; ++burst_objects[sec][object];
        }
        if (selected_minutes.contains(min)) {
            int64_t key = -min - 1;
            ++burst_actions[key][action]; ++burst_sources[key][source]; ++burst_objects[key][object];
        }
        (void)nano;
    }

    void detail_one(const fs::path& path) {
        MappedFile mf(path); Cursor c(mf.data, mf.size);
        if (c.u32() != ACTION_MAGIC || c.u32() != FORMAT_VERSION || !c.ok) return;
        while (c.ok && c.remaining()) {
            size_t record_start = c.offset();
            uint8_t type = c.u8();
            if (type == 2) { c.i32(); c.utf8(); continue; }
            if (type == 4 || type == 3) {
                c.i32(); int32_t action = c.i32(); int64_t epoch = c.i64(); int32_t nano = c.i32();
                int32_t x=c.i32(), y=c.i32(), z=c.i32(); int32_t world=c.i32(), object=c.i32(); c.i32(); c.i32(); c.i32();
                int32_t source=c.i32(); bool player=c.u8()!=0; if(player){c.u64();c.u64();} c.i32();
                std::string_view extra;
                if(type==4){if(c.u8()!=0) extra=c.utf8();} else {int32_t ex=c.i32(); if(ex) extra=dict(ex);}
                if(!c.ok) break;
                detail_action(epoch,nano,x,y,z,action,world,object,source,player,c.offset()-record_start,extra);
            } else if(type==1) { int32_t n=c.i32(); if(n<=0||!c.skip(n)) break; }
            else break;
        }
    }

    void second_pass() {
        choose_details();
        auto start=std::chrono::steady_clock::now();
        for(size_t i=0;i<files.size();++i){ detail_one(files[i]); if((i+1)%10==0||i+1==files.size()) std::cerr<<"pass2 "<<(i+1)<<"/"<<files.size()<<"\n"; }
        detail_scan_seconds=std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
    }

    std::string name(int32_t id) const { return id > 0 && static_cast<size_t>(id) < dictionary.size() ? dictionary[id] : "<missing:"+std::to_string(id)+">"; }
    static std::string uuid_alias(const UUIDKey& u) {
        uint64_t h=mix64(u.hi^mix64(u.lo)); std::ostringstream s; s<<"player_"<<std::hex<<std::setw(8)<<std::setfill('0')<<uint32_t(h); return s.str();
    }

    template<class Map>
    void write_id_stats(const fs::path& path, const Map& m, const std::string& key_header, bool include_dictionary = false) {
        std::vector<std::pair<int32_t,BasicStats>> v(m.begin(),m.end());
        std::sort(v.begin(),v.end(),[](auto&a,auto&b){return a.second.count>b.second.count;});
        std::ofstream o(path); o<<key_header<<",id,count,share,record_bytes,avg_record_bytes,extra_count,extra_bytes,player_actions,item_quantity";
        if (include_dictionary) o << ",first_use_dictionary_entries,first_use_dictionary_bytes,effective_storage_bytes,avg_effective_storage_bytes";
        o << "\n";
        for(auto&[id,s]:v) {
            o<<csv_escape(name(id))<<','<<id<<','<<s.count<<','<<std::setprecision(12)<<double(s.count)/std::max<uint64_t>(1,total_actions)<<','<<s.bytes<<','<<double(s.bytes)/std::max<uint64_t>(1,s.count)<<','<<s.extra_count<<','<<s.extra_bytes<<','<<s.player_count<<','<<s.item_quantity;
            if (include_dictionary) {
                uint64_t db = dictionary_bytes_by_first_action[id], de = dictionary_entries_by_first_action[id];
                o << ',' << de << ',' << db << ',' << (s.bytes + db) << ',' << double(s.bytes + db) / std::max<uint64_t>(1, s.count);
            }
            o << '\n';
        }
    }

    template<class F>
    void write_pair_stats(const fs::path& path, const std::unordered_map<PairKey,BasicStats,PairHash>& m, const std::string& h1, const std::string& h2, F labels, size_t limit=10000) {
        std::vector<std::pair<PairKey,BasicStats>> v(m.begin(),m.end());
        std::sort(v.begin(),v.end(),[](auto&a,auto&b){return a.second.count>b.second.count;}); if(v.size()>limit)v.resize(limit);
        std::ofstream o(path); o<<h1<<','<<h2<<",count,record_bytes,extra_bytes,player_actions,item_quantity\n";
        for(auto&[k,s]:v){auto [a,b]=labels(k);o<<csv_escape(a)<<','<<csv_escape(b)<<','<<s.count<<','<<s.bytes<<','<<s.extra_bytes<<','<<s.player_count<<','<<s.item_quantity<<'\n';}
    }

    void write_time_csv(const fs::path& path, const std::unordered_map<int64_t,TimeStats>& m, const std::string& granularity) {
        std::vector<std::pair<int64_t,TimeStats>> v(m.begin(),m.end()); std::sort(v.begin(),v.end(),[](auto&a,auto&b){return a.first<b.first;});
        std::ofstream o(path); o<<granularity<<",epoch_bucket,count,storage_bytes,player_actions,automated_actions\n";
        for(auto&[k,s]:v){std::string label=granularity=="date"?date_local_from_day(k):(granularity=="hour"?hour_local_from_bucket(k):minute_local_from_bucket(k));o<<label<<','<<k<<','<<s.count<<','<<s.bytes<<','<<s.player_count<<','<<(s.count-s.player_count)<<'\n';}
    }

    void write_outputs() {
        write_id_stats(outdir/"actions.csv",by_action,"action",true); write_id_stats(outdir/"worlds.csv",by_world,"world");
        write_id_stats(outdir/"objects.csv",by_object,"object"); write_id_stats(outdir/"old_objects.csv",by_old_object,"old_object"); write_id_stats(outdir/"sources.csv",by_source,"source");
        write_pair_stats(outdir/"action_objects.csv",by_action_object,"action","object",[&](PairKey k){return std::pair{name(k.a),name(k.b)};});
        write_pair_stats(outdir/"source_actions.csv",by_source_action,"source","action",[&](PairKey k){return std::pair{name(k.a),name(k.b)};});
        write_pair_stats(outdir/"transitions.csv",transitions,"old_object","new_object",[&](PairKey k){return std::pair{name(k.a),name(k.b)};});
        write_time_csv(outdir/"daily.csv",days,"date"); write_time_csv(outdir/"hourly.csv",hours,"hour"); write_time_csv(outdir/"minute.csv",minutes,"minute");
        {
            std::vector<std::pair<int64_t,TimeStats>> v(seconds.begin(),seconds.end()); std::sort(v.begin(),v.end(),[](auto&a,auto&b){return a.first<b.first;});
            std::ofstream o(outdir/"active_seconds.csv");o<<"second,epoch_local,count,storage_bytes,player_actions,automated_actions\n";
            for(auto&[k,s]:v)o<<iso_local(k-TZ_OFFSET_SECONDS)<<','<<k<<','<<s.count<<','<<s.bytes<<','<<s.player_count<<','<<(s.count-s.player_count)<<'\n';
        }
        {
            std::vector<std::pair<TimeIdKey,uint64_t>> v(minute_action.begin(),minute_action.end());std::sort(v.begin(),v.end(),[](auto&a,auto&b){return std::tie(a.first.bucket,a.first.id)<std::tie(b.first.bucket,b.first.id);});
            std::ofstream o(outdir/"minute_actions.csv");o<<"minute,epoch_minute,action,count\n";for(auto&[k,n]:v)o<<minute_local_from_bucket(k.bucket)<<','<<k.bucket<<','<<csv_escape(name(k.id))<<','<<n<<'\n';
        }
        {
            std::ofstream o(outdir/"segments.csv");o<<"segment,file_bytes,actions,action_bytes,dictionary_records,dictionary_bytes,v1,v2,v3,first_id,last_id,min_time,max_time,trailing_bytes\n";
            for(auto&s:segments)o<<s.file<<','<<s.file_bytes<<','<<s.actions<<','<<s.action_bytes<<','<<s.dict_records<<','<<s.dict_bytes<<','<<s.v1<<','<<s.v2<<','<<s.v3<<','<<s.first_id<<','<<s.last_id<<','<<(s.actions?iso_local(s.min_epoch):"")<<','<<(s.actions?iso_local(s.max_epoch):"")<<','<<s.trailing_bytes<<'\n';
        }
        {
            std::vector<std::pair<ChunkKey,TimeStats>> v(chunks.begin(),chunks.end());std::sort(v.begin(),v.end(),[](auto&a,auto&b){return a.second.count>b.second.count;});if(v.size()>10000)v.resize(10000);
            std::ofstream o(outdir/"top_chunks.csv");o<<"rank,world,chunk_x,chunk_z,count,share,storage_bytes,player_actions,automated_actions\n";size_t rank=0;
            for(auto&[k,s]:v)o<<++rank<<','<<csv_escape(name(k.world))<<','<<k.x<<','<<k.z<<','<<s.count<<','<<double(s.count)/std::max<uint64_t>(1,total_actions)<<','<<s.bytes<<','<<s.player_count<<','<<(s.count-s.player_count)<<'\n';
        }
        {
            std::vector<std::pair<PositionKey,BasicStats>> v(hot_positions.begin(),hot_positions.end());std::sort(v.begin(),v.end(),[](auto&a,auto&b){return a.second.count>b.second.count;});if(v.size()>10000)v.resize(10000);
            std::ofstream o(outdir/"hot_positions.csv");o<<"rank,world,x,y,z,count,record_bytes,player_actions\n";size_t rank=0;for(auto&[k,s]:v)o<<++rank<<','<<csv_escape(name(k.world))<<','<<k.x<<','<<k.y<<','<<k.z<<','<<s.count<<','<<s.bytes<<','<<s.player_count<<'\n';
        }
        {
            std::ofstream o(outdir/"top_chunk_details.csv");o<<"world,chunk_x,chunk_z,dimension,value,count\n";
            for(auto&[ck,m]:chunk_actions)for(auto&[id,n]:m)o<<csv_escape(name(ck.world))<<','<<ck.x<<','<<ck.z<<",action,"<<csv_escape(name(id))<<','<<n<<'\n';
            for(auto&[ck,m]:chunk_sources)for(auto&[id,n]:m)o<<csv_escape(name(ck.world))<<','<<ck.x<<','<<ck.z<<",source,"<<csv_escape(name(id))<<','<<n<<'\n';
            for(auto&[ck,m]:chunk_objects)for(auto&[id,n]:m)o<<csv_escape(name(ck.world))<<','<<ck.x<<','<<ck.z<<",object,"<<csv_escape(name(id))<<','<<n<<'\n';
        }
        {
            std::ofstream o(outdir/"top_burst_details.csv");o<<"window_type,window,dimension,value,count\n";
            auto emit=[&](auto& all,const char* dim){for(auto&[key,m]:all)for(auto&[id,n]:m){bool minute=key<0;int64_t bucket=minute?-key-1:key;std::string label=minute?minute_local_from_bucket(bucket):iso_local(bucket-TZ_OFFSET_SECONDS);o<<(minute?"minute":"second")<<','<<label<<','<<dim<<','<<csv_escape(name(id))<<','<<n<<'\n';}};
            emit(burst_actions,"action");emit(burst_sources,"source");emit(burst_objects,"object");
        }
        {
            std::vector<std::pair<UUIDKey,BasicStats>> v(by_player.begin(),by_player.end());std::sort(v.begin(),v.end(),[](auto&a,auto&b){return a.second.count>b.second.count;});
            std::ofstream o(outdir/"players_anonymized.csv");o<<"player_alias,count,share_of_player_actions,record_bytes,extra_bytes,item_quantity\n";for(auto&[u,s]:v)o<<uuid_alias(u)<<','<<s.count<<','<<double(s.count)/std::max<uint64_t>(1,player_actions)<<','<<s.bytes<<','<<s.extra_bytes<<','<<s.item_quantity<<'\n';
        }
        {
            std::vector<TickPeak> v;while(!tick_peaks.empty()){v.push_back(tick_peaks.top());tick_peaks.pop();}std::sort(v.begin(),v.end(),[](auto&a,auto&b){return a.count>b.count;});
            std::ofstream o(outdir/"top_ticks_50ms.csv");o<<"tick_start,count,storage_bytes\n";for(auto&p:v){int64_t sec=p.bucket/20;int tick=int(p.bucket%20);o<<iso_local(sec)<<"+"<<tick*50<<"ms,"<<p.count<<','<<p.bytes<<'\n';}
        }
        {
            std::ofstream o(outdir/"extra_size_histogram.csv");o<<"bin,lower_bytes,upper_bytes,count\n";for(size_t i=0;i<extra_hist.size();++i){uint64_t lo=i?1ULL<<(i-1):0,hi=i?((1ULL<<i)-1):0;o<<i<<','<<lo<<','<<hi<<','<<extra_hist[i]<<'\n';}
        }
        {
            std::ofstream o(outdir/"dictionary_first_use_by_source.csv");
            o << "source,first_use_dictionary_bytes\n";
            std::vector<std::pair<int32_t,uint64_t>> v(dictionary_bytes_by_first_source.begin(), dictionary_bytes_by_first_source.end());
            std::sort(v.begin(),v.end(),[](auto&a,auto&b){return a.second>b.second;});
            for(auto&[id,n]:v)o<<csv_escape(name(id))<<','<<n<<'\n';
        }
        write_dictionary_profile();
        write_state();
        {
            std::ofstream o(outdir/"summary.csv");o<<"metric,value\n";
            auto row=[&](std::string_view k,auto v){o<<k<<','<<v<<'\n';};
            row("snapshot_segment_files",files.size());row("total_file_bytes",total_file_bytes);row("total_actions",total_actions);row("total_action_record_bytes",total_action_bytes);row("dictionary_records",dictionary_records);row("dictionary_bytes",dictionary_bytes);row("extra_data_records",extra_count);row("extra_data_bytes",extra_bytes);row("player_attributed_actions",player_actions);row("automated_actions",total_actions-player_actions);row("item_quantity_logged",item_quantity);row("unique_players",by_player.size());row("unique_chunks",chunks.size());row("estimated_unique_positions",uint64_t(std::llround(unique_positions.estimate())));row("min_time",iso_local(min_epoch));row("max_time",iso_local(max_epoch));row("duration_seconds",max_epoch-min_epoch);row("mean_record_bytes",double(total_action_bytes)/std::max<uint64_t>(1,total_actions));row("scan_seconds",scan_seconds);row("detail_scan_seconds",detail_scan_seconds);row("scan_mib_per_second",double(total_file_bytes)/1048576.0/std::max(0.001,scan_seconds));row("id_gaps",id_gaps);row("id_duplicates",id_duplicates);row("timestamp_reversals",timestamp_reversals);row("invalid_nanos",invalid_nanos);row("invalid_dictionary_references",invalid_dict_refs);row("corrupt_segments",corrupt_segments);row("trailing_bytes",trailing_bytes);
        }
    }

    static std::string usage_label(uint8_t mask) {
        static constexpr std::array<std::pair<uint8_t,const char*>,8> fields{{
            {1,"action"},{2,"world"},{4,"object"},{8,"old_object"},{16,"object_state"},
            {32,"old_object_state"},{64,"source"},{128,"player_name"}
        }};
        std::string out;
        for (auto [bit,label] : fields) if (mask & bit) { if (!out.empty()) out += '|'; out += label; }
        return out.empty() ? "unreferenced" : out;
    }

    void write_dictionary_profile() {
        struct D { uint64_t entries=0,payload=0,record=0,dynamic_entries=0,dynamic_record=0; };
        std::map<uint8_t,D> exact;
        std::array<D,8> fields{};
        std::vector<std::tuple<size_t,int32_t,uint8_t,bool>> largest;
        for (size_t id=1; id<dictionary.size(); ++id) {
            if (dictionary[id].empty()) continue;
            uint8_t mask = id < dictionary_usage.size() ? dictionary_usage[id] : 0;
            uint64_t payload = dictionary[id].size(), record = payload + 9;
            bool dynamic = (mask & (16|32)) && payload > 100 &&
                (dictionary[id].find("UUID") != std::string::npos || dictionary[id].find("Pos:") != std::string::npos);
            auto add=[&](D& d){++d.entries;d.payload+=payload;d.record+=record;if(dynamic){++d.dynamic_entries;d.dynamic_record+=record;}};
            add(exact[mask]);
            for (int i=0;i<8;++i) if (mask & (1u<<i)) add(fields[i]);
            largest.emplace_back(payload,static_cast<int32_t>(id),mask,dynamic);
        }
        std::ofstream o(outdir/"dictionary_profile.csv");
        o<<"profile_type,usage,mask,entries,payload_bytes,record_bytes,dynamic_nbt_entries,dynamic_nbt_record_bytes\n";
        for(auto&[mask,d]:exact)o<<"exact,"<<usage_label(mask)<<','<<unsigned(mask)<<','<<d.entries<<','<<d.payload<<','<<d.record<<','<<d.dynamic_entries<<','<<d.dynamic_record<<'\n';
        for(int i=0;i<8;++i){uint8_t bit=1u<<i;auto&d=fields[i];o<<"field,"<<usage_label(bit)<<','<<unsigned(bit)<<','<<d.entries<<','<<d.payload<<','<<d.record<<','<<d.dynamic_entries<<','<<d.dynamic_record<<'\n';}
        std::sort(largest.begin(),largest.end(),std::greater<>());if(largest.size()>1000)largest.resize(1000);
        std::ofstream t(outdir/"largest_dictionary_entries.csv");t<<"rank,id,payload_bytes,usage,mask,looks_dynamic_nbt\n";size_t rank=0;
        for(auto&[n,id,mask,dynamic]:largest)t<<++rank<<','<<id<<','<<n<<','<<usage_label(mask)<<','<<unsigned(mask)<<','<<(dynamic?1:0)<<'\n';
    }

    void write_state() {
        fs::path path=root/"state.lfds";std::ofstream out(outdir/"state_summary.csv");out<<"metric,value\n";
        if(!fs::exists(path)){out<<"exists,0\n";return;}MappedFile mf(path);Cursor c(mf.data,mf.size);out<<"exists,1\nfile_bytes,"<<mf.size<<'\n';
        if(c.u32()!=STATE_MAGIC||c.u32()!=FORMAT_VERSION||!c.ok){out<<"valid_header,0\n";return;}out<<"valid_header,1\n";
        std::vector<uint8_t> rolled(static_cast<size_t>(max_action_id)+1);uint64_t single=0,ranges=0,range_ids=0,player_records=0,bad_ids=0;std::unordered_set<UUIDKey,UUIDHash> state_players;
        while(c.ok&&c.remaining()){
            uint8_t type=c.u8();if(type==1){int32_t id=c.i32();bool v=c.u8()!=0;++single;if(id>0&&id<=max_action_id)rolled[id]=v;else ++bad_ids;}
            else if(type==3){int32_t start=c.i32(),count=c.i32();bool v=c.u8()!=0;++ranges;if(count>0)range_ids+=count;for(int64_t id=start;id<int64_t(start)+count&&id<=max_action_id;++id){if(id>0)rolled[size_t(id)]=v;else ++bad_ids;}}
            else if(type==2){UUIDKey u{c.u64(),c.u64()};c.utf8();c.i64();c.i32();c.i64();c.i32();++player_records;state_players.insert(u);}
            else {c.ok=false;break;}
        }
        uint64_t final=0;for(uint8_t v:rolled)final+=v!=0;out<<"rollback_single_records,"<<single<<"\nrollback_range_records,"<<ranges<<"\nrollback_ids_in_ranges,"<<range_ids<<"\nfinal_rolled_back_actions,"<<final<<"\nplayer_records,"<<player_records<<"\nunique_state_players,"<<state_players.size()<<"\ninvalid_state_action_ids,"<<bad_ids<<"\ntrailing_or_invalid_bytes,"<<(c.ok?0:c.remaining())<<'\n';
    }
};

int main(int argc,char**argv){
    if(argc!=3){std::cerr<<"usage: irminsul_scan DATA_ROOT OUTPUT_DIR\n";return 2;}
    try{Scanner s(argv[1],argv[2]);if(s.files.empty())throw std::runtime_error("no action segments found");s.first_pass();s.second_pass();s.write_outputs();std::cerr<<"done actions="<<s.total_actions<<" scan="<<s.scan_seconds<<"s detail="<<s.detail_scan_seconds<<"s\n";}
    catch(const std::exception&e){std::cerr<<"error: "<<e.what()<<'\n';return 1;}return 0;
}
