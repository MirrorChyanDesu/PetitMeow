#include "petit/nav/island_cache.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <system_error>

#ifdef PETIT_HAS_ZLIB
#include <zlib.h>
#endif

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "petit/json_lite.hpp"

namespace petit::nav {

namespace {

namespace fs = std::filesystem;

constexpr std::uint8_t kPngSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
constexpr std::uint8_t kGridMagic[4] = {'P', 'M', 'G', 'D'};
constexpr std::size_t kGridHeaderBytes = 24;
constexpr std::uint32_t kMaxGridDim = 8192;
constexpr std::size_t kMaxGridCells = 16u * 1024u * 1024u;

std::atomic<std::uint64_t> g_tmp_counter{1};

void append_be32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

void append_le16(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
}

void append_le32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
}

std::uint16_t read_le16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}

std::uint32_t read_le32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

#ifndef PETIT_HAS_ZLIB
std::uint32_t read_be32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}
#endif

const std::array<std::uint32_t, 256>& crc32_table() {
    static const std::array<std::uint32_t, 256> kTable = []() {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t n = 0; n < 256; ++n) {
            std::uint32_t c = n;
            for (int k = 0; k < 8; ++k) {
                c = ((c & 1u) != 0) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            t[n] = c;
        }
        return t;
    }();
    return kTable;
}

