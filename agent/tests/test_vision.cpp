#include "test_framework.hpp"

#include <cmath>
#include <memory>
#include <vector>

#include "petit/bite_detector.hpp"
#include "petit/coord_mapper.hpp"
#include "petit/dialogue_detector.hpp"
#include "petit/fish_onnx.hpp"
#include "petit/food_vision.hpp"
#include "petit/illuminant.hpp"
#include "petit/image.hpp"
#include "petit/redline_detector.hpp"

namespace {

// 构造带高对比结构纹理的 21x22 金色鱼钩合成模板，确保 0.5x 下采样后仍有强相关性。
petit::Image make_synthetic_bite_icon(double brightness_scale = 1.0) {
    petit::Image tpl(21, 22, 3);
    auto sc = [&](int v) -> std::uint8_t {
        return static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(v * brightness_scale)), 0, 255));
    };
    // 暗褐色描边圆底 + 亮金高光鱼钩轮廓。
    tpl.fill_bgr(sc(30), sc(45), sc(60));
    for (int y = 2; y < 20; ++y) {
        for (int x = 2; x < 19; ++x) {
            const int dx = x - 10;
            const int dy = y - 11;
            const int r2 = dx * dx + dy * dy;
            if (r2 <= 64 && r2 >= 16) {
                tpl.set_bgr(x, y, sc(30), sc(200), sc(252)); // 亮金环
            } else if (r2 < 16) {
                tpl.set_bgr(x, y, sc(20), sc(30), sc(45));   // 深色中心孔
            }
        }
    }
    // 顶部感叹号竖杠 + 内部亮白高光，消除旋转对称。
    tpl.fill_rect_bgr({8, 3, 5, 9}, sc(80), sc(230), sc(255));
    tpl.fill_rect_bgr({9, 14, 3, 3}, sc(15), sc(20), sc(30));
    return tpl;
}

void blit_bgr(petit::Image& dst, const petit::Image& src, int ox, int oy) {
    for (int y = 0; y < src.height(); ++y) {
        for (int x = 0; x < src.width(); ++x) {
            const std::uint8_t* p = src.ptr(x, y);
            dst.set_bgr(ox + x, oy + y, p[0], p[1], p[2]);
        }
    }
}

void draw_line_bgr(petit::Image& img, int x1, int y1, int x2, int y2, int half_thick,
                   std::uint8_t b, std::uint8_t g, std::uint8_t r) {
    const int steps = std::max(std::abs(x2 - x1), std::abs(y2 - y1)) * 2 + 1;
    for (int i = 0; i <= steps; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(steps);
        const int cx = static_cast<int>(std::lround(x1 + (x2 - x1) * t));
        const int cy = static_cast<int>(std::lround(y1 + (y2 - y1) * t));
        for (int dy = -half_thick; dy <= half_thick; ++dy) {
            for (int dx = -half_thick; dx <= half_thick; ++dx) {
                img.set_bgr(cx + dx, cy + dy, b, g, r);
            }
        }
    }
}

class MockFishEngine final : public petit::IFishInferenceEngine {
public:
    petit::RawYoloTensor output;
    bool loaded = true;

    bool is_loaded() const override { return loaded; }
    petit::Result<petit::RawYoloTensor> run(const std::vector<float>& /*in*/, int /*w*/, int /*h*/) override {
        return petit::Result<petit::RawYoloTensor>::success(output);
    }
};

} // namespace

