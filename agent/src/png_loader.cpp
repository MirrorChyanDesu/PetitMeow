#include "petit/png_loader.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <limits>

#ifdef PETIT_HAS_ZLIB
#include <zlib.h>
#endif

namespace petit {

namespace {

constexpr std::uint8_t kPngSignature[8] = {137, 80, 78, 71, 13, 10, 26, 10};
// 防畸形 PNG 触发 OOM（单张模板/截图上限 8192x8192）。
constexpr std::uint32_t kMaxPngDim = 8192;
constexpr std::size_t kMaxRawInflatedBytes = 256u * 1024u * 1024u;

inline std::uint32_t read_be32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

inline std::uint8_t paeth_predictor(int a, int b, int c) {
    const int p = a + b - c;
    const int pa = std::abs(p - a);
    const int pb = std::abs(p - b);
    const int pc = std::abs(p - c);
    if (pa <= pb && pa <= pc) {
        return static_cast<std::uint8_t>(a);
    }
    if (pb <= pc) {
        return static_cast<std::uint8_t>(b);
    }
    return static_cast<std::uint8_t>(c);
}

#ifdef PETIT_HAS_ZLIB

Result<std::vector<std::uint8_t>> zlib_decompress(const std::uint8_t* src,
                                                  std::size_t src_len,
                                                  std::size_t expected_size) {
    if (expected_size > kMaxRawInflatedBytes) {
        return Result<std::vector<std::uint8_t>>::failure("PNG 解压尺寸超过安全上限");
    }
    std::vector<std::uint8_t> out(std::max<std::size_t>(expected_size, 64));
    z_stream strm{};
    strm.next_in = const_cast<Bytef*>(src);
    strm.avail_in = static_cast<uInt>(src_len);
    if (inflateInit(&strm) != Z_OK) {
        return Result<std::vector<std::uint8_t>>::failure("zlib inflateInit 失败");
    }

    int ret = Z_OK;
    while (ret != Z_STREAM_END) {
        if (strm.total_out >= out.size()) {
            const std::size_t next_sz = std::min(kMaxRawInflatedBytes, out.size() * 2);
            if (next_sz <= out.size()) {
                inflateEnd(&strm);
                return Result<std::vector<std::uint8_t>>::failure("PNG 解压流超出最大限制");
            }
            out.resize(next_sz);
        }
        strm.next_out = out.data() + strm.total_out;
        strm.avail_out = static_cast<uInt>(out.size() - strm.total_out);
        ret = inflate(&strm, Z_NO_FLUSH);
        if (ret != Z_OK && ret != Z_STREAM_END) {
            inflateEnd(&strm);
            return Result<std::vector<std::uint8_t>>::failure("zlib inflate 数据损坏");
        }
    }
    out.resize(strm.total_out);
    inflateEnd(&strm);
    return Result<std::vector<std::uint8_t>>::success(std::move(out));
}

#else

// 宿主机 MinGW 未预装 zlib 时的自包含 RFC 1950 + RFC 1951 DEFLATE 解压实现，
// 保证离线测试无需第三方 .dll/.so 即可完整解码真实 PNG 模板。
class BitReader {
public:
    BitReader(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}

    bool read_bits(int count, std::uint32_t& out) {
        while (bit_count_ < count) {
            if (pos_ >= size_) {
                return false;
            }
            bit_buf_ |= static_cast<std::uint64_t>(data_[pos_++]) << bit_count_;
            bit_count_ += 8;
        }
        out = static_cast<std::uint32_t>(bit_buf_ & ((1ULL << count) - 1ULL));
        bit_buf_ >>= count;
        bit_count_ -= count;
        return true;
    }

    void align_byte() {
        const int drop = bit_count_ & 7;
        bit_buf_ >>= drop;
        bit_count_ -= drop;
    }

