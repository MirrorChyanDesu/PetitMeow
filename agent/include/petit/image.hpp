#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

#include "petit/types.hpp"

namespace petit {

enum class PixelFormat : int {
    Gray8 = 1,
    BGR24 = 3,
    BGRA32 = 4,
};

enum class InterpMode {
    Nearest,
    Bilinear,
    Area,
    Bicubic,
};

enum class MatchMethod {
    CCoeffNormed,
    OneMinusSqDiffNormed,
};

struct MatchResult {
    double score = 0.0;
    Point location{};
    bool valid = false;
};

struct ComponentStat {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    int area = 0;
};

// 只读非自有图像视图，方便零拷贝切片与对接外部帧缓冲（如 MaaImageBuffer）。
class ImageView {
public:
    ImageView() = default;
    ImageView(const std::uint8_t* data, int width, int height, int channels, int stride_bytes = 0)
        : data_(data),
          width_(width),
          height_(height),
          channels_(channels),
          stride_(stride_bytes > 0 ? stride_bytes : width * channels) {}

    bool empty() const { return data_ == nullptr || width_ <= 0 || height_ <= 0 || channels_ <= 0; }
    int width() const { return width_; }
    int height() const { return height_; }
    int channels() const { return channels_; }
    int stride() const { return stride_; }
    const std::uint8_t* data() const { return data_; }

    const std::uint8_t* row(int y) const {
        return data_ + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride_);
    }

    const std::uint8_t* ptr(int x, int y) const {
        return row(y) + static_cast<std::size_t>(x) * static_cast<std::size_t>(channels_);
    }

    ImageView subview(const Rect& roi) const {
        if (empty()) {
            return {};
        }
        const Rect r = roi.clamped(width_, height_);
        if (r.empty()) {
            return {};
        }
        return ImageView(ptr(r.x, r.y), r.w, r.h, channels_, stride_);
    }

private:
    const std::uint8_t* data_ = nullptr;
    int width_ = 0;
    int height_ = 0;
    int channels_ = 0;
    int stride_ = 0;
};

// 自有紧凑行存储图像（支持 Gray8 / BGR24 / BGRA32，行步长 = width * channels）。
class Image {
public:
    Image() = default;
    Image(int width, int height, int channels, std::uint8_t fill_value = 0);
    Image(int width, int height, PixelFormat fmt, std::uint8_t fill_value = 0)
        : Image(width, height, static_cast<int>(fmt), fill_value) {}

    static Image from_view(const ImageView& view);
    static Image from_raw(const std::uint8_t* data, int width, int height, int channels, int stride_bytes = 0);

    bool empty() const { return data_.empty() || width_ <= 0 || height_ <= 0 || channels_ <= 0; }
    int width() const { return width_; }
    int height() const { return height_; }
    int channels() const { return channels_; }
    int stride() const { return width_ * channels_; }

    std::uint8_t* data() { return data_.data(); }
    const std::uint8_t* data() const { return data_.data(); }
    std::size_t byte_size() const { return data_.size(); }

    std::uint8_t* row(int y) {
        return data_.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride());
    }
    const std::uint8_t* row(int y) const {
        return data_.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride());
    }

    std::uint8_t* ptr(int x, int y) {
        return row(y) + static_cast<std::size_t>(x) * static_cast<std::size_t>(channels_);
    }
    const std::uint8_t* ptr(int x, int y) const {
        return row(y) + static_cast<std::size_t>(x) * static_cast<std::size_t>(channels_);
    }

    void set_bgr(int x, int y, std::uint8_t b, std::uint8_t g, std::uint8_t r);
    void set_bgra(int x, int y, std::uint8_t b, std::uint8_t g, std::uint8_t r, std::uint8_t a);
    void fill_bgr(std::uint8_t b, std::uint8_t g, std::uint8_t r);
    void fill_rect_bgr(const Rect& rect, std::uint8_t b, std::uint8_t g, std::uint8_t r);

    ImageView view() const { return ImageView(data_.data(), width_, height_, channels_, stride()); }
    ImageView subview(const Rect& roi) const { return view().subview(roi); }
    Image clone() const { return *this; }
    Image crop(const Rect& roi) const { return from_view(subview(roi)); }