PETIT_TEST(IlluminantSunnyNoonSandSunsetAndCache) {
    // 晴天中性/青蓝海面：非强日落。
    petit::Image sunny(320, 180, 3);
    sunny.fill_bgr(190, 170, 120);
    const auto est_sunny = petit::estimate_scene_illuminant(sunny.view());
    EXPECT_FALSE(est_sunny.is_strong_sunset);

    // 正午金沙：R/B >= 1.5 且 R-B >= 42，但 G 也很高 (R-G=25, R/G=1.14) -> 不能误判为强日落。
    petit::Image noon_sand(320, 180, 3);
    noon_sand.fill_bgr(110, 185, 210);
    const auto est_sand = petit::estimate_scene_illuminant(noon_sand.view());
    EXPECT_FALSE(est_sand.is_strong_sunset);

    // 真·橘红强日落 (R=220, G=140, B=85 -> R/B=2.59, R-B=135, R-G=80)。
    petit::Image sunset(320, 180, 3);
    sunset.fill_bgr(85, 140, 220);
    const auto est_sunset = petit::estimate_scene_illuminant(sunset.view());
    EXPECT_TRUE(est_sunset.is_strong_sunset);
    EXPECT_EQ(est_sunset.cast, petit::IlluminantCast::WarmSunset);

    // 2.0s 缓存行为验证。
    petit::IlluminantCache cache(2.0);
    const auto& c1 = cache.get(sunny.view(), 10.0);
    EXPECT_FALSE(c1.is_strong_sunset);
    EXPECT_EQ(cache.compute_count(), 1);
    const auto& c2 = cache.get(sunset.view(), 11.5); // 未到 2.0s，返回缓存
    EXPECT_FALSE(c2.is_strong_sunset);
    EXPECT_EQ(cache.compute_count(), 1);
    const auto& c3 = cache.get(sunset.view(), 12.1); // 超过 2.0s，重新计算
    EXPECT_TRUE(c3.is_strong_sunset);
    EXPECT_EQ(cache.compute_count(), 2);
}

PETIT_TEST(BiteDetectorBrightDimAndFullBeachNoFullResFallback) {
    petit::CoordMapper mapper(1280, 720);
    const petit::Image tpl = make_synthetic_bite_icon(1.0);
    petit::BiteDetector det;
    EXPECT_TRUE(det.set_template(tpl, 1.0));

    // 1. 常规青蓝海面 + 亮金咬钩图标。
    petit::Image sea(1280, 720, 3);
    sea.fill_bgr(160, 120, 50);
    blit_bgr(sea, tpl, 600, 320);
    petit::BiteDetectStats st1{};
    const auto hit1 = det.detect(sea.view(), mapper, &st1);
    EXPECT_TRUE(hit1.has_value());
    EXPECT_FALSE(st1.used_dim_mode);
    EXPECT_FALSE(st1.used_pyramid_fallback);
    EXPECT_FALSE(st1.used_full_frame_full_res);
    EXPECT_TRUE(hit1->cc_score >= 0.90);
    EXPECT_TRUE(hit1->sq_score >= 0.90);
    EXPECT_TRUE(std::abs(hit1->box.x - 600) <= 2 && std::abs(hit1->box.y - 320) <= 2);

    // 2. 暗夜/冷海 + 暗金渐入咬钩图标 (brightness=0.76 -> R≈191 < 200, G≈152, R-B≈168)。
    petit::Image night(1280, 720, 3);
    night.fill_bgr(65, 45, 25);
    const petit::Image dim_icon = make_synthetic_bite_icon(0.76);
    blit_bgr(night, dim_icon, 520, 280);
    petit::BiteDetectStats st2{};
    const auto hit2 = det.detect(night.view(), mapper, &st2);
    EXPECT_TRUE(hit2.has_value());
    EXPECT_TRUE(st2.used_dim_mode);
    EXPECT_FALSE(st2.used_full_frame_full_res);
    EXPECT_TRUE(hit2->from_dim_mode);

    // 3. 满屏亮金日落沙滩（无咬钩）：严禁全图全分辨率回退！
    petit::Image beach(1280, 720, 3);
    beach.fill_bgr(70, 195, 245); // R>=200, G>=150, R-B=175, G-B=125 -> 100% 亮金铺屏
    petit::BiteDetectStats st3{};
    const auto hit3 = det.detect(beach.view(), mapper, &st3);
    EXPECT_FALSE(hit3.has_value());
    EXPECT_TRUE(st3.used_pyramid_fallback);
    EXPECT_FALSE(st3.used_full_frame_full_res);
    EXPECT_EQ(st3.searched_area_px, 0);

    // 4. 满屏亮金沙滩 + 真咬钩图标：必须走 0.5x 金字塔局部精搜找回且绝不全图全分辨率扫描。
    blit_bgr(beach, tpl, 740, 360);
    petit::BiteDetectStats st4{};
    const auto hit4 = det.detect(beach.view(), mapper, &st4);
    EXPECT_TRUE(hit4.has_value());
    EXPECT_TRUE(st4.used_pyramid_fallback);
    EXPECT_FALSE(st4.used_full_frame_full_res);
    EXPECT_TRUE(hit4->from_pyramid);
    EXPECT_TRUE(st4.searched_area_px < 1120 * 620 / 4);
    EXPECT_TRUE(std::abs(hit4->box.x - 740) <= 3 && std::abs(hit4->box.y - 360) <= 3);
}