    bool read_u16_le(std::uint16_t& out) {
        align_byte();
        std::uint32_t lo = 0;
        std::uint32_t hi = 0;
        if (!read_bits(8, lo) || !read_bits(8, hi)) {
            return false;
        }
        out = static_cast<std::uint16_t>(lo | (hi << 8));
        return true;
    }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
    std::size_t pos_ = 0;
    std::uint64_t bit_buf_ = 0;
    int bit_count_ = 0;
};

struct HuffmanTree {
    static constexpr int kMaxBits = 15;
    std::array<int, kMaxBits + 1> count{};
    std::vector<std::uint16_t> symbols;

    bool build(const std::uint8_t* lengths, int num_syms) {
        count.fill(0);
        for (int i = 0; i < num_syms; ++i) {
            if (lengths[i] > kMaxBits) {
                return false;
            }
            count[lengths[i]]++;
        }
        if (count[0] == num_syms) {
            symbols.clear();
            return true;
        }
        int left = 1;
        for (int len = 1; len <= kMaxBits; ++len) {
            left <<= 1;
            left -= count[len];
            if (left < 0) {
                return false;
            }
        }
        std::array<int, kMaxBits + 1> offsets{};
        for (int len = 1; len < kMaxBits; ++len) {
            offsets[len + 1] = offsets[len] + count[len];
        }
        symbols.assign(static_cast<std::size_t>(num_syms), 0);
        for (int sym = 0; sym < num_syms; ++sym) {
            if (lengths[sym] != 0) {
                symbols[static_cast<std::size_t>(offsets[lengths[sym]]++)] = static_cast<std::uint16_t>(sym);
            }
        }
        return true;
    }