private:
    int width_ = 0;
    int height_ = 0;
    int channels_ = 0;
    std::vector<std::uint8_t> data_;
};

// 颜色转换（HSV 遵循 OpenCV 8-bit 惯例：H ∈ [0, 179], S ∈ [0, 255], V ∈ [0, 255]）。
void bgr_to_hsv_pixel(std::uint8_t b, std::uint8_t g, std::uint8_t r,
                      std::uint8_t& out_h, std::uint8_t& out_s, std::uint8_t& out_v);
Image bgr_to_hsv(const ImageView& src);
Image to_bgr24(const ImageView& src);
Image to_gray8(const ImageView& src);
Image extract_alpha_channel(const ImageView& src);

// 图像缩放：支持 Nearest / Bilinear / INTER_AREA / Bicubic。
Image resize(const ImageView& src, int dst_w, int dst_h, InterpMode mode);

// 形态学核生成与二值膨胀/腐蚀/开闭/填孔（kernel 为 Gray8，非 0 表示有效邻域）。
Image make_rect_kernel(int width, int height);
Image make_ellipse_kernel(int width, int height);
Image dilate_binary(const ImageView& mask, const ImageView& kernel, int iterations = 1);
Image erode_binary(const ImageView& mask, const ImageView& kernel, int iterations = 1);
Image morph_open_binary(const ImageView& mask, int ksize);
Image morph_close_binary(const ImageView& mask, int ksize);
Image fill_small_holes_binary(const ImageView& mask, int max_hole_area);
Image filter_components_by_area(const ImageView& mask, int min_area, int max_area = 0);

// 快速可分离盒式/高斯模糊（用于掩膜归一化水域背景估计与浮标高通滤波）。
std::vector<float> gaussian_blur_1d_sep(const std::vector<float>& src, int w, int h, double sigma);
std::vector<float> masked_gaussian_blur(const std::vector<float>& values,
                                        const ImageView& mask,
                                        int w,
                                        int h,
                                        double sigma);

// CIE LAB 单像素转换（OpenCV float 约定：L ∈ [0,100], a ∈ [-127,127], b ∈ [-127,127]）。
void bgr_to_lab_pixel(std::uint8_t b, std::uint8_t g, std::uint8_t r,
                      double& out_l, double& out_a, double& out_b);

// 灰度统计、拉普拉斯中位高频与帧差均值。
double patch_gray_std(const ImageView& gray, const Rect& roi = {});
double mean_absdiff_gray(const ImageView& a, const ImageView& b, const ImageView& mask = {});
double median_laplacian_abs(const ImageView& gray, const ImageView& mask = {});

// 无压缩 24-bit BMP 写出（零外部依赖，用于 PetitInspectUI 诊断图导出）。
Result<bool> save_bmp_file(const std::filesystem::path& path, const ImageView& img);

// 统计二值图非零像素数（可带子 ROI）。
int count_nonzero(const ImageView& mask);
int count_nonzero(const ImageView& mask, const Rect& roi);

// 8-连通域 BFS，返回每个连通域的外接框与像素面积（不含背景）。
std::vector<ComponentStat> connected_components(const ImageView& binary_mask);

// 模板匹配（支持 Gray8 与 BGR24；若传入 mask 则要求为与 templ 同尺寸的 Gray8 Alpha 掩膜，非 0 为权重）。
MatchResult match_template_best(const ImageView& src,
                                const ImageView& templ,
                                MatchMethod method,
                                const ImageView& mask = {});

// 单 patch 精确评分（要求 patch 与 templ 尺寸与通道数一致）。
double match_patch_score(const ImageView& patch,
                         const ImageView& templ,
                         MatchMethod method,
                         const ImageView& mask = {});

// 概率霍夫线段检测（Matas et al. 确定性种子实现，保证离线测试可复现）。
std::vector<Segment> hough_lines_p(const ImageView& binary_mask,
                                   double rho,
                                   double theta,
                                   int threshold,
                                   double min_line_length,
                                   double max_line_gap);

} // namespace petit