PETIT_TEST(RedLineDetectorPinkNonSunsetSunsetThickRejectAndLock) {
    petit::CoordMapper mapper(1280, 720);
    petit::IlluminantEstimate normal_illum{};
    normal_illum.is_strong_sunset = false;
    petit::IlluminantEstimate sunset_illum{};
    sunset_illum.is_strong_sunset = true;

    // 1. 非日落青水抗锯齿粉红细线 (BGR=(155, 110, 180) -> H≈161, S≈99, V=180)。
    petit::Image pink_frame(1280, 720, 3);
    pink_frame.fill_bgr(170, 145, 65);
    draw_line_bgr(pink_frame, 420, 220, 620, 340, 1, 155, 110, 180);
    const auto h_pink_normal = petit::RedLineDetector::detect(pink_frame.view(), mapper, normal_illum);
    EXPECT_TRUE(h_pink_normal.has_value());
    EXPECT_TRUE(h_pink_normal->length >= 80.0);
    // 强日落模式下该低饱和粉红线应被抑制（避免橘粉反光误报）。
    const auto h_pink_sunset = petit::RedLineDetector::detect(pink_frame.view(), mapper, sunset_illum);
    EXPECT_FALSE(h_pink_sunset.has_value());

    // 2. 强日落纯亮红细线 (BGR=(20, 20, 235) -> H=0, S=233, V=235)。
    petit::Image sunset_frame(1280, 720, 3);
    sunset_frame.fill_bgr(75, 130, 210);
    draw_line_bgr(sunset_frame, 500, 180, 560, 380, 1, 20, 20, 235);
    const auto h_sun = petit::RedLineDetector::detect(sunset_frame.view(), mapper, sunset_illum);
    EXPECT_TRUE(h_sun.has_value());
    EXPECT_TRUE(h_sun->strong_sunset_mode);

    // 3. 粗红块 (160x32) 必须被厚度/侧翼净空拒识。
    petit::Image thick_frame(1280, 720, 3);
    thick_frame.fill_bgr(150, 130, 60);
    thick_frame.fill_rect_bgr({400, 260, 160, 32}, 15, 15, 240);
    EXPECT_FALSE(petit::RedLineDetector::detect(thick_frame.view(), mapper, normal_illum).has_value());

    // 4. RoundLineLock：两帧兼容锁定 -> 锁定区命中 -> 红线移出后回退全 ROI 并重置。
    petit::RoundLineLock lock(mapper.roi("red_line"), 1.0);
    auto r1 = petit::RedLineDetector::detect(sunset_frame.view(), mapper, sunset_illum, &lock);
    EXPECT_TRUE(r1.has_value());
    EXPECT_FALSE(lock.region().has_value());
    auto r2 = petit::RedLineDetector::detect(sunset_frame.view(), mapper, sunset_illum, &lock);
    EXPECT_TRUE(r2.has_value());
    EXPECT_TRUE(lock.region().has_value());
    auto r3 = petit::RedLineDetector::detect(sunset_frame.view(), mapper, sunset_illum, &lock);
    EXPECT_TRUE(r3.has_value());
    EXPECT_TRUE(r3->from_lock_region);

    petit::Image moved_frame(1280, 720, 3);
    moved_frame.fill_bgr(75, 130, 210);
    draw_line_bgr(moved_frame, 900, 190, 960, 390, 1, 20, 20, 235);
    auto r4 = petit::RedLineDetector::detect(moved_frame.view(), mapper, sunset_illum, &lock);
    EXPECT_TRUE(r4.has_value());
    EXPECT_FALSE(r4->from_lock_region); // 回退全 ROI 检出
    EXPECT_FALSE(lock.region().has_value());
}