std::uint32_t compute_crc32(const std::uint8_t* data, std::size_t len, std::uint32_t seed = 0) {
    const auto& tbl = crc32_table();
    std::uint32_t c = seed ^ 0xFFFFFFFFu;
    for (std::size_t i = 0; i < len; ++i) {
        c = tbl[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFu;
}

#ifndef PETIT_HAS_ZLIB
std::uint32_t compute_adler32(const std::uint8_t* data, std::size_t len) {
    constexpr std::uint32_t kMod = 65521u;
    std::uint32_t s1 = 1u;
    std::uint32_t s2 = 0u;
    for (std::size_t i = 0; i < len; ++i) {
        s1 += data[i];
        if (s1 >= kMod) {
            s1 -= kMod;
        }
        s2 += s1;
        if (s2 >= kMod) {
            s2 -= kMod;
        }
    }
    return (s2 << 16) | s1;
}

// RFC 1950 zlib 容器 + RFC 1951 无压缩 DEFLATE stored block（无 zlib 链接时的标准回退）。
std::vector<std::uint8_t> zlib_encode_stored(const std::uint8_t* data, std::size_t len) {
    constexpr std::size_t kMaxBlock = 65535u;
    const std::size_t nblocks = std::max<std::size_t>(1, (len + kMaxBlock - 1u) / kMaxBlock);
    std::vector<std::uint8_t> out;
    out.reserve(2u + len + nblocks * 5u + 4u);
    out.push_back(0x78u); // CMF: DEFLATE, 32K window
    out.push_back(0x01u); // FLG: FCHECK valid (0x7801 % 31 == 0)

    std::size_t off = 0;
    do {
        const std::size_t chunk = std::min(kMaxBlock, len - off);
        const bool is_final = (off + chunk) >= len;
        out.push_back(is_final ? 0x01u : 0x00u); // BFINAL + BTYPE=00 (stored)
        const auto clen = static_cast<std::uint16_t>(chunk);
        const auto nlen = static_cast<std::uint16_t>(~clen);
        append_le16(out, clen);
        append_le16(out, nlen);
        if (chunk > 0) {
            out.insert(out.end(), data + off, data + off + chunk);
        }
        off += chunk;
    } while (off < len);

    append_be32(out, compute_adler32(data, len));
    return out;
}

Result<std::vector<std::uint8_t>> zlib_decode_stored(const std::uint8_t* src,
                                                     std::size_t src_len,
                                                     std::size_t expected_len) {
    if (src_len < 6u) {
        return Result<std::vector<std::uint8_t>>::failure("zlib 数据流过短");
    }
    const std::uint16_t hdr = (static_cast<std::uint16_t>(src[0]) << 8) | src[1];
    if ((src[0] & 0x0Fu) != 8u || (hdr % 31u) != 0u || (src[1] & 0x20u) != 0u) {
        return Result<std::vector<std::uint8_t>>::failure("zlib 头部校验失败");
    }
    std::vector<std::uint8_t> out;
    out.reserve(expected_len);
    std::size_t pos = 2u;
    bool final_blk = false;
    while (!final_blk) {
        if (pos + 5u > src_len - 4u) {
            return Result<std::vector<std::uint8_t>>::failure("zlib stored block 截断");
        }
        const std::uint8_t bhdr = src[pos++];
        final_blk = (bhdr & 0x01u) != 0u;
        const std::uint8_t btype = static_cast<std::uint8_t>((bhdr >> 1) & 0x03u);
        if (btype != 0u) {
            return Result<std::vector<std::uint8_t>>::failure(
                "当前构建未启用 PETIT_HAS_ZLIB，无法解压 Huffman DEFLATE grid.bin");
        }
        const std::uint16_t clen = read_le16(src + pos);
        const std::uint16_t nlen = read_le16(src + pos + 2u);
        pos += 4u;
        if (static_cast<std::uint16_t>(clen ^ 0xFFFFu) != nlen) {
            return Result<std::vector<std::uint8_t>>::failure("zlib stored block 长度反码错误");
        }
        if (pos + clen > src_len - 4u || out.size() + clen > kMaxGridCells) {
            return Result<std::vector<std::uint8_t>>::failure("zlib stored block 越界");
        }
        out.insert(out.end(), src + pos, src + pos + clen);
        pos += clen;
    }
    if (pos + 4u != src_len) {
        return Result<std::vector<std::uint8_t>>::failure("zlib 尾部长度不匹配");
    }
    const std::uint32_t expected_adler = read_be32(src + pos);
    if (compute_adler32(out.data(), out.size()) != expected_adler) {
        return Result<std::vector<std::uint8_t>>::failure("zlib Adler-32 校验失败");
    }
    return Result<std::vector<std::uint8_t>>::success(std::move(out));
}
#endif

Result<std::vector<std::uint8_t>> zlib_compress_buf(const std::uint8_t* data, std::size_t len) {
#ifdef PETIT_HAS_ZLIB
    if (len > static_cast<std::size_t>(std::numeric_limits<uLong>::max())) {
        return Result<std::vector<std::uint8_t>>::failure("待压缩缓冲过大");
    }
    uLongf dst_len = compressBound(static_cast<uLong>(len));
    std::vector<std::uint8_t> out(static_cast<std::size_t>(dst_len));
    const int rc = compress2(out.data(), &dst_len, data, static_cast<uLong>(len), Z_DEFAULT_COMPRESSION);
    if (rc != Z_OK) {
        return Result<std::vector<std::uint8_t>>::failure("zlib compress2 失败");
    }
    out.resize(static_cast<std::size_t>(dst_len));
    return Result<std::vector<std::uint8_t>>::success(std::move(out));
#else
    return Result<std::vector<std::uint8_t>>::success(zlib_encode_stored(data, len));
#endif
}

Result<std::vector<std::uint8_t>> zlib_decompress_buf(const std::uint8_t* src,
                                                      std::size_t src_len,
                                                      std::size_t expected_len) {
#ifdef PETIT_HAS_ZLIB
    if (expected_len > kMaxGridCells) {
        return Result<std::vector<std::uint8_t>>::failure("grid.bin 解压尺寸超出安全上限");
    }
    std::vector<std::uint8_t> out(expected_len);
    uLongf dst_len = static_cast<uLongf>(expected_len);
    const int rc = uncompress(out.data(), &dst_len, src, static_cast<uLong>(src_len));
    if (rc != Z_OK || static_cast<std::size_t>(dst_len) != expected_len) {
        return Result<std::vector<std::uint8_t>>::failure("zlib uncompress 失败或尺寸不符");
    }
    return Result<std::vector<std::uint8_t>>::success(std::move(out));
#else
    return zlib_decode_stored(src, src_len, expected_len);
#endif
}

void append_png_chunk(std::vector<std::uint8_t>& out,
                      const char type[4],
                      const std::uint8_t* data,
                      std::size_t len) {
    append_be32(out, static_cast<std::uint32_t>(len));
    const std::uint8_t tbytes[4] = {
        static_cast<std::uint8_t>(type[0]),
        static_cast<std::uint8_t>(type[1]),
        static_cast<std::uint8_t>(type[2]),
        static_cast<std::uint8_t>(type[3]),
    };
    out.insert(out.end(), tbytes, tbytes + 4);
    if (len > 0 && data != nullptr) {
        out.insert(out.end(), data, data + len);
    }
    std::uint32_t crc = compute_crc32(tbytes, 4, 0);
    if (len > 0 && data != nullptr) {
        crc = compute_crc32(data, len, crc);
    }
    append_be32(out, crc);
}

Result<std::string> read_text_file(const fs::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        return Result<std::string>::failure("无法打开文件: " + path.string());
    }
    std::string text((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    if (ifs.bad()) {
        return Result<std::string>::failure("读取文件失败: " + path.string());
    }
    return Result<std::string>::success(std::move(text));
}

Result<std::vector<std::uint8_t>> read_binary_file(const fs::path& path) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        return Result<std::vector<std::uint8_t>>::failure("无法打开二进制文件: " + path.string());
    }
    const auto sz = ifs.tellg();
    if (sz < 0) {
        return Result<std::vector<std::uint8_t>>::failure("获取文件大小失败: " + path.string());
    }
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    if (!buf.empty()) {
        ifs.read(reinterpret_cast<char*>(buf.data()), sz);
        if (!ifs) {
            return Result<std::vector<std::uint8_t>>::failure("读取二进制文件截断: " + path.string());
        }
    }
    return Result<std::vector<std::uint8_t>>::success(std::move(buf));
}

JsonValue to_json_string_array(const std::vector<std::string>& items) {
    JsonValue arr = JsonValue::array();
    for (const auto& s : items) {
        arr.push_back(JsonValue(s));
    }
    return arr;
}

void read_string_array(const JsonValue* node, std::vector<std::string>& out) {
    out.clear();
    if (node == nullptr || !node->is_array()) {
        return;
    }
    for (const auto& v : node->as_array()) {
        if (v.is_string()) {
            out.push_back(v.as_string());
        }
    }
}

JsonValue zone_to_json(const MapZone& z) {
    JsonValue o = JsonValue::object();
    o.set("id", z.id);
    o.set("label", z.label);
    o.set("x", z.x);
    o.set("y", z.y);
    o.set("w", z.w);
    o.set("h", z.h);
    o.set("tasks", to_json_string_array(z.tasks));
    return o;
}

void read_zones(const JsonValue* node, std::vector<MapZone>& out) {
    out.clear();
    if (node == nullptr || !node->is_array()) {
        return;
    }
    for (const auto& v : node->as_array()) {
        if (!v.is_object()) {
            continue;
        }
        MapZone z{};
        if (const auto* f = v.find("id")) z.id = f->as_string_or("");
        if (const auto* f = v.find("label")) z.label = f->as_string_or("");
        if (const auto* f = v.find("x")) z.x = f->as_double(0.0);
        if (const auto* f = v.find("y")) z.y = f->as_double(0.0);
        if (const auto* f = v.find("w")) z.w = f->as_double(0.0);
        if (const auto* f = v.find("h")) z.h = f->as_double(0.0);
        read_string_array(v.find("tasks"), z.tasks);
        out.push_back(std::move(z));
    }
}

} // namespace

bool is_safe_island_id(std::string_view id) {
    if (id.empty() || id.size() > kMaxIslandIdLen) {
        return false;
    }
    if (id == "." || id == "..") {
        return false;
    }
    if (id.find("..") != std::string_view::npos) {
        return false;
    }
    for (char ch : id) {
        const auto uc = static_cast<unsigned char>(ch);
        if (ch == '/' || ch == '\\' || ch == ':' || ch == '\0' || uc < 0x20u || uc == 0x7Fu) {
            return false;
        }
    }
    return true;
}