    bool decode(BitReader& br, int& out_sym) const {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            std::uint32_t bit = 0;
            if (!br.read_bits(1, bit)) {
                return false;
            }
            code |= static_cast<int>(bit);
            const int cnt = count[len];
            if (code - cnt < first) {
                const int pos = index + (code - first);
                if (pos < 0 || static_cast<std::size_t>(pos) >= symbols.size()) {
                    return false;
                }
                out_sym = symbols[static_cast<std::size_t>(pos)];
                return true;
            }
            index += cnt;
            first += cnt;
            first <<= 1;
            code <<= 1;
        }
        return false;
    }
};

std::uint32_t compute_adler32(const std::uint8_t* data, std::size_t len) {
    constexpr std::uint32_t kMod = 65521u;
    std::uint32_t s1 = 1u;
    std::uint32_t s2 = 0u;
    for (std::size_t i = 0; i < len; ++i) {
        s1 = (s1 + data[i]) % kMod;
        s2 = (s2 + s1) % kMod;
    }
    return (s2 << 16) | s1;
}

Result<std::vector<std::uint8_t>> zlib_decompress(const std::uint8_t* src,
                                                  std::size_t src_len,
                                                  std::size_t expected_size) {
    if (src_len < 6) {
        return Result<std::vector<std::uint8_t>>::failure("zlib 数据头过短");
    }
    const std::uint8_t cmf = src[0];
    const std::uint8_t flg = src[1];
    if ((cmf & 0x0Fu) != 8u || (cmf >> 4) > 7u) {
        return Result<std::vector<std::uint8_t>>::failure("不支持的 zlib 压缩方式");
    }
    if (((static_cast<std::uint16_t>(cmf) << 8) | flg) % 31u != 0u) {
        return Result<std::vector<std::uint8_t>>::failure("zlib 校验头 FCHECK 失败");
    }
    if ((flg & 0x20u) != 0u) {
        return Result<std::vector<std::uint8_t>>::failure("不支持预设字典 FDICT");
    }
    if (expected_size > kMaxRawInflatedBytes) {
        return Result<std::vector<std::uint8_t>>::failure("PNG 解压尺寸超过安全上限");
    }

    static constexpr int kLenBase[29] = {
        3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
        31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258,
    };
    static constexpr int kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
        2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0,
    };
    static constexpr int kDistBase[30] = {
        1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
        33,   49,   65,   97,   129,  193,  257,  385,   513,   769,
        1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577,
    };
    static constexpr int kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
        6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13,
    };
    static constexpr int kCodeLenOrder[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15,
    };

    BitReader br(src + 2, src_len - 2);
    std::vector<std::uint8_t> out;
    out.reserve(expected_size);

    std::uint32_t bfinal = 0;
    do {
        std::uint32_t btype = 0;
        if (!br.read_bits(1, bfinal) || !br.read_bits(2, btype)) {
            return Result<std::vector<std::uint8_t>>::failure("DEFLATE 块头截断");
        }
        if (btype == 0) {
            std::uint16_t len = 0;
            std::uint16_t nlen = 0;
            if (!br.read_u16_le(len) || !br.read_u16_le(nlen)) {
                return Result<std::vector<std::uint8_t>>::failure("DEFLATE 非压缩块长度截断");
            }
            if (static_cast<std::uint16_t>(len ^ 0xFFFFu) != nlen) {
                return Result<std::vector<std::uint8_t>>::failure("DEFLATE 非压缩块 NLEN 校验失败");
            }
            if (out.size() + len > kMaxRawInflatedBytes) {
                return Result<std::vector<std::uint8_t>>::failure("DEFLATE 输出超出上限");
            }
            for (std::uint16_t i = 0; i < len; ++i) {
                std::uint32_t b = 0;
                if (!br.read_bits(8, b)) {
                    return Result<std::vector<std::uint8_t>>::failure("DEFLATE 非压缩块数据截断");
                }
                out.push_back(static_cast<std::uint8_t>(b));
            }
            continue;
        }
        if (btype == 3) {
            return Result<std::vector<std::uint8_t>>::failure("DEFLATE 遇到保留块类型 3");
        }

        HuffmanTree lit_tree;
        HuffmanTree dist_tree;
        if (btype == 1) {
            std::array<std::uint8_t, 288> lit_lens{};
            for (int i = 0; i <= 143; ++i) lit_lens[static_cast<std::size_t>(i)] = 8;
            for (int i = 144; i <= 255; ++i) lit_lens[static_cast<std::size_t>(i)] = 9;
            for (int i = 256; i <= 279; ++i) lit_lens[static_cast<std::size_t>(i)] = 7;
            for (int i = 280; i <= 287; ++i) lit_lens[static_cast<std::size_t>(i)] = 8;
            std::array<std::uint8_t, 32> dist_lens{};
            dist_lens.fill(5);
            if (!lit_tree.build(lit_lens.data(), 288) || !dist_tree.build(dist_lens.data(), 32)) {
                return Result<std::vector<std::uint8_t>>::failure("构建固定 Huffman 树失败");
            }
        } else {
            std::uint32_t hlit = 0;
            std::uint32_t hdist = 0;
            std::uint32_t hclen = 0;
            if (!br.read_bits(5, hlit) || !br.read_bits(5, hdist) || !br.read_bits(4, hclen)) {
                return Result<std::vector<std::uint8_t>>::failure("DEFLATE 动态 Huffman 头截断");
            }
            const int n_lit = static_cast<int>(hlit) + 257;
            const int n_dist = static_cast<int>(hdist) + 1;
            const int n_code = static_cast<int>(hclen) + 4;
            if (n_lit > 286 || n_dist > 30) {
                return Result<std::vector<std::uint8_t>>::failure("DEFLATE 动态 Huffman 符号数越界");
            }
            std::array<std::uint8_t, 19> cl_lens{};
            for (int i = 0; i < n_code; ++i) {
                std::uint32_t v = 0;
                if (!br.read_bits(3, v)) {
                    return Result<std::vector<std::uint8_t>>::failure("DEFLATE 码长表截断");
                }
                cl_lens[static_cast<std::size_t>(kCodeLenOrder[i])] = static_cast<std::uint8_t>(v);
            }
            HuffmanTree cl_tree;
            if (!cl_tree.build(cl_lens.data(), 19)) {
                return Result<std::vector<std::uint8_t>>::failure("DEFLATE 码长 Huffman 树非法");
            }

            std::vector<std::uint8_t> lengths(static_cast<std::size_t>(n_lit + n_dist), 0);
            int idx = 0;
            while (idx < n_lit + n_dist) {
                int sym = 0;
                if (!cl_tree.decode(br, sym)) {
                    return Result<std::vector<std::uint8_t>>::failure("DEFLATE 解码码长符号失败");
                }
                if (sym < 16) {
                    lengths[static_cast<std::size_t>(idx++)] = static_cast<std::uint8_t>(sym);
                } else {
                    std::uint32_t extra = 0;
                    int repeat = 0;
                    std::uint8_t val = 0;
                    if (sym == 16) {
                        if (idx == 0 || !br.read_bits(2, extra)) {
                            return Result<std::vector<std::uint8_t>>::failure("DEFLATE 码长重复 16 非法");
                        }
                        val = lengths[static_cast<std::size_t>(idx - 1)];
                        repeat = static_cast<int>(extra) + 3;
                    } else if (sym == 17) {
                        if (!br.read_bits(3, extra)) {
                            return Result<std::vector<std::uint8_t>>::failure("DEFLATE 码长重复 17 截断");
                        }
                        repeat = static_cast<int>(extra) + 3;
                    } else {
                        if (!br.read_bits(7, extra)) {
                            return Result<std::vector<std::uint8_t>>::failure("DEFLATE 码长重复 18 截断");
                        }
                        repeat = static_cast<int>(extra) + 11;
                    }
                    if (idx + repeat > n_lit + n_dist) {
                        return Result<std::vector<std::uint8_t>>::failure("DEFLATE 码长重复溢出");
                    }
                    for (int r = 0; r < repeat; ++r) {
                        lengths[static_cast<std::size_t>(idx++)] = val;
                    }
                }
            }
            if (!lit_tree.build(lengths.data(), n_lit) ||
                !dist_tree.build(lengths.data() + n_lit, n_dist)) {
                return Result<std::vector<std::uint8_t>>::failure("DEFLATE 构建动态 Huffman 树失败");
            }
        }

        while (true) {
            int sym = 0;
            if (!lit_tree.decode(br, sym)) {
                return Result<std::vector<std::uint8_t>>::failure("DEFLATE 解码字面/长度符号失败");
            }
            if (sym < 256) {
                if (out.size() >= kMaxRawInflatedBytes) {
                    return Result<std::vector<std::uint8_t>>::failure("DEFLATE 输出超出上限");
                }
                out.push_back(static_cast<std::uint8_t>(sym));
            } else if (sym == 256) {
                break;
            } else {
                const int len_idx = sym - 257;
                if (len_idx < 0 || len_idx >= 29) {
                    return Result<std::vector<std::uint8_t>>::failure("DEFLATE 非法长度符号");
                }
                std::uint32_t lextra = 0;
                if (kLenExtra[len_idx] > 0 && !br.read_bits(kLenExtra[len_idx], lextra)) {
                    return Result<std::vector<std::uint8_t>>::failure("DEFLATE 长度扩展位截断");
                }
                const int match_len = kLenBase[len_idx] + static_cast<int>(lextra);

                int dsym = 0;
                if (!dist_tree.decode(br, dsym) || dsym < 0 || dsym >= 30) {
                    return Result<std::vector<std::uint8_t>>::failure("DEFLATE 非法距离符号");
                }
                std::uint32_t dextra = 0;
                if (kDistExtra[dsym] > 0 && !br.read_bits(kDistExtra[dsym], dextra)) {
                    return Result<std::vector<std::uint8_t>>::failure("DEFLATE 距离扩展位截断");
                }
                const std::size_t dist = static_cast<std::size_t>(kDistBase[dsym] + static_cast<int>(dextra));
                if (dist == 0 || dist > out.size() || out.size() + static_cast<std::size_t>(match_len) > kMaxRawInflatedBytes) {
                    return Result<std::vector<std::uint8_t>>::failure("DEFLATE 滑窗回溯越界");
                }
                for (int m = 0; m < match_len; ++m) {
                    out.push_back(out[out.size() - dist]);
                }
            }
        }
    } while (bfinal == 0);

    // 校验 zlib 尾部 Adler-32。
    const std::uint32_t expected_adler = read_be32(src + src_len - 4);
    const std::uint32_t actual_adler = compute_adler32(out.data(), out.size());
    if (expected_adler != actual_adler) {
        return Result<std::vector<std::uint8_t>>::failure("zlib Adler-32 校验不匹配");
    }
    return Result<std::vector<std::uint8_t>>::success(std::move(out));
}