PETIT_TEST(RedLinePulserTimingAndClearDebounce) {
    petit::RedLinePulser pulser(petit::capability_for_backend(petit::BackendMode::Shizuku));
    EXPECT_EQ(pulser.update(false, 0.0), petit::PulseAction::HoldContinuous);
    EXPECT_FALSE(pulser.should_be_released_for_capture());

    // 见红线立即松键，延迟 60ms 才允许首次点按。
    EXPECT_EQ(pulser.update(true, 1.000), petit::PulseAction::ReleaseAndWait);
    EXPECT_TRUE(pulser.should_be_released_for_capture());
    EXPECT_EQ(pulser.red_event_count(), 1);
    EXPECT_EQ(pulser.update(true, 1.050), petit::PulseAction::ReleaseAndWait);

    // 到达 1.060s 触发 45ms 点按，结束后冷却 115ms。
    EXPECT_EQ(pulser.update(true, 1.060), petit::PulseAction::PulseTapNow);
    pulser.mark_pulse_finished(1.105);
    EXPECT_EQ(pulser.update(true, 1.210), petit::PulseAction::ReleaseAndWait);
    EXPECT_EQ(pulser.update(true, 1.225), petit::PulseAction::PulseTapNow);

    // 仅 1 帧无红线保持松键；连续第 2 帧才恢复 HoldContinuous。
    EXPECT_EQ(pulser.update(false, 1.280), petit::PulseAction::ReleaseAndWait);
    EXPECT_TRUE(pulser.should_be_released_for_capture());
    EXPECT_EQ(pulser.update(false, 1.330), petit::PulseAction::HoldContinuous);
    EXPECT_FALSE(pulser.should_be_released_for_capture());

    // 0.35s 去抖窗口内再次见红不重复累加 red_event_count。
    EXPECT_EQ(pulser.update(true, 1.340), petit::PulseAction::ReleaseAndWait);
    EXPECT_EQ(pulser.red_event_count(), 1);
}