Result<fs::path> island_dir_path(const fs::path& pi_root, std::string_view island_id) {
    if (!is_safe_island_id(island_id)) {
        return Result<fs::path>::failure("非法 island_id（拒绝路径穿越或超长字符）");
    }
    return Result<fs::path>::success(pi_root / "cache" / "islands" / std::string(island_id));
}

std::vector<std::string> list_cached_island_ids(const fs::path& pi_root) {
    std::vector<std::string> ids;
    const fs::path base = pi_root / "cache" / "islands";
    std::error_code ec;
    if (!fs::exists(base, ec) || !fs::is_directory(base, ec)) {
        return ids;
    }
    for (const auto& entry : fs::directory_iterator(base, ec)) {
        if (ec) {
            break;
        }
        if (!entry.is_directory(ec)) {
            continue;
        }
        const std::string name = entry.path().filename().string();
        if (is_safe_island_id(name)) {
            ids.push_back(name);
        }
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

Result<bool> atomic_write_bytes(const fs::path& path,
                                const std::uint8_t* data,
                                std::size_t size) {
    if (path.empty()) {
        return Result<bool>::failure("atomic_write_bytes: 目标路径为空");
    }
    std::error_code ec;
    if (path.has_parent_path()) {
        fs::create_directories(path.parent_path(), ec);
        if (ec) {
            return Result<bool>::failure("创建父目录失败: " + path.parent_path().string() + " (" + ec.message() + ")");
        }
    }

    const std::uint64_t seq = g_tmp_counter.fetch_add(1, std::memory_order_relaxed);
    fs::path tmp = path;
    tmp += ".tmp." + std::to_string(seq);

    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return Result<bool>::failure("无法创建临时文件: " + tmp.string());
        }
        if (size > 0 && data != nullptr) {
            ofs.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
        }
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            fs::remove(tmp, ec);
            return Result<bool>::failure("写入临时文件失败: " + tmp.string());
        }
    }

#ifdef _WIN32
    // Windows 下 std::filesystem::rename 在部分 MinGW 运行时不会覆盖已存在目标，使用 MoveFileExW 保证原子替换。
    const std::wstring wtmp = tmp.wstring();
    const std::wstring wdst = path.wstring();
    if (!MoveFileExW(wtmp.c_str(), wdst.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD err = GetLastError();
        fs::remove(tmp, ec);
        return Result<bool>::failure("MoveFileExW 替换失败 (err=" + std::to_string(err) + "): " + path.string());
    }
#else
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return Result<bool>::failure("rename 替换失败: " + path.string() + " (" + ec.message() + ")");
    }
#endif
    return Result<bool>::success(true);
}

Result<bool> atomic_write_text(const fs::path& path, std::string_view text) {
    return atomic_write_bytes(path,
                              reinterpret_cast<const std::uint8_t*>(text.data()),
                              text.size());
}

Result<std::vector<std::uint8_t>> encode_png_bytes(const ImageView& img) {
    if (img.empty()) {
        return Result<std::vector<std::uint8_t>>::failure("encode_png_bytes: 图像为空");
    }
    const int ch = img.channels();
    std::uint8_t color_type = 2;
    if (ch == 1) {
        color_type = 0; // Grayscale
    } else if (ch == 3) {
        color_type = 2; // RGB
    } else if (ch == 4) {
        color_type = 6; // RGBA
    } else {
        return Result<std::vector<std::uint8_t>>::failure("encode_png_bytes: 仅支持 1/3/4 通道图像");
    }

    const int w = img.width();
    const int h = img.height();
    const std::size_t row_bytes = static_cast<std::size_t>(w) * static_cast<std::size_t>(ch);
    std::vector<std::uint8_t> raw(static_cast<std::size_t>(h) * (1u + row_bytes));

    for (int y = 0; y < h; ++y) {
        const std::uint8_t* sr = img.row(y);
        std::uint8_t* dr = raw.data() + static_cast<std::size_t>(y) * (1u + row_bytes);
        dr[0] = 0; // filter type None
        std::uint8_t* px = dr + 1;
        if (ch == 1) {
            std::memcpy(px, sr, row_bytes);
        } else if (ch == 3) {
            // BGR24 -> RGB24
            for (int x = 0; x < w; ++x) {
                const auto off = static_cast<std::size_t>(x) * 3u;
                px[off + 0] = sr[off + 2];
                px[off + 1] = sr[off + 1];
                px[off + 2] = sr[off + 0];
            }
        } else {
            // BGRA32 -> RGBA32
            for (int x = 0; x < w; ++x) {
                const auto off = static_cast<std::size_t>(x) * 4u;
                px[off + 0] = sr[off + 2];
                px[off + 1] = sr[off + 1];
                px[off + 2] = sr[off + 0];
                px[off + 3] = sr[off + 3];
            }
        }
    }

    auto idat = zlib_compress_buf(raw.data(), raw.size());
    if (!idat.ok()) {
        return Result<std::vector<std::uint8_t>>::failure(idat.error);
    }

    std::vector<std::uint8_t> ihdr;
    ihdr.reserve(13);
    append_be32(ihdr, static_cast<std::uint32_t>(w));
    append_be32(ihdr, static_cast<std::uint32_t>(h));
    ihdr.push_back(8);          // bit depth
    ihdr.push_back(color_type); // color type
    ihdr.push_back(0);          // compression
    ihdr.push_back(0);          // filter
    ihdr.push_back(0);          // interlace

    std::vector<std::uint8_t> png;
    png.reserve(8u + 25u + idat.value.size() + 12u + 12u);
    png.insert(png.end(), kPngSig, kPngSig + 8);
    append_png_chunk(png, "IHDR", ihdr.data(), ihdr.size());
    append_png_chunk(png, "IDAT", idat.value.data(), idat.value.size());
    append_png_chunk(png, "IEND", nullptr, 0);
    return Result<std::vector<std::uint8_t>>::success(std::move(png));
}

Result<bool> save_png_file(const fs::path& path, const ImageView& img) {
    auto bytes = encode_png_bytes(img);
    if (!bytes.ok()) {
        return Result<bool>::failure(bytes.error);
    }
    return atomic_write_bytes(path, bytes.value.data(), bytes.value.size());
}

