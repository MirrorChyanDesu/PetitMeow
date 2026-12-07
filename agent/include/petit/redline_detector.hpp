#pragma once

#include <optional>

#include "petit/coord_mapper.hpp"
#include "petit/illuminant.hpp"
#include "petit/image.hpp"
#include "petit/touch_guard.hpp"
#include "petit/types.hpp"

namespace petit {

bool red_lines_compatible(const Segment& a, const Segment& b,
                          double max_angle_deg = 18.0,
                          double max_perp_px = 24.0);

// 单轮收竿红线动态窗口锁定器：连续 2 帧观测到几何兼容线段后锁定围绕活跃线段的紧凑
// 动态追踪窗 (±96*s, ±64*s)，命中后随鱼线移动平滑更新；漏检时当帧回退全 ROI 并重置。
class RoundLineLock {
public:
    static constexpr double kPadX720 = 96.0;
    static constexpr double kPadY720 = 64.0;

    explicit RoundLineLock(Rect bounds, double scale = 1.0);

    void set_bounds(Rect bounds, double scale = 1.0);
    void reset();
    std::optional<Rect> observe(const std::optional<Segment>& line);
    std::optional<Rect> region() const { return region_; }
    std::optional<Segment> last_line() const { return anchor_; }
    int samples() const { return samples_; }
    int pad_x() const;
    int pad_y() const;

private:
    std::optional<Rect> build_window_for_box(const Rect& box) const;

    Rect bounds_{};
    double scale_ = 1.0;
    std::optional<Rect> region_;
    std::optional<Segment> anchor_;
    std::optional<Rect> union_box_;
    int samples_ = 0;
};

struct RedLineHit {
    Segment segment;
    double length = 0.0;
    double median_thickness = 0.0;
    double flank_ratio = 0.0;
    int active_bins = 0;
    bool strong_sunset_mode = false;
    bool from_lock_region = false;
};

class RedLineDetector {
public:
    static std::optional<RedLineHit> detect_in_roi(const ImageView& frame,
                                                   const Rect& roi,
                                                   const IlluminantEstimate& illum,
                                                   double scale = 1.0,
                                                   bool from_lock = false);

    // 若 lock 已锁定则优先在锁定区检测；漏检时当帧自动回退 full ROI 并重置 lock。
    static std::optional<RedLineHit> detect(const ImageView& frame,
                                            const CoordMapper& mapper,
                                            const IlluminantEstimate& illum,
                                            RoundLineLock* lock = nullptr);
};

// 红线脉冲控线状态机：保证每次抓帧期间全程保持松键，避免抓帧延迟导致拉断鱼线。
enum class PulseAction {
    HoldContinuous, // 无红线（或已连续 2 帧确认消除）：保持连续按住拉线
    ReleaseAndWait, // 红线控线中且未到下一次点按时刻：保持松开
    PulseTapNow,    // 到达点按窗口：按住 pulse_s 后立即松开，再进入 release_s 冷却
};

class RedLinePulser {
public:
    static constexpr int kClearConfirmFrames = 2;
    static constexpr double kEventDebounceS = 0.35;

    explicit RedLinePulser(const BackendCapability& cap);

    void reset();

    // 根据当帧是否检出红线推进状态机；若返回 PulseTapNow，调用方须立即执行
    // down -> sleep(pulse_duration_s) -> up，保证下一次抓帧前已完全松开。
    PulseAction update(bool has_red_line, double now_s);

    // 确认红线脉冲点按完成后由调用方（或内部）记录下一次允许点按的时间戳。
    void mark_pulse_finished(double finish_now_s);

    bool in_red_mode() const { return in_red_mode_; }
    bool should_be_released_for_capture() const { return in_red_mode_; }
    int clear_streak() const { return clear_streak_; }
    int red_event_count() const { return red_event_count_; }
    double next_tap_at() const { return next_tap_at_; }
    double pulse_duration_s() const { return cap_.red_tap_pulse_s; }
    double release_duration_s() const { return cap_.red_release_s; }

private:
    BackendCapability cap_{};
    bool in_red_mode_ = false;
    int clear_streak_ = 0;
    double next_tap_at_ = 0.0;
    double last_event_s_ = -1e9;
    int red_event_count_ = 0;
};

} // namespace petit
