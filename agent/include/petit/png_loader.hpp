#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "petit/image.hpp"
#include "petit/types.hpp"

namespace petit {

// 从文件或内存解码 PNG（支持 8-bit Gray/GrayAlpha/RGB/RGBA/Indexed PLTE+tRNS 与全部 5 种行滤波）。
// 优先输出 BGR24（无 Alpha）或 BGRA32（含 Alpha）或 Gray8（灰度无 Alpha，可按 keep_alpha=false 转 BGR24）。
Result<Image> load_png_file(const std::filesystem::path& path);
Result<Image> decode_png_bytes(const std::uint8_t* data, std::size_t size);

// 仅校验当前编译是否链接了系统 zlib（未链接时自动走内置 RFC 1950/1951 DEFLATE 解压器）。
bool png_uses_system_zlib();

} // namespace petit