Result<std::vector<std::uint8_t>> encode_grid_bin(const GridData& grid, bool compress) {
    if (grid.empty()) {
        return Result<std::vector<std::uint8_t>>::failure("encode_grid_bin: 栅格为空");
    }
    if (static_cast<std::uint32_t>(grid.width) > kMaxGridDim ||
        static_cast<std::uint32_t>(grid.height) > kMaxGridDim ||
        grid.cells.size() > kMaxGridCells) {
        return Result<std::vector<std::uint8_t>>::failure("encode_grid_bin: 栅格尺寸超出安全上限");
    }

    std::uint16_t flags = 0;
    std::vector<std::uint8_t> payload;
    if (compress) {
        auto zres = zlib_compress_buf(grid.cells.data(), grid.cells.size());
        if (!zres.ok()) {
            return Result<std::vector<std::uint8_t>>::failure(zres.error);
        }
        flags |= kGridBinFlagZlib;
        payload = std::move(zres.value);
    } else {
        payload = grid.cells;
    }

    const float tile_px_f = static_cast<float>(grid.tile_size_px);
    std::uint32_t tile_px_bits = 0;
    std::memcpy(&tile_px_bits, &tile_px_f, sizeof(tile_px_bits));

    std::vector<std::uint8_t> out;
    out.reserve(kGridHeaderBytes + payload.size());
    out.insert(out.end(), kGridMagic, kGridMagic + 4);
    append_le16(out, kGridBinVersion);
    append_le16(out, flags);
    append_le32(out, static_cast<std::uint32_t>(grid.width));
    append_le32(out, static_cast<std::uint32_t>(grid.height));
    append_le32(out, tile_px_bits);
    append_le32(out, static_cast<std::uint32_t>(payload.size()));
    out.insert(out.end(), payload.begin(), payload.end());
    return Result<std::vector<std::uint8_t>>::success(std::move(out));
}

Result<GridData> decode_grid_bin(const std::uint8_t* data, std::size_t size) {
    if (data == nullptr || size < kGridHeaderBytes) {
        return Result<GridData>::failure("decode_grid_bin: 文件头不足 24 字节");
    }
    if (std::memcmp(data, kGridMagic, 4) != 0) {
        return Result<GridData>::failure("decode_grid_bin: magic 不是 PMGD");
    }
    const std::uint16_t ver = read_le16(data + 4);
    if (ver != kGridBinVersion) {
        return Result<GridData>::failure("decode_grid_bin: 不支持的版本 " + std::to_string(ver));
    }
    const std::uint16_t flags = read_le16(data + 6);
    const std::uint32_t w = read_le32(data + 8);
    const std::uint32_t h = read_le32(data + 12);
    const std::uint32_t tile_bits = read_le32(data + 16);
    const std::uint32_t payload_sz = read_le32(data + 20);
    if (w == 0 || h == 0 || w > kMaxGridDim || h > kMaxGridDim) {
        return Result<GridData>::failure("decode_grid_bin: 栅格宽高非法");
    }
    const std::size_t expected = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    if (expected > kMaxGridCells) {
        return Result<GridData>::failure("decode_grid_bin: 栅格总单元数超限");
    }
    if (kGridHeaderBytes + static_cast<std::size_t>(payload_sz) != size) {
        return Result<GridData>::failure("decode_grid_bin: payload 长度与文件大小不符");
    }

    float tile_px_f = 32.0f;
    std::memcpy(&tile_px_f, &tile_bits, sizeof(tile_px_f));
    if (!std::isfinite(tile_px_f) || tile_px_f <= 0.0f) {
        return Result<GridData>::failure("decode_grid_bin: tile_size_px 非法");
    }

    GridData grid{};
    grid.width = static_cast<int>(w);
    grid.height = static_cast<int>(h);
    grid.tile_size_px = static_cast<double>(tile_px_f);
    if ((flags & kGridBinFlagZlib) != 0u) {
        auto dec = zlib_decompress_buf(data + kGridHeaderBytes, payload_sz, expected);
        if (!dec.ok()) {
            return Result<GridData>::failure(dec.error);
        }
        grid.cells = std::move(dec.value);
    } else {
        if (payload_sz != expected) {
            return Result<GridData>::failure("decode_grid_bin: 未压缩 payload 长度不匹配");
        }
        grid.cells.assign(data + kGridHeaderBytes, data + kGridHeaderBytes + payload_sz);
    }
    return Result<GridData>::success(std::move(grid));
}

Result<bool> save_grid_bin(const fs::path& path, const GridData& grid, bool compress) {
    auto encoded = encode_grid_bin(grid, compress);
    if (!encoded.ok()) {
        return Result<bool>::failure(encoded.error);
    }
    return atomic_write_bytes(path, encoded.value.data(), encoded.value.size());
}

Result<GridData> load_grid_bin(const fs::path& path) {
    auto raw = read_binary_file(path);
    if (!raw.ok()) {
        return Result<GridData>::failure(raw.error);
    }
    return decode_grid_bin(raw.value.data(), raw.value.size());
}