PETIT_TEST(FoodVisionHollowZeroSolidRejectToastAndKeywords) {
    petit::CoordMapper mapper(1280, 720);
    petit::FoodVision fv;

    // 构造 15x20 橙色空心 "0" 模板（12x16 环，边厚 2px -> 面积 12*16 - 8*12 = 96px ∈ [45, 135]）。
    petit::Image zero_tpl(15, 20, 1, 0);
    for (int y = 2; y < 18; ++y) {
        for (int x = 1; x < 13; ++x) {
            const bool border = (x < 3 || x >= 11 || y < 4 || y >= 16);
            if (border) {
                zero_tpl.row(y)[x] = 255;
            }
        }
    }
    fv.set_zero_mask_template(zero_tpl);

    // 构造空槽占位模板 (33x30 灰度交叉叉勺)。
    petit::Image empty_tpl(33, 30, 1, 60);
    for (int i = 4; i < 26; ++i) {
        empty_tpl.row(i)[i] = 235;
        empty_tpl.row(i)[30 - i] = 235;
    }
    fv.set_empty_slot_template(empty_tpl);

    // 1. 合法橙色空心 "0" + 非空食物槽 (BGR=(20, 140, 245) -> H≈16, S≈234, V=245)。
    petit::Image f_zero(1280, 720, 3);
    f_zero.fill_bgr(40, 50, 60);
    const auto hroi = mapper.roi("hunger_zero");
    for (int y = 0; y < zero_tpl.height(); ++y) {
        for (int x = 0; x < zero_tpl.width(); ++x) {
            if (zero_tpl.row(y)[x] != 0) {
                f_zero.set_bgr(hroi.x + 10 + x, hroi.y + 6 + y, 20, 140, 245);
            }
        }
    }
    const auto st1 = fv.inspect(f_zero.view(), mapper);
    EXPECT_TRUE(st1.hud_visible);
    EXPECT_TRUE(st1.hunger_zero);
    EXPECT_TRUE(st1.zero_geometry_ok);
    EXPECT_TRUE(st1.food_configured);
    EXPECT_TRUE(st1.zero_score >= 0.95);

    // 2. 放入空槽占位图 -> food_configured=false。
    const auto sroi = mapper.roi("food_slot");
    for (int y = 0; y < empty_tpl.height(); ++y) {
        for (int x = 0; x < empty_tpl.width(); ++x) {
            const std::uint8_t g = empty_tpl.row(y)[x];
            f_zero.set_bgr(sroi.x + 8 + x, sroi.y + 8 + y, g, g, g);
        }
    }
    const auto st2 = fv.inspect(f_zero.view(), mapper);
    EXPECT_TRUE(st2.hunger_zero);
    EXPECT_FALSE(st2.food_configured);

    // 3. 橙色实心块 (9x12 = 108px ∈ [45,135]) -> 中心非空心必须拒识！
    petit::Image f_solid(1280, 720, 3);
    f_solid.fill_bgr(40, 50, 60);
    f_solid.fill_rect_bgr({hroi.x + 10, hroi.y + 8, 9, 12}, 20, 140, 245);
    bool geom_ok = true;
    EXPECT_NEAR(fv.match_hunger_zero(f_solid.view(), mapper, &geom_ok), 0.0, 1e-9);
    EXPECT_FALSE(geom_ok);

    // 4. 低体力暗条 + 模板检测。
    petit::Image toast_tpl(40, 18, 1, 50);
    for (int y = 5; y < 13; ++y) {
        for (int x = 4; x < 36; x += 4) {
            toast_tpl.row(y)[x] = 240;
            toast_tpl.row(y)[x + 1] = 240;
        }
    }
    fv.set_no_stamina_template(toast_tpl);
    petit::Image f_toast(1280, 720, 3);
    f_toast.fill_bgr(180, 180, 180);
    f_toast.fill_rect_bgr(mapper.roi("low_stamina_strip"), 50, 50, 52);
    const auto troi = mapper.roi("low_stamina_toast");
    for (int y = 0; y < toast_tpl.height(); ++y) {
        for (int x = 0; x < toast_tpl.width(); ++x) {
            const std::uint8_t g = toast_tpl.row(y)[x];
            f_toast.set_bgr(troi.x + 40 + x, troi.y + 20 + y, g, g, g);
        }
    }
    const auto st_toast = fv.inspect(f_toast.view(), mapper);
    EXPECT_TRUE(st_toast.low_stamina_toast);
    EXPECT_TRUE(st_toast.toast_score >= 0.95);

    // 5. 关键词判定。
    EXPECT_TRUE(petit::is_no_stamina_texts({"没有力气时无法使用工具"}));
    EXPECT_TRUE(petit::is_bag_full_texts({"背包已满，无法继续"}));
    EXPECT_TRUE(petit::is_reject_cast_texts({"请离水面近一点"}));
    EXPECT_TRUE(petit::is_overeat_confirm_texts({"现在似乎还不是很饿，需要吃饭吗？"}));
    EXPECT_EQ(petit::overeat_confirm_keywords().size(), std::size_t{14});
    EXPECT_FALSE(petit::is_bag_full_texts({"今天天气真好"}));
}

