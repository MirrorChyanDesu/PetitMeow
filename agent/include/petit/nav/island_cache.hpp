#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "petit/image.hpp"
#include "petit/nav/nav_types.hpp"
#include "petit/types.hpp"

namespace petit::nav {

inline constexpr std::size_t kMaxIslandIdLen = 96;
inline constexpr std::uint16_t kGridBinVersion = 1;
inline constexpr std::uint16_t kGridBinFlagZlib = 0x0001u;
inline constexpr double kDefaultMinimapMaxHz = 12.0;

// 严格路径穿越校验：拒绝空串、>96 字节、".."、'/'、'\\'、':'、'\0' 及 ASCII 控制字符。
bool is_safe_island_id(std::string_view id);

// 返回 <piRoot>/cache/islands/<island_id>，非法 island_id 返回失败。
Result<std::filesystem::path> island_dir_path(const std::filesystem::path& pi_root,
                                              std::string_view island_id);

// 枚举 <piRoot>/cache/islands/ 下全部合法岛屿目录名（按字典序）。
std::vector<std::string> list_cached_island_ids(const std::filesystem::path& pi_root);

// 原子落盘（写同目录临时文件后替换目标，Windows/POSIX 均安全无半写入）。
Result<bool> atomic_write_bytes(const std::filesystem::path& path,
                                const std::uint8_t* data,
                                std::size_t size);
Result<bool> atomic_write_text(const std::filesystem::path& path, std::string_view text);

// 纯自包含 C++20 PNG 编码器（支持 Gray8 / BGR24->RGB / BGRA32->RGBA；
// 启用 PETIT_HAS_ZLIB 时走 zlib 压缩，否则回退标准 RFC 1950/1951 无压缩 stored block）。
Result<std::vector<std::uint8_t>> encode_png_bytes(const ImageView& img);
Result<bool> save_png_file(const std::filesystem::path& path, const ImageView& img);

// grid.bin 编解码（magic "PMGD", version 1, flags, w, h, tile_size_px, payload_size, payload）。
Result<std::vector<std::uint8_t>> encode_grid_bin(const GridData& grid, bool compress = true);
Result<GridData> decode_grid_bin(const std::uint8_t* data, std::size_t size);
Result<bool> save_grid_bin(const std::filesystem::path& path,
                           const GridData& grid,
                           bool compress = true);
Result<GridData> load_grid_bin(const std::filesystem::path& path);

// JSON 文件读写（schema 与 Android Kotlin IslandMapModels.kt 1:1 保持一致）。
Result<bool> save_island_meta(const std::filesystem::path& path, const IslandMeta& meta);
Result<IslandMeta> load_island_meta(const std::filesystem::path& path);

Result<bool> save_map_objects(const std::filesystem::path& path,
                              const std::vector<MapObject>& objects);
Result<std::vector<MapObject>> load_map_objects(const std::filesystem::path& path);

Result<bool> save_user_overrides(const std::filesystem::path& path,
                                 const UserMapOverrides& overrides);
Result<UserMapOverrides> load_user_overrides(const std::filesystem::path& path);

// 零重启热重载：当 <island_dir>/user_overrides.json 的 revision > current_revision 且解析成功时，
// 刷新 out_overrides 与 current_revision 并返回 true；文件缺失或半写入保持原状态返回 false。
bool poll_overrides_if_updated(const std::filesystem::path& island_dir,
                               std::int64_t& current_revision,
                               UserMapOverrides& out_overrides);

Result<bool> save_calibration(const std::filesystem::path& path, const CalibrationData& calib);
Result<CalibrationData> load_calibration(const std::filesystem::path& path);

// 按 UTC+8 06:00 服务端每日重置计算日期键 "YYYY-MM-DD"（纯算术实现，线程安全）。
std::string compute_game_day_key_utc8(std::int64_t epoch_sec);

Result<bool> save_daily_progress(const std::filesystem::path& path, const DailyProgress& progress);
// 若传入非空 expected_game_day 且磁盘记录为旧日期，返回清空后的新日进度。
Result<DailyProgress> load_daily_progress(const std::filesystem::path& path,
                                          std::string_view expected_game_day = {});

Result<bool> save_minimap_state(const std::filesystem::path& path,
                                const MinimapStateSnapshot& snap);
Result<MinimapStateSnapshot> load_minimap_state(const std::filesystem::path& path);

// 识别损坏或退化的单帧残图缓存（非法尺寸、单屏 0 树等），防止拿残图盲目导航。
bool is_degenerate_island_cache(const IslandMeta& meta,
                                const std::vector<MapObject>& objects,
                                int stitched_tiles = 0);

// 限频（默认 <= 12 Hz）原子快照写出器，避免运行期频繁刷盘拖慢移动端 IO。
class MinimapStateWriter {
public:
    explicit MinimapStateWriter(std::filesystem::path path,
                                double max_hz = kDefaultMinimapMaxHz);

    const std::filesystem::path& path() const { return path_; }
    double min_interval_s() const { return min_interval_s_; }
    int write_count() const { return write_count_; }

    // 若距上次写入不足 min_interval_s 且 force == false，跳过并返回 true（out_written=false）。
    Result<bool> publish(const MinimapStateSnapshot& snap,
                         double now_s,
                         bool force = false,
                         bool* out_written = nullptr);

private:
    std::filesystem::path path_;
    double min_interval_s_ = 1.0 / kDefaultMinimapMaxHz;
    double last_write_s_ = -1e18;
    int write_count_ = 0;
};

} // namespace petit::nav