Result<bool> save_island_meta(const fs::path& path, const IslandMeta& meta) {
    JsonValue obj = JsonValue::object();
    obj.set("island_id", meta.island_id);
    obj.set("display_name", meta.display_name);
    obj.set("center_dhash", meta.center_dhash);
    obj.set("tile_size_px", meta.tile_size_px);
    obj.set("grid_w", meta.grid_w);
    obj.set("grid_h", meta.grid_h);
    obj.set("origin_px_x", meta.origin_px_x);
    obj.set("origin_px_y", meta.origin_px_y);
    obj.set("pano_w", meta.pano_w);
    obj.set("pano_h", meta.pano_h);
    obj.set("use_spherical_unwarp", meta.use_spherical_unwarp);
    JsonValue harr = JsonValue::array();
    for (double v : meta.h_rect.m) {
        harr.push_back(JsonValue(v));
    }
    obj.set("h_rect", std::move(harr));
    // 与 Kotlin IslandMeta.updatedAt (String) 1:1 对齐：输出可字典序排序的 ISO-8601 UTC 字符串。
    if (meta.updated_at > 0) {
        constexpr std::int64_t kDaySec = 86400;
        std::int64_t z = meta.updated_at / kDaySec;
        std::int64_t rem = meta.updated_at % kDaySec;
        if (rem < 0) {
            rem += kDaySec;
            --z;
        }
        z += 719468;
        const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
        const auto doe = static_cast<std::uint64_t>(z - era * 146097);
        const std::uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
        std::int64_t y = static_cast<std::int64_t>(yoe) + era * 400;
        const std::uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
        const std::uint64_t mp = (5 * doy + 2) / 153;
        const std::uint64_t d = doy - (153 * mp + 2) / 5 + 1;
        const std::uint64_t m = mp + (mp < 10 ? 3 : static_cast<std::uint64_t>(-9));
        y += (m <= 2) ? 1 : 0;
        const unsigned hh = static_cast<unsigned>(rem / 3600);
        const unsigned mm = static_cast<unsigned>((rem % 3600) / 60);
        const unsigned ss = static_cast<unsigned>(rem % 60);
        char iso[40];
        std::snprintf(iso, sizeof(iso), "%04lld-%02u-%02uT%02u:%02u:%02uZ",
                      static_cast<long long>(y), static_cast<unsigned>(m),
                      static_cast<unsigned>(d), hh, mm, ss);
        obj.set("updated_at", std::string(iso));
    } else {
        obj.set("updated_at", std::string());
    }
    return atomic_write_text(path, obj.dump());
}

Result<IslandMeta> load_island_meta(const fs::path& path) {
    auto txt = read_text_file(path);
    if (!txt.ok()) {
        return Result<IslandMeta>::failure(txt.error);
    }
    auto parsed = parse_json(txt.value);
    if (!parsed.ok() || !parsed.value.is_object()) {
        return Result<IslandMeta>::failure("pano_meta.json 解析失败: " + parsed.error);
    }
    const auto& o = parsed.value;
    IslandMeta m{};
    if (const auto* f = o.find("island_id")) m.island_id = f->as_string_or("");
    if (const auto* f = o.find("display_name")) m.display_name = f->as_string_or("");
    if (const auto* f = o.find("center_dhash")) m.center_dhash = f->as_string_or("");
    if (const auto* f = o.find("tile_size_px")) m.tile_size_px = f->as_double(32.0);
    if (const auto* f = o.find("grid_w")) m.grid_w = f->as_int(0);
    if (const auto* f = o.find("grid_h")) m.grid_h = f->as_int(0);
    if (const auto* f = o.find("origin_px_x")) m.origin_px_x = f->as_double(0.0);
    if (const auto* f = o.find("origin_px_y")) m.origin_px_y = f->as_double(0.0);
    if (const auto* f = o.find("pano_w")) m.pano_w = f->as_int(0);
    if (const auto* f = o.find("pano_h")) m.pano_h = f->as_int(0);
    if (const auto* f = o.find("use_spherical_unwarp"); f != nullptr && f->is_bool()) {
        m.use_spherical_unwarp = f->as_bool(false);
    }
    if (const auto* f = o.find("updated_at")) {
        if (f->is_number()) {
            m.updated_at = f->as_int64(0);
        } else if (f->is_string() && !f->as_string().empty()) {
            const std::string& s = f->as_string();
            long long y = 0;
            unsigned mo = 0, d = 0, hh = 0, mm = 0, ss = 0;
            if (std::sscanf(s.c_str(), "%lld-%u-%uT%u:%u:%u", &y, &mo, &d, &hh, &mm, &ss) == 6 &&
                mo >= 1 && mo <= 12 && d >= 1 && d <= 31) {
                y -= (mo <= 2) ? 1 : 0;
                const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
                const auto yoe = static_cast<std::uint64_t>(y - era * 400);
                const std::uint64_t doy = (153u * (mo + (mo > 2 ? static_cast<unsigned>(-3) : 9u)) + 2u) / 5u + d - 1u;
                const std::uint64_t doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
                const std::int64_t days = era * 146097 + static_cast<std::int64_t>(doe) - 719468;
                m.updated_at = days * 86400LL + static_cast<std::int64_t>(hh * 3600u + mm * 60u + ss);
            } else {
                long long raw_sec = 0;
                if (std::sscanf(s.c_str(), "%lld", &raw_sec) == 1) {
                    m.updated_at = static_cast<std::int64_t>(raw_sec);
                }
            }
        }
    }
    if (const auto* f = o.find("h_rect"); f != nullptr && f->is_array() && f->as_array().size() == 9) {
        for (std::size_t i = 0; i < 9; ++i) {
            m.h_rect.m[i] = f->as_array()[i].as_double((i % 4 == 0) ? 1.0 : 0.0);
        }
    }
    return Result<IslandMeta>::success(std::move(m));
}

Result<bool> save_map_objects(const fs::path& path, const std::vector<MapObject>& objects) {
    JsonValue arr = JsonValue::array();
    for (const auto& obj : objects) {
        JsonValue item = JsonValue::object();
        item.set("id", obj.id);
        item.set("species", obj.species);
        item.set("has_fruit_now", obj.has_fruit_now);
        item.set("x", obj.x);
        item.set("y", obj.y);
        item.set("trunk_x", obj.trunk_x);
        item.set("trunk_y", obj.trunk_y);
        item.set("approach_x", obj.approach_x);
        item.set("approach_y", obj.approach_y);
        item.set("face_yaw_deg", obj.face_yaw_deg);
        item.set("confidence", obj.confidence);
        item.set("dot_count", obj.dot_count);
        item.set("detector", obj.detector);
        item.set("removed", obj.removed);
        arr.push_back(std::move(item));
    }
    return atomic_write_text(path, arr.dump());
}