PETIT_TEST(DialogueDetectorCreamQuoteChoiceDotsAndTeardrop) {
    petit::CoordMapper mapper(1280, 720);
    petit::DialogueDetector dd;

    // 带 Alpha 掩膜的 bubble_quote 合成模板。
    petit::Image quote_tpl(20, 14, 4, 0);
    for (int y = 2; y < 12; ++y) {
        for (int x = 2; x < 18; ++x) {
            const bool glyph = (x < 8 || x >= 12);
            quote_tpl.set_bgra(x, y, glyph ? 80 : 210, glyph ? 160 : 230, glyph ? 240 : 235, 255);
        }
    }
    dd.set_quote_template(quote_tpl, "bubble_quote.png");

    // 泪滴模板。
    petit::Image arrow_tpl(16, 12, 4, 0);
    for (int y = 1; y < 11; ++y) {
        for (int x = 2; x < 14; ++x) {
            const bool inside = std::abs(x - 8) <= (10 - y) / 2;
            arrow_tpl.set_bgra(x, y, inside ? 60 : 212, inside ? 190 : 234, inside ? 245 : 236, 255);
        }
    }
    dd.add_arrow_template(arrow_tpl, "continue_gold.png");

    auto make_bubble_frame = [&]() {
        petit::Image img(1280, 720, 3);
        img.fill_bgr(100, 120, 90);
        // 奶油底色 BGR=[212, 234, 236]（真实气泡下沿延伸至 y≈695，覆盖三点等待区 [666,688)）+ 深棕墨迹。
        img.fill_rect_bgr({350, 528, 580, 168}, 212, 234, 236);
        img.fill_rect_bgr({420, 575, 180, 14}, 60, 75, 95);
        const auto qroi = mapper.roi("bubble_quote");
        for (int y = 0; y < quote_tpl.height(); ++y) {
            for (int x = 0; x < quote_tpl.width(); ++x) {
                const std::uint8_t* p = quote_tpl.ptr(x, y);
                if (p[3] > 0) {
                    img.set_bgr(qroi.x + 8 + x, qroi.y + 8 + y, p[0], p[1], p[2]);
                }
            }
        }
        return img;
    };

    // 1. 纯奶油气泡 + 墨迹 + quote -> Typing。
    petit::Image f_typing = make_bubble_frame();
    const auto h1 = dd.detect(f_typing.view(), mapper);
    EXPECT_TRUE(h1.has_value());
    EXPECT_EQ(h1->kind, petit::DialogueKind::Typing);

    // 2. 泪滴继续图标 -> Teardrop。
    petit::Image f_arrow = make_bubble_frame();
    const auto aroi = mapper.roi("dialogue_arrow");
    for (int y = 0; y < arrow_tpl.height(); ++y) {
        for (int x = 0; x < arrow_tpl.width(); ++x) {
            const std::uint8_t* p = arrow_tpl.ptr(x, y);
            if (p[3] > 0) {
                f_arrow.set_bgr(aroi.x + 12 + x, aroi.y + 8 + y, p[0], p[1], p[2]);
            }
        }
    }
    const auto h2 = dd.detect(f_arrow.view(), mapper);
    EXPECT_TRUE(h2.has_value());
    EXPECT_EQ(h2->kind, petit::DialogueKind::Teardrop);

    // 3. 三点等待波浪 ○ ○ ○ -> 返回 nullopt 暂停！
    petit::Image f_dots = make_bubble_frame();
    f_dots.fill_rect_bgr({614, 670, 10, 10}, 120, 130, 140);
    f_dots.fill_rect_bgr({636, 671, 10, 10}, 120, 130, 140);
    f_dots.fill_rect_bgr({658, 670, 10, 10}, 120, 130, 140);
    EXPECT_TRUE(dd.has_waiting_dots(f_dots.view(), mapper));
    EXPECT_FALSE(dd.detect(f_dots.view(), mapper).has_value());

    // 4. 金色任务胶囊 + 炭黑胶囊 -> Choice 且金色优先于炭黑。
    petit::Image f_choice = make_bubble_frame();
    // 炭黑胶囊（位置更靠上 y=200）。
    f_choice.fill_rect_bgr({880, 200, 140, 44}, 42, 46, 53);
    f_choice.fill_rect_bgr({900, 214, 60, 12}, 235, 235, 235);
    // 金色任务胶囊（位置靠下 y=320，优先级更高）。
    f_choice.fill_rect_bgr({880, 320, 140, 44}, 106, 211, 244);
    f_choice.fill_rect_bgr({900, 334, 60, 12}, 40, 40, 45);
    const auto h4 = dd.detect(f_choice.view(), mapper);
    EXPECT_TRUE(h4.has_value());
    EXPECT_EQ(h4->kind, petit::DialogueKind::Choice);
    EXPECT_EQ(h4->choice_boxes.size(), std::size_t{2});
    EXPECT_EQ(h4->box.y, 320);
}