#endif

} // namespace

bool png_uses_system_zlib() {
#ifdef PETIT_HAS_ZLIB
    return true;
#else
    return false;
#endif
}

Result<Image> load_png_file(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        return Result<Image>::failure("无法打开 PNG 文件: " + path.string());
    }
    const std::streamsize size = ifs.tellg();
    if (size < 8) {
        return Result<Image>::failure("PNG 文件过小或为空: " + path.string());
    }
    ifs.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(size));
    if (!ifs.read(reinterpret_cast<char*>(buf.data()), size)) {
        return Result<Image>::failure("读取 PNG 文件失败: " + path.string());
    }
    auto decoded = decode_png_bytes(buf.data(), buf.size());
    if (!decoded.ok()) {
        return Result<Image>::failure(decoded.error + " (" + path.string() + ")");
    }
    return decoded;
}

Result<Image> decode_png_bytes(const std::uint8_t* data, std::size_t size) {
    if (data == nullptr || size < 33) {
        return Result<Image>::failure("PNG 数据为空或长度不足");
    }
    if (std::memcmp(data, kPngSignature, 8) != 0) {
        return Result<Image>::failure("PNG 魔数签名无效");
    }

    bool seen_ihdr = false;
    bool seen_iend = false;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint8_t bit_depth = 0;
    std::uint8_t color_type = 0;
    std::uint8_t compression = 0;
    std::uint8_t filter_method = 0;
    std::uint8_t interlace = 0;

    std::vector<std::uint8_t> idat;
    std::vector<std::uint8_t> palette;
    std::vector<std::uint8_t> trns;

    std::size_t pos = 8;
    while (pos + 12 <= size) {
        const std::uint32_t chunk_len = read_be32(data + pos);
        const char* type = reinterpret_cast<const char*>(data + pos + 4);
        pos += 8;
        if (chunk_len > size - pos || pos + chunk_len + 4 > size) {
            return Result<Image>::failure("PNG chunk 长度越界");
        }
        const std::uint8_t* chunk_data = data + pos;

        if (std::memcmp(type, "IHDR", 4) == 0) {
            if (seen_ihdr || chunk_len != 13) {
                return Result<Image>::failure("PNG IHDR 块非法");
            }
            width = read_be32(chunk_data);
            height = read_be32(chunk_data + 4);
            bit_depth = chunk_data[8];
            color_type = chunk_data[9];
            compression = chunk_data[10];
            filter_method = chunk_data[11];
            interlace = chunk_data[12];
            seen_ihdr = true;
        } else if (std::memcmp(type, "PLTE", 4) == 0) {
            if (chunk_len % 3 != 0 || chunk_len == 0 || chunk_len > 768) {
                return Result<Image>::failure("PNG PLTE 调色板非法");
            }
            palette.assign(chunk_data, chunk_data + chunk_len);
        } else if (std::memcmp(type, "tRNS", 4) == 0) {
            trns.assign(chunk_data, chunk_data + chunk_len);
        } else if (std::memcmp(type, "IDAT", 4) == 0) {
            idat.insert(idat.end(), chunk_data, chunk_data + chunk_len);
        } else if (std::memcmp(type, "IEND", 4) == 0) {
            seen_iend = true;
            break;
        }
        pos += static_cast<std::size_t>(chunk_len) + 4; // 跳过 4 字节 CRC
    }

    if (!seen_ihdr || !seen_iend || idat.empty()) {
        return Result<Image>::failure("PNG 缺少必要块 (IHDR/IDAT/IEND)");
    }
    if (width == 0 || height == 0 || width > kMaxPngDim || height > kMaxPngDim) {
        return Result<Image>::failure("PNG 尺寸非法或超过上限");
    }
    if (compression != 0 || filter_method != 0) {
        return Result<Image>::failure("PNG 压缩/滤波方法不受支持");
    }
    if (interlace != 0) {
        return Result<Image>::failure("暂不支持 Adam7 隔行扫描 PNG");
    }
    if (bit_depth != 8 && !(color_type == 3 && (bit_depth == 1 || bit_depth == 2 || bit_depth == 4)) &&
        !(color_type == 0 && (bit_depth == 1 || bit_depth == 2 || bit_depth == 4))) {
        return Result<Image>::failure("仅支持 8-bit（及 1/2/4-bit 灰度/索引）PNG");
    }

    int src_channels = 0;
    switch (color_type) {
    case 0: src_channels = 1; break; // Gray
    case 2: src_channels = 3; break; // RGB
    case 3: src_channels = 1; break; // Indexed
    case 4: src_channels = 2; break; // Gray + Alpha
    case 6: src_channels = 4; break; // RGBA
    default:
        return Result<Image>::failure("不支持的 PNG 颜色类型");
    }
    if (color_type == 3 && palette.empty()) {
        return Result<Image>::failure("索引色 PNG 缺少 PLTE 块");
    }

    const std::size_t bits_per_row = static_cast<std::size_t>(width) *
                                     static_cast<std::size_t>(src_channels) *
                                     static_cast<std::size_t>(bit_depth);
    const std::size_t stride = (bits_per_row + 7u) / 8u;
    const std::size_t bpp = std::max<std::size_t>(1u, static_cast<std::size_t>(src_channels) *
                                                          static_cast<std::size_t>(bit_depth) / 8u);
    const std::size_t expected_raw = static_cast<std::size_t>(height) * (stride + 1u);

    auto raw_res = zlib_decompress(idat.data(), idat.size(), expected_raw);
    if (!raw_res.ok()) {
        return Result<Image>::failure(raw_res.error);
    }
    const auto& raw = raw_res.value;
    if (raw.size() < expected_raw) {
        return Result<Image>::failure("PNG 解压后字节数不足");
    }

    // 逆向还原 5 种标准 PNG 行滤波：None(0), Sub(1), Up(2), Average(3), Paeth(4)。
    std::vector<std::uint8_t> recon(static_cast<std::size_t>(height) * stride, 0);
    for (std::uint32_t y = 0; y < height; ++y) {
        const std::uint8_t* src_row = raw.data() + static_cast<std::size_t>(y) * (stride + 1u);
        const std::uint8_t filter = src_row[0];
        const std::uint8_t* in = src_row + 1;
        std::uint8_t* out = recon.data() + static_cast<std::size_t>(y) * stride;
        const std::uint8_t* prev = (y > 0) ? (recon.data() + static_cast<std::size_t>(y - 1) * stride) : nullptr;

        for (std::size_t x = 0; x < stride; ++x) {
            const int a = (x >= bpp) ? out[x - bpp] : 0;
            const int b = prev ? prev[x] : 0;
            const int c = (prev && x >= bpp) ? prev[x - bpp] : 0;
            int v = in[x];
            switch (filter) {
            case 0: break;
            case 1: v += a; break;
            case 2: v += b; break;
            case 3: v += (a + b) >> 1; break;
            case 4: v += paeth_predictor(a, b, c); break;
            default:
                return Result<Image>::failure("PNG 包含未知行滤波类型");
            }
            out[x] = static_cast<std::uint8_t>(v & 0xFF);
        }
    }

    const int w = static_cast<int>(width);
    const int h = static_cast<int>(height);
    if (color_type == 0) {
        Image img(w, h, 1);
        const int max_sample = (1 << bit_depth) - 1;
        for (int y = 0; y < h; ++y) {
            const std::uint8_t* srow = recon.data() + static_cast<std::size_t>(y) * stride;
            std::uint8_t* drow = img.row(y);
            for (int x = 0; x < w; ++x) {
                if (bit_depth == 8) {
                    drow[x] = srow[x];
                } else {
                    const int bit_pos = x * bit_depth;
                    const int shift = 8 - bit_depth - (bit_pos & 7);
                    const int sample = (srow[bit_pos >> 3] >> shift) & max_sample;
                    drow[x] = static_cast<std::uint8_t>((sample * 255) / max_sample);
                }
            }
        }
        return Result<Image>::success(std::move(img));
    }

    if (color_type == 2) {
        // RGB -> BGR24（统一内部 OpenCV 通道顺序）。
        Image img(w, h, 3);
        for (int y = 0; y < h; ++y) {
            const std::uint8_t* srow = recon.data() + static_cast<std::size_t>(y) * stride;
            std::uint8_t* drow = img.row(y);
            for (int x = 0; x < w; ++x) {
                drow[x * 3 + 0] = srow[x * 3 + 2];
                drow[x * 3 + 1] = srow[x * 3 + 1];
                drow[x * 3 + 2] = srow[x * 3 + 0];
            }
        }
        return Result<Image>::success(std::move(img));
    }

    if (color_type == 6) {
        // RGBA -> BGRA32。
        Image img(w, h, 4);
        for (int y = 0; y < h; ++y) {
            const std::uint8_t* srow = recon.data() + static_cast<std::size_t>(y) * stride;
            std::uint8_t* drow = img.row(y);
            for (int x = 0; x < w; ++x) {
                drow[x * 4 + 0] = srow[x * 4 + 2];
                drow[x * 4 + 1] = srow[x * 4 + 1];
                drow[x * 4 + 2] = srow[x * 4 + 0];
                drow[x * 4 + 3] = srow[x * 4 + 3];
            }
        }
        return Result<Image>::success(std::move(img));
    }

    if (color_type == 4) {
        // Gray+Alpha -> BGRA32。
        Image img(w, h, 4);
        for (int y = 0; y < h; ++y) {
            const std::uint8_t* srow = recon.data() + static_cast<std::size_t>(y) * stride;
            std::uint8_t* drow = img.row(y);
            for (int x = 0; x < w; ++x) {
                const std::uint8_t g = srow[x * 2];
                drow[x * 4 + 0] = g;
                drow[x * 4 + 1] = g;
                drow[x * 4 + 2] = g;
                drow[x * 4 + 3] = srow[x * 2 + 1];
            }
        }
        return Result<Image>::success(std::move(img));
    }

    // Indexed color (type 3)：若含 tRNS 则输出 BGRA32，否则 BGR24。
    const bool has_alpha = !trns.empty();
    const int out_c = has_alpha ? 4 : 3;
    const std::size_t num_entries = palette.size() / 3u;
    const int mask = (1 << bit_depth) - 1;
    Image img(w, h, out_c);
    for (int y = 0; y < h; ++y) {
        const std::uint8_t* srow = recon.data() + static_cast<std::size_t>(y) * stride;
        std::uint8_t* drow = img.row(y);
        for (int x = 0; x < w; ++x) {
            std::size_t idx = 0;
            if (bit_depth == 8) {
                idx = srow[x];
            } else {
                const int bit_pos = x * bit_depth;
                const int shift = 8 - bit_depth - (bit_pos & 7);
                idx = static_cast<std::size_t>((srow[bit_pos >> 3] >> shift) & mask);
            }
            if (idx >= num_entries) {
                return Result<Image>::failure("索引色 PNG 调色板下标越界");
            }
            drow[x * out_c + 0] = palette[idx * 3 + 2];
            drow[x * out_c + 1] = palette[idx * 3 + 1];
            drow[x * out_c + 2] = palette[idx * 3 + 0];
            if (has_alpha) {
                drow[x * out_c + 3] = (idx < trns.size()) ? trns[idx] : 255;
            }
        }
    }
    return Result<Image>::success(std::move(img));
}

} // namespace petit