Result<std::vector<MapObject>> load_map_objects(const fs::path& path) {
    auto txt = read_text_file(path);
    if (!txt.ok()) {
        return Result<std::vector<MapObject>>::failure(txt.error);
    }
    auto parsed = parse_json(txt.value);
    if (!parsed.ok()) {
        return Result<std::vector<MapObject>>::failure("objects.json 解析失败: " + parsed.error);
    }
    const JsonValue* arr_node = nullptr;
    if (parsed.value.is_array()) {
        arr_node = &parsed.value;
    } else if (parsed.value.is_object()) {
        arr_node = parsed.value.find("objects");
    }
    if (arr_node == nullptr || !arr_node->is_array()) {
        return Result<std::vector<MapObject>>::failure("objects.json 须为数组或含 objects 数组字段");
    }
    std::vector<MapObject> out;
    out.reserve(arr_node->as_array().size());
    for (const auto& v : arr_node->as_array()) {
        if (!v.is_object()) {
            continue;
        }
        MapObject m{};
        if (const auto* f = v.find("id")) m.id = f->as_string_or("");
        if (const auto* f = v.find("species")) m.species = f->as_string_or("plain");
        if (const auto* f = v.find("has_fruit_now")) m.has_fruit_now = f->as_bool(false);
        if (const auto* f = v.find("x")) m.x = f->as_double(0.0);
        if (const auto* f = v.find("y")) m.y = f->as_double(0.0);
        m.trunk_x = m.x;
        m.trunk_y = m.y;
        m.approach_x = m.x;
        m.approach_y = m.y;
        if (const auto* f = v.find("trunk_x")) m.trunk_x = f->as_double(m.x);
        if (const auto* f = v.find("trunk_y")) m.trunk_y = f->as_double(m.y);
        if (const auto* f = v.find("approach_x")) m.approach_x = f->as_double(m.x);
        if (const auto* f = v.find("approach_y")) m.approach_y = f->as_double(m.y);
        if (const auto* f = v.find("face_yaw_deg")) m.face_yaw_deg = f->as_double(0.0);
        if (const auto* f = v.find("confidence")) m.confidence = f->as_double(1.0);
        if (const auto* f = v.find("dot_count")) m.dot_count = f->as_int(0);
        if (const auto* f = v.find("detector")) m.detector = f->as_string_or("classical_voxel_v1");
        if (const auto* f = v.find("removed")) m.removed = f->as_bool(false);
        out.push_back(std::move(m));
    }
    return Result<std::vector<MapObject>>::success(std::move(out));
}

Result<bool> save_user_overrides(const fs::path& path, const UserMapOverrides& ov) {
    JsonValue root = JsonValue::object();
    root.set("schema_version", ov.schema_version);
    root.set("revision", ov.revision);
    root.set("island_id", ov.island_id);
    root.set("zone_mode", ov.zone_mode.empty() ? std::string("include_only_if_nonempty") : ov.zone_mode);

    JsonValue inc = JsonValue::array();
    for (const auto& z : ov.include_zones) {
        inc.push_back(zone_to_json(z));
    }
    root.set("include_zones", std::move(inc));

    JsonValue exc = JsonValue::array();
    for (const auto& z : ov.exclude_zones) {
        exc.push_back(zone_to_json(z));
    }
    root.set("exclude_zones", std::move(exc));

    root.set("excluded_ids", to_json_string_array(ov.excluded_ids));
    root.set("force_included_ids", to_json_string_array(ov.force_included_ids));

    JsonValue cnodes = JsonValue::array();
    for (const auto& n : ov.custom_nodes) {
        JsonValue item = JsonValue::object();
        item.set("id", n.id);
        item.set("species", n.species);
        item.set("x", n.x);
        item.set("y", n.y);
        item.set("note", n.note);
        cnodes.push_back(std::move(item));
    }
    root.set("custom_nodes", std::move(cnodes));

    JsonValue tov = JsonValue::object();
    for (const auto& [k, v] : ov.type_overrides) {
        tov.set(k, v);
    }
    root.set("type_overrides", std::move(tov));

    JsonValue cov = JsonValue::array();
    for (const auto& c : ov.cell_overrides) {
        JsonValue item = JsonValue::object();
        item.set("gx", c.gx);
        item.set("gy", c.gy);
        item.set("kind", c.kind);
        cov.push_back(std::move(item));
    }
    root.set("cell_overrides", std::move(cov));

    root.set("runtime_false_positives", to_json_string_array(ov.runtime_false_positives));
    return atomic_write_text(path, root.dump());
}

Result<UserMapOverrides> load_user_overrides(const fs::path& path) {
    auto txt = read_text_file(path);
    if (!txt.ok()) {
        return Result<UserMapOverrides>::failure(txt.error);
    }
    auto parsed = parse_json(txt.value);
    if (!parsed.ok() || !parsed.value.is_object()) {
        return Result<UserMapOverrides>::failure("user_overrides.json 解析失败: " + parsed.error);
    }
    const auto& o = parsed.value;
    UserMapOverrides ov{};
    if (const auto* f = o.find("schema_version")) ov.schema_version = f->as_int(1);
    if (const auto* f = o.find("revision")) ov.revision = f->as_int64(0);
    if (const auto* f = o.find("island_id")) ov.island_id = f->as_string_or("");
    if (const auto* f = o.find("zone_mode")) {
        ov.zone_mode = f->as_string_or("include_only_if_nonempty");
    }
    read_zones(o.find("include_zones"), ov.include_zones);
    read_zones(o.find("exclude_zones"), ov.exclude_zones);
    read_string_array(o.find("excluded_ids"), ov.excluded_ids);
    read_string_array(o.find("force_included_ids"), ov.force_included_ids);

    if (const auto* f = o.find("custom_nodes"); f != nullptr && f->is_array()) {
        for (const auto& v : f->as_array()) {
            if (!v.is_object()) continue;
            CustomMapNode n{};
            if (const auto* s = v.find("id")) n.id = s->as_string_or("");
            if (const auto* s = v.find("species")) n.species = s->as_string_or("plain");
            if (const auto* s = v.find("x")) n.x = s->as_double(0.0);
            if (const auto* s = v.find("y")) n.y = s->as_double(0.0);
            if (const auto* s = v.find("note")) n.note = s->as_string_or("");
            ov.custom_nodes.push_back(std::move(n));
        }
    }
    if (const auto* f = o.find("type_overrides"); f != nullptr && f->is_object()) {
        for (const auto& [k, v] : f->as_object()) {
            if (v.is_string()) {
                ov.type_overrides[k] = v.as_string();
            }
        }
    }
    if (const auto* f = o.find("cell_overrides"); f != nullptr && f->is_array()) {
        for (const auto& v : f->as_array()) {
            if (!v.is_object()) continue;
            CellOverride c{};
            if (const auto* s = v.find("gx")) c.gx = s->as_int(0);
            if (const auto* s = v.find("gy")) c.gy = s->as_int(0);
            if (const auto* s = v.find("kind")) c.kind = s->as_string_or("blocked");
            ov.cell_overrides.push_back(std::move(c));
        }
    }
    read_string_array(o.find("runtime_false_positives"), ov.runtime_false_positives);
    return Result<UserMapOverrides>::success(std::move(ov));
}