PETIT_TEST(FishOnnxLetterboxDecodeNmsAndNoBgLock) {
    // 1. Letterbox 1280x720 -> 640x640，灰值 114，BGR->RGB /255.0。
    petit::Image src(1280, 720, 3);
    src.fill_bgr(51, 102, 204); // B=0.2, G=0.4, R=0.8
    petit::LetterboxInfo info{};
    const auto blob = petit::preprocess_fish_letterbox(src.view(), 640, info);
    EXPECT_EQ(blob.size(), std::size_t{3 * 640 * 640});
    EXPECT_NEAR(info.scale, 0.5, 1e-9);
    EXPECT_EQ(info.resized_w, 640);
    EXPECT_EQ(info.resized_h, 360);
    EXPECT_EQ(info.pad_x, 0);
    EXPECT_EQ(info.pad_y, 140);

    const std::size_t plane = 640u * 640u;
    // 顶部 padding 像素应为 114/255.0。
    EXPECT_NEAR(blob[0], 114.0 / 255.0, 1e-4);
    // 内容区 (x=10, y=150) 应已交换为 RGB。
    const std::size_t mid = 150u * 640u + 10u;
    EXPECT_NEAR(blob[mid], 204.0 / 255.0, 1e-4);             // R
    EXPECT_NEAR(blob[plane + mid], 102.0 / 255.0, 1e-4);     // G
    EXPECT_NEAR(blob[2u * plane + mid], 51.0 / 255.0, 1e-4); // B

    // 2. End-to-end (1, N, 6) 解码。
    petit::RawYoloTensor e2e{1, 3, 6, {
        100.0f, 240.0f, 160.0f, 280.0f, 0.82f, 0.0f, // 有效鱼 -> (200,200)-(320,280)
        200.0f, 250.0f, 240.0f, 290.0f, 0.90f, 1.0f, // 非鱼类 cls=1 -> 丢弃
        300.0f, 250.0f, 340.0f, 290.0f, 0.25f, 0.0f, // 低置信度 -> 丢弃
    }};
    const auto d_e2e = petit::decode_yolo_fish_output(e2e, info, 0.38, 0.45, 0);
    EXPECT_EQ(d_e2e.size(), std::size_t{1});
    EXPECT_NEAR(d_e2e[0].x1, 200.0, 1e-4);
    EXPECT_NEAR(d_e2e[0].y1, 200.0, 1e-4);
    EXPECT_NEAR(d_e2e[0].x2, 320.0, 1e-4);
    EXPECT_NEAR(d_e2e[0].y2, 280.0, 1e-4);

    // 3. 标准 Ultralytics (1, 4+C, N) 含重叠框 NMS（保留高分框）。
    petit::RawYoloTensor ultra{1, 6, 3, {
        // cx
        200.0f, 204.0f, 420.0f,
        // cy
        300.0f, 302.0f, 310.0f,
        // bw
        40.0f,  40.0f,  30.0f,
        // bh
        30.0f,  30.0f,  24.0f,
        // cls 0 (fish)
        0.91f,  0.75f,  0.66f,
        // cls 1 (other)
        0.05f,  0.10f,  0.10f,
    }};
    const auto d_ultra = petit::decode_yolo_fish_output(ultra, info, 0.38, 0.45, 0);
    EXPECT_EQ(d_ultra.size(), std::size_t{2});
    EXPECT_NEAR(d_ultra[0].score, 0.91, 1e-4);
    EXPECT_NEAR(d_ultra[1].score, 0.66, 1e-4);

    // 3b. 转置 Ultralytics 输出 (1, N, 4+C)（注意 4+C != 6，例如 3 类即 7 列）。
    petit::RawYoloTensor ultra_t{1, 2, 7, {
        200.0f, 300.0f, 40.0f, 30.0f, 0.88f, 0.05f, 0.02f,
        202.0f, 301.0f, 40.0f, 30.0f, 0.70f, 0.05f, 0.02f, // 高 IoU 被 NMS 抑制
    }};
    const auto d_ultra_t = petit::decode_yolo_fish_output(ultra_t, info, 0.38, 0.45, 0);
    EXPECT_EQ(d_ultra_t.size(), std::size_t{1});
    EXPECT_NEAR(d_ultra_t[0].score, 0.88, 1e-4);

    // 4. 优雅降级（无引擎）与不锁死 B-G>=12 暖光/翡翠海场景。
    petit::CoordMapper mapper(1280, 720);
    petit::FishDetector empty_det;
    EXPECT_FALSE(empty_det.available());
    EXPECT_TRUE(empty_det.detect(src.view(), mapper).empty());

    auto mock_eng = std::make_shared<MockFishEngine>();
    mock_eng->output = e2e;
    petit::FishDetector det(mock_eng);
    // 翡翠/暖黄水面 (B=80 < G=180, B-G=-100)，绝不能因 B-G<12 被误杀。
    petit::Image emerald_sea(1280, 720, 3);
    emerald_sea.fill_bgr(80, 180, 150);
    const auto dets = det.detect(emerald_sea.view(), mapper);
    EXPECT_EQ(dets.size(), std::size_t{1});
}