bool poll_overrides_if_updated(const fs::path& island_dir,
                               std::int64_t& current_revision,
                               UserMapOverrides& out_overrides) {
    const fs::path path = island_dir / "user_overrides.json";
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        return false;
    }
    auto loaded = load_user_overrides(path);
    if (!loaded.ok()) {
        return false;
    }
    if (loaded.value.revision <= current_revision) {
        return false;
    }
    current_revision = loaded.value.revision;
    out_overrides = std::move(loaded.value);
    return true;
}

Result<bool> save_calibration(const fs::path& path, const CalibrationData& calib) {
    JsonValue o = JsonValue::object();
    o.set("v_walk", calib.v_walk);
    o.set("v_sprint", calib.v_sprint);
    o.set("v_slow_walk", calib.v_slow_walk);
    o.set("deg_per_camera_px", calib.deg_per_camera_px);
    o.set("arrow_foot_offset_px", calib.arrow_foot_offset_px);
    o.set("px_to_tile_vo", calib.px_to_tile_vo);
    o.set("yaw_calibrated", calib.yaw_calibrated);
    o.set("speed_calibrated", calib.speed_calibrated);
    o.set("self_player_name", calib.self_player_name);
    return atomic_write_text(path, o.dump());
}

Result<CalibrationData> load_calibration(const fs::path& path) {
    auto txt = read_text_file(path);
    if (!txt.ok()) {
        return Result<CalibrationData>::failure(txt.error);
    }
    auto parsed = parse_json(txt.value);
    if (!parsed.ok() || !parsed.value.is_object()) {
        return Result<CalibrationData>::failure("calibration.json 解析失败: " + parsed.error);
    }
    const auto& o = parsed.value;
    CalibrationData c{};
    if (const auto* f = o.find("v_walk")) c.v_walk = f->as_double(c.v_walk);
    if (const auto* f = o.find("v_sprint")) c.v_sprint = f->as_double(c.v_sprint);
    if (const auto* f = o.find("v_slow_walk")) c.v_slow_walk = f->as_double(c.v_slow_walk);
    if (const auto* f = o.find("deg_per_camera_px")) {
        c.deg_per_camera_px = f->as_double(c.deg_per_camera_px);
    }
    if (const auto* f = o.find("arrow_foot_offset_px")) {
        c.arrow_foot_offset_px = f->as_double(c.arrow_foot_offset_px);
    }
    if (const auto* f = o.find("px_to_tile_vo")) c.px_to_tile_vo = f->as_double(c.px_to_tile_vo);
    if (const auto* f = o.find("yaw_calibrated")) c.yaw_calibrated = f->as_bool(c.yaw_calibrated);
    if (const auto* f = o.find("speed_calibrated")) c.speed_calibrated = f->as_bool(c.speed_calibrated);
    if (const auto* f = o.find("self_player_name")) c.self_player_name = f->as_string_or("");
    return Result<CalibrationData>::success(std::move(c));
}

std::string compute_game_day_key_utc8(std::int64_t epoch_sec) {
    // UTC+8 且每日 06:00 重置 => (epoch_sec + 8h - 6h) = epoch_sec + 7200s 的 UTC 日历日。
    constexpr std::int64_t kShiftSec = 2 * 3600;
    constexpr std::int64_t kDaySec = 86400;
    const std::int64_t shifted = epoch_sec + kShiftSec;
    std::int64_t z = shifted / kDaySec;
    if (shifted < 0 && (shifted % kDaySec) != 0) {
        --z;
    }
    // Howard Hinnant civil_from_days 算法（无 gmtime 线程安全问题）。
    z += 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const auto doe = static_cast<std::uint64_t>(z - era * 146097);
    const std::uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    std::int64_t y = static_cast<std::int64_t>(yoe) + era * 400;
    const std::uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const std::uint64_t mp = (5 * doy + 2) / 153;
    const std::uint64_t d = doy - (153 * mp + 2) / 5 + 1;
    const std::uint64_t m = mp + (mp < 10 ? 3 : static_cast<std::uint64_t>(-9));
    y += (m <= 2) ? 1 : 0;

    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04lld-%02u-%02u",
                  static_cast<long long>(y),
                  static_cast<unsigned>(m),
                  static_cast<unsigned>(d));
    return std::string(buf);
}

Result<bool> save_daily_progress(const fs::path& path, const DailyProgress& progress) {
    JsonValue o = JsonValue::object();
    o.set("game_day", progress.game_day);
    o.set("completed_ids", to_json_string_array(progress.completed_ids));
    o.set("shaken_ids", to_json_string_array(progress.shaken_ids));
    return atomic_write_text(path, o.dump());
}

Result<DailyProgress> load_daily_progress(const fs::path& path,
                                          std::string_view expected_game_day) {
    auto txt = read_text_file(path);
    if (!txt.ok()) {
        return Result<DailyProgress>::failure(txt.error);
    }
    auto parsed = parse_json(txt.value);
    if (!parsed.ok() || !parsed.value.is_object()) {
        return Result<DailyProgress>::failure("daily_progress.json 解析失败: " + parsed.error);
    }
    const auto& o = parsed.value;
    DailyProgress p{};
    if (const auto* f = o.find("game_day")) {
        p.game_day = f->as_string_or("");
    } else if (const auto* f2 = o.find("day_key")) {
        p.game_day = f2->as_string_or("");
    }
    if (!expected_game_day.empty() && p.game_day != expected_game_day) {
        p.game_day = std::string(expected_game_day);
        return Result<DailyProgress>::success(std::move(p));
    }
    if (const auto* f = o.find("completed_ids")) {
        read_string_array(f, p.completed_ids);
    } else {
        read_string_array(o.find("done_ids"), p.completed_ids);
    }
    read_string_array(o.find("shaken_ids"), p.shaken_ids);
    return Result<DailyProgress>::success(std::move(p));
}

Result<bool> save_minimap_state(const fs::path& path, const MinimapStateSnapshot& snap) {
    JsonValue o = JsonValue::object();
    o.set("island_id", snap.island_id);
    o.set("revision", snap.revision);
    o.set("pano_w", snap.pano_w);
    o.set("pano_h", snap.pano_h);
    o.set("pano_updated_at", snap.pano_updated_at);
    o.set("phase", snap.phase.empty() ? std::string("idle") : snap.phase);
    o.set("player_x", snap.player_x);
    o.set("player_y", snap.player_y);
    o.set("player_yaw_deg", snap.player_yaw_deg);
    o.set("sigma_xy", snap.sigma_xy);
    o.set("w_vo", snap.w_vo);
    o.set("target_id", snap.target_id);

    JsonValue path_arr = JsonValue::array();
    for (const auto& pt : snap.active_path) {
        JsonValue pair = JsonValue::array();
        pair.push_back(JsonValue(pt.x));
        pair.push_back(JsonValue(pt.y));
        path_arr.push_back(std::move(pair));
    }
    o.set("active_path", std::move(path_arr));
    o.set("tsp_order", to_json_string_array(snap.tsp_order));
    o.set("targets_total", snap.targets_total);
    o.set("targets_done", snap.targets_done);
    o.set("status", snap.status);
    o.set("updated_at_ms", snap.updated_at_ms);
    return atomic_write_text(path, o.dump());
}

Result<MinimapStateSnapshot> load_minimap_state(const fs::path& path) {
    auto txt = read_text_file(path);
    if (!txt.ok()) {
        return Result<MinimapStateSnapshot>::failure(txt.error);
    }
    auto parsed = parse_json(txt.value);
    if (!parsed.ok() || !parsed.value.is_object()) {
        return Result<MinimapStateSnapshot>::failure("minimap_state.json 解析失败: " + parsed.error);
    }
    const auto& o = parsed.value;
    MinimapStateSnapshot s{};
    if (const auto* f = o.find("island_id")) s.island_id = f->as_string_or("");
    if (const auto* f = o.find("revision")) s.revision = f->as_int64(0);
    if (const auto* f = o.find("pano_w")) s.pano_w = f->as_int(0);
    if (const auto* f = o.find("pano_h")) s.pano_h = f->as_int(0);
    if (const auto* f = o.find("pano_updated_at")) s.pano_updated_at = f->as_int64(0);
    if (const auto* f = o.find("phase")) s.phase = f->as_string_or("idle");
    if (const auto* f = o.find("player_x")) s.player_x = f->as_double(0.0);
    if (const auto* f = o.find("player_y")) s.player_y = f->as_double(0.0);
    if (const auto* f = o.find("player_yaw_deg")) s.player_yaw_deg = f->as_double(0.0);
    if (const auto* f = o.find("sigma_xy")) s.sigma_xy = f->as_double(0.0);
    if (const auto* f = o.find("w_vo")) s.w_vo = f->as_double(0.0);
    if (const auto* f = o.find("target_id")) s.target_id = f->as_string_or("");
    if (const auto* f = o.find("targets_total")) s.targets_total = f->as_int(0);
    if (const auto* f = o.find("targets_done")) s.targets_done = f->as_int(0);
    if (const auto* f = o.find("status")) s.status = f->as_string_or("idle");
    if (const auto* f = o.find("updated_at_ms")) s.updated_at_ms = f->as_int64(0);
    if (const auto* f = o.find("active_path"); f != nullptr && f->is_array()) {
        for (const auto& item : f->as_array()) {
            if (item.is_array() && item.as_array().size() >= 2) {
                s.active_path.push_back({item.as_array()[0].as_double(0.0),
                                         item.as_array()[1].as_double(0.0)});
            } else if (item.is_object()) {
                const auto* x = item.find("x");
                const auto* y = item.find("y");
                if (x && y) {
                    s.active_path.push_back({x->as_double(0.0), y->as_double(0.0)});
                }
            }
        }
    }
    read_string_array(o.find("tsp_order"), s.tsp_order);
    return Result<MinimapStateSnapshot>::success(std::move(s));
}

bool is_degenerate_island_cache(const IslandMeta& meta,
                                const std::vector<MapObject>& objects,
                                int stitched_tiles) {
    if (meta.pano_w < 64 || meta.pano_h < 64 || meta.grid_w <= 0 || meta.grid_h <= 0) {
        return true;
    }
    int active_trees = 0;
    for (const auto& obj : objects) {
        if (!obj.removed && (obj.species == "fruit" || obj.species == "plain")) {
            ++active_trees;
        }
    }
    // 显式单瓦片 0 树，或磁盘加载未知瓦片数且尺寸未超过单帧视口+15px 的 0 树残图均判为退化缓存。
    if (active_trees == 0) {
        if (stitched_tiles == 1) {
            return true;
        }
        if (stitched_tiles <= 0 && meta.pano_w <= 1295 && meta.pano_h <= 735) {
            return true;
        }
    }
    return false;
}

MinimapStateWriter::MinimapStateWriter(fs::path path, double max_hz)
    : path_(std::move(path)),
      min_interval_s_(1.0 / std::clamp(max_hz, 0.5, kDefaultMinimapMaxHz)) {}

Result<bool> MinimapStateWriter::publish(const MinimapStateSnapshot& snap,
                                         double now_s,
                                         bool force,
                                         bool* out_written) {
    if (!force && (now_s - last_write_s_) + 1e-9 < min_interval_s_) {
        if (out_written != nullptr) {
            *out_written = false;
        }
        return Result<bool>::success(true);
    }
    auto res = save_minimap_state(path_, snap);
    if (res.ok()) {
        last_write_s_ = now_s;
        ++write_count_;
        if (out_written != nullptr) {
            *out_written = true;
        }
    } else if (out_written != nullptr) {
        *out_written = false;
    }
    return res;
}

} // namespace petit::nav
