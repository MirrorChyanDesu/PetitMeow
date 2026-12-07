#include "test_framework.hpp"

#include <array>
#include <cmath>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

#include "petit/coord_mapper.hpp"
#include "petit/exploration_vision.hpp"
#include "petit/illuminant.hpp"
#include "petit/image.hpp"
#include "petit/ort_fish_engine.hpp"
#include "petit/png_loader.hpp"
#include "petit/resource_resolver.hpp"
#include "petit/tasks.hpp"
#include "petit/touch_guard.hpp"
#include "petit/virtual_joystick.hpp"
#include "petit/water_vision.hpp"

namespace fs = std::filesystem;

namespace {

class SimClock final : public petit::IClock {
public:
    double now = 100.0;
    double now_s() const override { return now; }
    void sleep_s(double s) override {
        if (s > 0.0) now += s;
    }
};

class TraceTouchBackend final : public petit::ITouchBackend {
public:
    struct Ev {
        std::string op;
        int contact = 0;
        int x = 0;
        int y = 0;
    };
    std::vector<Ev> events;

    bool touch_down(int c, int x, int y, int) override {
        events.push_back({"down", c, x, y});
        return true;
    }
    bool touch_move(int c, int x, int y, int) override {
        events.push_back({"move", c, x, y});
        return true;
    }
    bool touch_up(int c) override {
        events.push_back({"up", c, 0, 0});
        return true;
    }
    bool click(int x, int y, int c, int) override {
        events.push_back({"click", c, x, y});
        return true;
    }
    bool swipe(int x1, int y1, int x2, int y2, int, int c, int) override {
        events.push_back({"swipe", c, x2 - x1, y2 - y1});
        return true;
    }
};

class MockNeuralFish final : public petit::INeuralDetectProvider {
public:
    bool avail = true;
    int calls = 0;
    std::vector<petit::FishDetection> next_dets;
    bool is_available() const override { return avail; }
    std::vector<petit::FishDetection> detect_fish(const petit::ImageView&, const petit::Rect&, double) override {
        ++calls;
        return next_dets;
    }
};

void blit_image(petit::Image& dst, const petit::Image& src, int ox, int oy) {
    for (int y = 0; y < src.height(); ++y) {
        const int dy = oy + y;
        if (dy < 0 || dy >= dst.height()) continue;
        for (int x = 0; x < src.width(); ++x) {
            const int dx = ox + x;
            if (dx < 0 || dx >= dst.width()) continue;
            const std::uint8_t* sp = src.ptr(x, y);
            if (src.channels() == 4) {
                if (sp[3] >= 128) dst.set_bgr(dx, dy, sp[0], sp[1], sp[2]);
            } else if (src.channels() == 3) {
                dst.set_bgr(dx, dy, sp[0], sp[1], sp[2]);
            } else if (src.channels() == 1) {
                dst.set_bgr(dx, dy, sp[0], sp[0], sp[0]);
            }
        }
    }
}

petit::ResourceResolver repo_resolver() {
    return petit::ResourceResolver(PETIT_REPO_RESOURCE_DIR, "");
}

} // namespace

PETIT_TEST(CoordMapperV2All18PointsAnd33Rois) {
    static constexpr std::array<const char*, 18> kPoints = {
        "cast_button", "eat_button", "dialogue_continue", "tool_wheel", "wheel_rod", "overeat_cancel",
        "joystick_center", "camera_drag_center", "interact_button", "jump_button", "sprint_button",
        "phone_button", "close_button", "title_start_button", "reward_dismiss",
        "rhythm_key_a", "rhythm_key_w", "rhythm_key_d",
    };
    static constexpr std::array<const char*, 33> kRois = {
        "bite_search", "red_line", "fish_detect", "rod_action", "hunger_zero", "food_slot",
        "low_stamina_strip", "low_stamina_toast", "center_toast", "bubble_interior", "bubble_quote",
        "dialogue_choice", "dialogue_dots", "dialogue_arrow", "dialogue_text", "catch_toast", "overeat_choice",
        "title_btn", "top_right_hud", "phone_dock", "phone_apps", "center_dialog", "reward_prompt",
        "reward_title", "close_x", "catch_search", "pickup_prompt", "item_tag", "jump_prompt",
        "cook_skip", "rhythm_banner", "rhythm_host", "beacon_search",
    };

    petit::CoordMapper m720(1280, 720);
    // 对齐 default_anchors.json 默认值。
    EXPECT_EQ(m720.point("tool_wheel"), (petit::Point{1165, 360}));
    EXPECT_EQ(m720.point("overeat_cancel"), (petit::Point{798, 490}));
    EXPECT_EQ(m720.point("joystick_center"), (petit::Point{266, 523}));
    EXPECT_EQ(m720.point("camera_drag_center"), (petit::Point{660, 290}));
    EXPECT_EQ(m720.point("jump_button"), (petit::Point{992, 411}));
    EXPECT_EQ(m720.roi("jump_prompt"), (petit::Rect{924, 343, 136, 136}));
    EXPECT_EQ(m720.point("title_start_button"), (petit::Point{640, 590}));
    EXPECT_EQ(m720.roi("title_btn"), (petit::Rect{480, 545, 320, 95}));
    EXPECT_EQ(m720.roi("beacon_search"), (petit::Rect{20, 40, 1240, 610}));

    for (const char* p : kPoints) {
        EXPECT_TRUE(m720.has_point(p));
        const auto pt = m720.point(p);
        EXPECT_TRUE(pt.x >= 0 && pt.x <= 1280 && pt.y >= 0 && pt.y <= 720);
    }
    for (const char* r : kRois) {
        EXPECT_TRUE(m720.has_roi(r));
        const auto rc = m720.roi(r);
        EXPECT_FALSE(rc.empty());
        EXPECT_TRUE(rc.x >= 0 && rc.y >= 0 && rc.right() <= 1280 && rc.bottom() <= 720);
    }

    // 真机横屏 2780x1264 + 挖孔安全区 (left=96, bottom=48)。
    petit::CoordMapper m_phone(2780, 1264, {96, 0, 0, 48});
    for (const char* p : kPoints) {
        const auto pt = m_phone.point(p);
        EXPECT_TRUE(pt.x >= 0 && pt.x <= 2780 && pt.y >= 0 && pt.y <= 1264);
    }
    for (const char* r : kRois) {
        const auto rc = m_phone.roi(r);
        EXPECT_FALSE(rc.empty());
        EXPECT_TRUE(rc.x >= 0 && rc.y >= 0 && rc.right() <= 2780 && rc.bottom() <= 1264);
    }
}

PETIT_TEST(VirtualJoystickMultitouchAndAccessibilityDowngrade) {
    petit::CoordMapper mapper(1280, 720);
    SimClock clock;

    // 1. Native Shizuku：contact 0 推杆同时 contact 1 视角拖拽、contact 2 动作点击 + 异常 RAII 释放。
    {
        TraceTouchBackend be;
        petit::TouchGuard guard(be, petit::capability_for_backend(petit::BackendMode::Shizuku));
        bool caught = false;
        try {
            petit::VirtualJoystick stick(guard, mapper, clock);
            EXPECT_TRUE(stick.is_multitouch());
            EXPECT_TRUE(stick.walk_forward(1.0));
            EXPECT_TRUE(guard.is_pressed(0));
            // 并发转视角（contact 1）与动作点击（contact 2）期间，contact 0 始终保持按下。
            EXPECT_TRUE(stick.drag_camera(120.0, -40.0, 3, 0.01));
            EXPECT_TRUE(guard.is_pressed(0));
            EXPECT_TRUE(stick.tap_slot("jump_button", 0.03));
            EXPECT_TRUE(guard.is_pressed(0));
            // 180° 掉头应经过圆心平滑插值。
            const std::size_t before_turn = be.events.size();
            EXPECT_TRUE(stick.walk_backward(1.0));
            EXPECT_TRUE(be.events.size() >= before_turn + 3);
            throw std::runtime_error("abort");
        } catch (const std::runtime_error&) {
            caught = true;
        }
        EXPECT_TRUE(caught);
        EXPECT_EQ(guard.active_count(), 0);
        bool saw_c1 = false, saw_c2 = false;
        for (const auto& ev : be.events) {
            if (ev.contact == 1) saw_c1 = true;
            if (ev.contact == 2) saw_c2 = true;
        }
        EXPECT_TRUE(saw_c1 && saw_c2);
    }

    // 2. Accessibility 降级：绝不发出 contact >= 1，且分段单指短步走。
    {
        TraceTouchBackend be;
        petit::TouchGuard guard(be, petit::capability_for_backend(petit::BackendMode::Accessibility));
        petit::VirtualJoystick stick(guard, mapper, clock);
        EXPECT_FALSE(stick.is_multitouch());
        EXPECT_TRUE(stick.step_move(-petit::VirtualJoystick::kPi * 0.5, 1.0, 1.0));
        EXPECT_TRUE(stick.drag_camera(140.0, 0.0, 4, 0.015));
        EXPECT_TRUE(stick.tap_slot("interact_button", 0.04));
        int swipes = 0;
        for (const auto& ev : be.events) {
            EXPECT_EQ(ev.contact, 0);
            if (ev.op == "swipe") ++swipes;
        }
        EXPECT_TRUE(swipes >= 3); // 1.0s 分成 >=3 段短步 + 视角 swipe
    }

    // 3. drag_camera 单段限幅 |dx|<=220*s, |dy|<=130*s，超限时自动拆段回中。
    {
        TraceTouchBackend be;
        petit::TouchGuard guard(be, petit::capability_for_backend(petit::BackendMode::Shizuku));
        petit::VirtualJoystick stick(guard, mapper, clock);
        EXPECT_TRUE(stick.drag_camera(500.0, 280.0, 2, 0.01)); // ceil(max(500/220, 280/130)) = 3 段
        int c1_downs = 0, c1_ups = 0;
        for (const auto& ev : be.events) {
            if (ev.contact != 1) continue;
            if (ev.op == "down") {
                ++c1_downs;
                EXPECT_EQ(ev.x, 660);
                EXPECT_EQ(ev.y, 290);
            } else if (ev.op == "move") {
                EXPECT_TRUE(std::abs(ev.x - 660) <= 220);
                EXPECT_TRUE(std::abs(ev.y - 290) <= 130);
            } else if (ev.op == "up") {
                ++c1_ups;
            }
        }
        EXPECT_EQ(c1_downs, 3);
        EXPECT_EQ(c1_ups, 3);
    }
    {
        TraceTouchBackend be;
        petit::TouchGuard guard(be, petit::capability_for_backend(petit::BackendMode::Accessibility));
        petit::VirtualJoystick stick(guard, mapper, clock);
        EXPECT_TRUE(stick.drag_camera(-400.0, 0.0, 2, 0.01)); // 拆为 2 段，每段 -200
        int sw = 0;
        for (const auto& ev : be.events) {
            EXPECT_EQ(ev.contact, 0);
            if (ev.op == "swipe") {
                ++sw;
                EXPECT_TRUE(std::abs(ev.x) <= 220);
                EXPECT_TRUE(std::abs(ev.y) <= 130);
            }
        }
        EXPECT_EQ(sw, 2);
    }
}

PETIT_TEST(OrtFishEngineDetailParsingFusionAndGracefulDegrade) {
    const std::string detail =
        R"({"all":[{"cls_index":0,"label":"fish","score":0.84,"box":[300,260,40,28]},{"cls_index":1,"label":"other","score":0.95,"box":[100,100,20,20]},{"cls_index":0,"label":"fish","score":0.20,"box":[400,260,30,20]}]})";
    const auto parsed = petit::parse_maa_nn_detect_detail(detail, 0.38, 0);
    EXPECT_EQ(parsed.size(), std::size_t{1});
    EXPECT_NEAR(parsed[0].score, 0.84, 1e-6);
    EXPECT_NEAR(parsed[0].x2, 340.0, 1e-6);

    const std::string param = petit::build_maa_nn_detect_param({32, 92, 1216, 493}, "fishing/fish_n_640.onnx", 0.40, 0);
    EXPECT_TRUE(param.find("fishing/fish_n_640.onnx") != std::string::npos);

    petit::CoordMapper mapper(1280, 720);
    petit::Image frame(1280, 720, 3);
    frame.fill_bgr(200, 110, 20);
    petit::Image water(1280, 720, 1, 0);
    for (int y = 120; y < 560; ++y) {
        for (int x = 100; x < 700; ++x) water.row(y)[x] = 255;
    }

    // 无引擎时优雅降级返回空列表。
    EXPECT_TRUE(petit::detect_fish_onnx_fused(frame.view(), mapper, nullptr, nullptr).empty());

    // 动态探测不存在的库也不应崩溃。
    const auto probe = petit::probe_onnxruntime_library("nonexistent_ort_xyz.so");
    EXPECT_FALSE(probe.loaded);

    MockNeuralFish nn;
    nn.next_dets = {
        {300, 260, 345, 290, 0.88, 0}, // 水内有效
        {950, 260, 995, 290, 0.92, 0}, // 陆地外应被水域掩膜过滤
        {500, 300, 540, 330, 0.86, 0}, // 命中 exclude_xy 椭圆应被排除
    };
    petit::FishOnnxFusionOptions opts{};
    opts.water_mask = water.view();
    opts.exclude_xy = petit::Point{520, 315};
    const auto fused = petit::detect_fish_onnx_fused(frame.view(), mapper, &nn, nullptr, opts);
    EXPECT_EQ(fused.size(), std::size_t{1});
    EXPECT_EQ(fused[0].center(), (petit::Point{323, 275}));
}

PETIT_TEST(WaterVisionMultiLightingWithoutBG12HardLock) {
    // 1. 晴天深海 (B-G >= 14)
    {
        petit::Image img(320, 180, 3);
        img.fill_bgr(120, 175, 200); // 暖沙滩
        img.fill_rect_bgr({0, 25, 170, 140}, 210, 120, 18); // H≈107, S=233, V=210, B-G=90
        const auto r = petit::segment_open_ocean(img.view());
        EXPECT_TRUE(r.ocean_area_720 >= 100000);
        EXPECT_EQ(petit::detect_ocean_side(r.mask_small.view()), petit::OceanSide::Left);
        const auto ca = petit::analyze_coastline(r.mask_small.view(), petit::OceanSide::Left, 165.0);
        EXPECT_TRUE(ca.has_ahead_coast);
        EXPECT_TRUE(ca.steer_err_x_720.has_value());
    }

    // 2. 清晨翡翠 / 暖光青绿海 (B-G = -8 < 12!)
    {
        petit::Image img(320, 180, 3);
        img.fill_bgr(90, 165, 210); // 暖光沙滩上下文 warm_ctx > 0.30
        img.fill_rect_bgr({0, 25, 165, 140}, 152, 160, 30); // H≈88, S=207, V=160, B-G=-8
        const auto r = petit::segment_open_ocean(img.view());
        EXPECT_TRUE(r.ocean_area_720 >= 80000);
        EXPECT_EQ(r.mode, petit::OceanLightingMode::WarmCyanEmerald);
    }

    // 3. 黄昏极晚霞 plum_core (B-G = -2 < 12!)
    {
        petit::Image img(320, 180, 3);
        img.fill_bgr(60, 100, 140); // 暖霞陆地 (R-B=80)
        img.fill_rect_bgr({0, 25, 180, 140}, 86, 88, 108); // R-B=22, R-G=20, B-G=-2, S≈52, V=108
        const auto r = petit::segment_open_ocean(img.view());
        EXPECT_TRUE(r.ocean_area_720 >= 80000);
        EXPECT_EQ(r.mode, petit::OceanLightingMode::PlumTwilight);
    }

    // 4. 强橘红日落 Gray-World (WB 前全屏偏红，WB 后海面 B-G >= 3)
    {
        petit::Image img(320, 180, 3);
        img.fill_bgr(55, 105, 210); // 强橘红沙滩
        img.fill_rect_bgr({0, 25, 145, 140}, 78, 86, 130); // 日落偏红海面，但相对沙滩蓝通道高得多
        const auto est = petit::estimate_scene_illuminant(img.view());
        EXPECT_TRUE(est.is_strong_sunset);
        const auto r = petit::segment_open_ocean(img.view());
        EXPECT_TRUE(r.ocean_area_720 >= 40000);
        EXPECT_TRUE(r.used_gray_world);
        EXPECT_EQ(r.mode, petit::OceanLightingMode::StrongSunsetGrayWorld);
    }

    // 5. 热带浅海 teal_seed (B-G = -25, 邻接白浪 + 湿沙)
    {
        petit::Image img(320, 180, 3);
        img.fill_bgr(110, 120, 122); // 中性灰背景（不触发 warm_ctx）
        img.fill_rect_bgr({0, 25, 150, 140}, 155, 180, 40); // B-G=-25, H≈84, S=198, V=180
        img.fill_rect_bgr({150, 25, 4, 140}, 225, 225, 225); // 白浪
        img.fill_rect_bgr({154, 25, 12, 140}, 115, 145, 165); // 湿沙
        const auto r = petit::segment_open_ocean(img.view());
        EXPECT_TRUE(r.ocean_area_720 >= 60000);
        EXPECT_EQ(r.mode, petit::OceanLightingMode::TropicalTeal);
    }

    // 6. 大地图底栏拦截 + 星空街市运河 + 竞争玩家红浮漂
    {
        petit::Image map_img(320, 180, 3);
        map_img.fill_bgr(180, 140, 100);
        map_img.fill_rect_bgr({0, 160, 320, 20}, 59, 64, 65);
        EXPECT_TRUE(petit::is_map_overlay_frame(map_img.view()));
        const auto rv = petit::segment_river_water(map_img.view());
        EXPECT_TRUE(rv.rejected_map_overlay);

        petit::Image canal_img(640, 360, 3);
        canal_img.fill_bgr(200, 128, 4); // H≈101, S=250, R=4
        EXPECT_TRUE(petit::is_bazaar_canal_water(canal_img.view()));
        canal_img.fill_rect_bgr({300, 170, 6, 6}, 40, 60, 220); // 珊瑚红浮漂
        const auto cm = petit::segment_bazaar_canal(canal_img.view());
        const auto comp = petit::detect_bazaar_competitor(canal_img.view(), cm.view());
        EXPECT_TRUE(comp.detected && comp.is_bobber);
    }

    // 7. 鱼影品质分级与纯视觉暗鱼/金边鱼检测 + 过桥盲走
    {
        petit::CoordMapper mapper(1280, 720);
        petit::Image img(640, 360, 3);
        img.fill_bgr(195, 125, 18); // 深海背景
        img.fill_rect_bgr({160, 150, 20, 12}, 135, 58, 12); // 暗鱼影 (H 更偏蓝，V/G 明显下跌)
        img.fill_rect_bgr({420, 160, 14, 10}, 60, 210, 235); // 金边鱼
        const auto shadows = petit::detect_fish_shadows(img.view(), mapper, nullptr, nullptr, nullptr, false);
        bool saw_dark = false, saw_gold = false;
        for (const auto& s : shadows) {
            if (s.is_gold) saw_gold = true;
            else saw_dark = true;
        }
        EXPECT_TRUE(saw_dark && saw_gold);

        petit::FishShadow f_small{}; f_small.area_px_720 = 110;
        petit::FishShadow f_med{}; f_med.area_px_720 = 260;
        petit::FishShadow f_large{}; f_large.area_px_720 = 560;
        petit::FishShadow f_gold{}; f_gold.area_px_720 = 150; f_gold.is_gold = true;
        EXPECT_EQ(petit::classify_fish_quality(f_small), petit::FishQuality::Small);
        EXPECT_EQ(petit::classify_fish_quality(f_med), petit::FishQuality::Medium);
        EXPECT_EQ(petit::classify_fish_quality(f_large), petit::FishQuality::Large);
        EXPECT_EQ(petit::classify_fish_quality(f_gold), petit::FishQuality::Golden);
        EXPECT_TRUE(petit::matches_target_quality(f_gold, "golden"));
        EXPECT_FALSE(petit::matches_target_quality(f_small, "golden"));
    }

    // 8. 陆地空心红圈浮标检测
    {
        petit::CoordMapper mapper(1280, 720);
        petit::Image land(1280, 720, 3);
        land.fill_bgr(110, 160, 120);
        const int cx = 640, cy = 320;
        for (int a = 0; a < 360; ++a) {
            const double rad = a * 3.14159265 / 180.0;
            for (int t = -2; t <= 2; ++t) {
                const int px = static_cast<int>(std::lround(cx + (42 + t) * std::cos(rad)));
                const int py = static_cast<int>(std::lround(cy + (30 + t) * std::sin(rad)));
                land.set_bgr(px, py, 20, 20, 235);
            }
        }
        const auto red = petit::BobberDetector::detect_red_land_ring(land.view(), mapper);
        EXPECT_TRUE(red.has_value());
        EXPECT_EQ(red->state, petit::BobberState::Red);
    }
}

PETIT_TEST(ExplorationVisionCookingPickupYellowJumpClaimBeaconAndRhythm30Fps) {
    petit::CoordMapper mapper(1280, 720);
    const auto resolver = repo_resolver();

    // 1. CookingDetector：使用真实无键帽 cook_skip_icon.png 与低对比度拒检。
    if (auto p = resolver.resolve_image("exploration/cook_skip_icon.png"); p) {
        auto tpl = petit::load_png_file(*p);
        EXPECT_TRUE(tpl.ok());
        petit::CookingDetector cd;
        cd.set_skip_icon(tpl.value);
        petit::Image frame(1280, 720, 3);
        frame.fill_bgr(20, 20, 20);
        blit_image(frame, tpl.value, 1120, 24);
        const auto hit = cd.detect_skip(frame.view(), mapper);
        EXPECT_TRUE(hit.has_value());
        EXPECT_EQ(hit->stage, petit::CookStage::Skip);
    }

    // 2. PickupDetector：雪球屏蔽 + 黑白名单 + 拖尾零 OCR 检测 + 赶海分类 + 签名缓存。
    {
        petit::PickupFilterConfig pcfg{};
        pcfg.block_snowball = true;
        pcfg.extra_whitelist = petit::split_keyword_list("打开宝箱，摸鱼");
        pcfg.extra_blacklist = petit::split_keyword_list("拾取炸弹");
        EXPECT_TRUE(petit::is_pickup_text_allowed("拾取", pcfg));
        EXPECT_TRUE(petit::is_pickup_text_allowed("采集贝壳", pcfg));
        EXPECT_TRUE(petit::is_pickup_text_allowed("采摘", pcfg));
        EXPECT_TRUE(petit::is_pickup_text_allowed("摇晃", pcfg));
        EXPECT_TRUE(petit::is_pickup_text_allowed("摇树", pcfg));
        EXPECT_TRUE(petit::is_pickup_text_allowed("挖掘", pcfg));
        EXPECT_TRUE(petit::is_pickup_text_allowed("捡起", pcfg));
        EXPECT_TRUE(petit::is_pickup_text_allowed("摸取", pcfg));
        EXPECT_TRUE(petit::is_pickup_text_allowed("打开宝箱", pcfg));
        EXPECT_FALSE(petit::is_pickup_text_allowed("坐下", pcfg));
        EXPECT_FALSE(petit::is_pickup_text_allowed("收回", pcfg));
        EXPECT_FALSE(petit::is_pickup_text_allowed("艾莎莎尼", pcfg));
        EXPECT_FALSE(petit::is_pickup_text_allowed("拾取雪球", pcfg));
        EXPECT_FALSE(petit::is_pickup_text_allowed("拾取炸弹", pcfg));

        EXPECT_EQ(petit::classify_coastal_item("碎贝壳"), petit::CoastalItemKind::Shell);
        EXPECT_EQ(petit::classify_coastal_item("粉珊瑚枝"), petit::CoastalItemKind::Coral);
        EXPECT_EQ(petit::classify_coastal_item("雪球"), petit::CoastalItemKind::NonTarget);
        EXPECT_EQ(petit::classify_coastal_item("艾莎莎尼"), petit::CoastalItemKind::PierNpc);
        EXPECT_FALSE(petit::coastal_item_matches_filter(petit::CoastalItemKind::NonTarget, "all"));
        EXPECT_FALSE(petit::coastal_item_matches_filter(petit::CoastalItemKind::PierNpc, "all"));

        // 零 OCR 拖尾文字检测。
        petit::Image pill_frame(1280, 720, 3);
        pill_frame.fill_bgr(120, 120, 120);
        pill_frame.fill_rect_bgr({900, 340, 160, 28}, 43, 46, 54);
        pill_frame.fill_rect_bgr({968, 348, 28, 12}, 190, 205, 210); // 奶白「雪球」尾字
        EXPECT_TRUE(petit::PickupDetector::has_trailing_pill_text(pill_frame.view(), {902, 344, 48, 20}, 1.0));

        // 签名缓存命中与过期。
        petit::PickupDetector pd;
        const auto sig = petit::PickupDetector::compute_pill_signature(pill_frame.view(), {900, 340, 160, 28});
        pd.remember_rejected(sig, 10.0);
        EXPECT_TRUE(pd.is_signature_rejected(sig.view(), 11.0));
        EXPECT_FALSE(pd.is_signature_rejected(sig.view(), 12.0));

        // 手机端炭棕交互胶囊扫描：支持多行堆叠并拒绝无文字纯暗块。
        petit::Image dark_pills(1280, 720, 3);
        dark_pills.fill_bgr(140, 175, 195);
        dark_pills.fill_rect_bgr({682, 340, 234, 56}, 43, 47, 54);
        dark_pills.fill_rect_bgr({710, 358, 36, 16}, 215, 228, 232); // 奶白文字
        dark_pills.fill_rect_bgr({682, 412, 234, 56}, 45, 48, 55);
        dark_pills.fill_rect_bgr({710, 430, 36, 16}, 210, 224, 230); // 第 2 行堆叠胶囊
        dark_pills.fill_rect_bgr({682, 484, 234, 52}, 43, 47, 54);   // 无文字纯暗块 -> 必须过滤
        const auto detected = petit::PickupDetector::detect_dark_interact_pills(dark_pills.view(), mapper);
        EXPECT_EQ(detected.size(), std::size_t{2});
        EXPECT_TRUE(detected[0].y < detected[1].y);
    }

    // 3. YellowIconCatchDetector：真实 tongs_catch_icon.png / bug_catch_icon.png + 双模板互判防串触发。
    if (auto p = resolver.resolve_image("exploration/tongs_catch_icon.png"); p) {
        auto tpl = petit::load_png_file(*p);
        EXPECT_TRUE(tpl.ok());
        petit::YellowIconCatchDetector yd;
        EXPECT_TRUE(yd.load_from_resolver(resolver).ok());
        petit::Image frame(1280, 720, 3);
        frame.fill_bgr(60, 90, 60);
        blit_image(frame, tpl.value, 540, 260);
        const auto th = yd.detect_tongs(frame.view(), mapper);
        EXPECT_TRUE(th.has_value());
        EXPECT_TRUE(th->score >= 0.82);
        EXPECT_FALSE(yd.detect_bug(frame.view(), mapper).has_value());
    }
    if (auto pb = resolver.resolve_image("exploration/bug_catch_icon.png"); pb) {
        auto btpl = petit::load_png_file(*pb);
        EXPECT_TRUE(btpl.ok());
        petit::YellowIconCatchDetector yd;
        EXPECT_TRUE(yd.load_from_resolver(resolver).ok());
        petit::Image frame(1280, 720, 3);
        frame.fill_bgr(60, 90, 60);
        blit_image(frame, btpl.value, 540, 260);
        const auto bh = yd.detect_bug(frame.view(), mapper);
        EXPECT_TRUE(bh.has_value());
        EXPECT_TRUE(bh->score >= 0.82);
        EXPECT_FALSE(yd.detect_tongs(frame.view(), mapper).has_value());
    }

    // 4. JumpPromptDetector：[0.15, 0.72] 区间（对齐实测 jump_prompt 924,343,136,136）。
    {
        petit::Image low(1280, 720, 3, 20);
        EXPECT_FALSE(petit::JumpPromptDetector::is_visible(low.view(), mapper));
        petit::Image mid(1280, 720, 3, 20);
        mid.fill_rect_bgr({952, 371, 80, 80}, 20, 215, 240); // ~34.6% 黄色
        EXPECT_TRUE(petit::JumpPromptDetector::is_visible(mid.view(), mapper));
        petit::Image full(1280, 720, 3, 20);
        full.fill_rect_bgr({924, 343, 136, 136}, 20, 215, 240); // 100% 过饱和
        EXPECT_FALSE(petit::JumpPromptDetector::is_visible(full.view(), mapper));
    }

    // 5. ClaimVision：红点 + 安全词排斥 + header_signature + 兑换码分类。
    {
        petit::Image img(1280, 720, 3, 180);
        img.fill_rect_bgr({180, 160, 8, 8}, 20, 25, 240); // 64px 红点
        EXPECT_TRUE(petit::ClaimVision::has_red_dot(img.view(), {80, 165, 100, 26}, 1.0));

        EXPECT_TRUE(petit::ClaimVision::is_safe_claim_text("一键领取"));
        EXPECT_TRUE(petit::ClaimVision::is_safe_claim_text("领取"));
        EXPECT_FALSE(petit::ClaimVision::is_safe_claim_text("立即购买"));
        EXPECT_FALSE(petit::ClaimVision::is_safe_claim_text("充值领取"));
        EXPECT_FALSE(petit::ClaimVision::is_safe_claim_text("前往"));
        EXPECT_FALSE(petit::ClaimVision::is_safe_claim_text("祈愿"));
        EXPECT_FALSE(petit::ClaimVision::is_safe_claim_text("兑换"));

        const auto s1 = petit::ClaimVision::header_signature(img.view(), {20, 15, 200, 70});
        EXPECT_TRUE(petit::ClaimVision::is_same_header(s1.view(), s1.view()));

        EXPECT_EQ(petit::ClaimVision::classify_redeem_result("兑换成功！"), petit::RedeemStatus::Success);
        EXPECT_EQ(petit::ClaimVision::classify_redeem_result("该兑换码已被使用"), petit::RedeemStatus::TerminalFailed);
        EXPECT_EQ(petit::ClaimVision::classify_redeem_result("操作过于频繁，请稍后再试"), petit::RedeemStatus::Retryable);
        EXPECT_EQ(petit::ClaimVision::classify_redeem_result("活动暂未开启，兑换未成功"), petit::RedeemStatus::Retryable);
    }

    // 6. BeaconDetector：真实 beacon_bullseye.png + 纯蓝天空拒检。
    if (auto p = resolver.resolve_image("nav/beacon_bullseye.png"); p) {
        auto tpl = petit::load_png_file(*p);
        EXPECT_TRUE(tpl.ok());
        petit::BeaconDetector bd;
        bd.set_template(tpl.value);
        petit::Image sky(1280, 720, 3);
        sky.fill_bgr(230, 175, 110);
        EXPECT_FALSE(bd.detect(sky.view(), mapper).has_value());
        blit_image(sky, tpl.value, 610, 210);
        const auto bh = bd.detect(sky.view(), mapper);
        EXPECT_TRUE(bh.has_value());
        EXPECT_TRUE(bh->patch_std >= 32.0);
    }

    // 7. RhythmDetector：30 FPS (dt=0.036s) 单帧切姿确认 + 同键连击 RETRIG 解析 + 横幅快速检测。
    {
        petit::Image bf(1280, 720, 3, 20);
        bf.fill_rect_bgr({540, 190, 40, 15}, 50, 210, 240); // 600px 黄 -> PLAY
        EXPECT_EQ(petit::RhythmDetector::detect_banner_fast(bf.view(), mapper), petit::RhythmBanner::Play);
        bf.fill_rect_bgr({540, 190, 40, 15}, 240, 240, 240); // 600px 白 -> LISTEN
        EXPECT_EQ(petit::RhythmDetector::detect_banner_fast(bf.view(), mapper), petit::RhythmBanner::Listen);

        // 构造 30FPS 采样序列 (dt = 0.036s >= 0.034s)：A 单帧切姿 + A 同键连击 + W 切姿。
        std::vector<petit::RhythmSample> seq;
        const double t0 = 10.0;
        const double t1 = 12.0;
        seq.push_back({10.000, petit::RhythmPose::Idle, 0.90, 0.40, 1.0});
        seq.push_back({10.036, petit::RhythmPose::Idle, 0.90, 0.40, 1.0});
        // t=10.200: 单帧高置信切姿 A (score=0.84, margin=0.25)
        seq.push_back({10.200, petit::RhythmPose::A, 0.84, 0.25, 12.5});
        // 回落谷底武装 RETRIG
        seq.push_back({10.236, petit::RhythmPose::A, 0.72, 0.20, 5.2});
        seq.push_back({10.272, petit::RhythmPose::A, 0.70, 0.18, 4.0});
        // t=10.420: 同键连击脉冲 (motion=15.0, prom=11.0, score rebound 0.85)
        seq.push_back({10.420, petit::RhythmPose::A, 0.85, 0.28, 15.0});
        seq.push_back({10.456, petit::RhythmPose::A, 0.82, 0.24, 9.0});
        // t=10.720: 切姿 W（30FPS 单帧确认）
        seq.push_back({10.720, petit::RhythmPose::W, 0.78, 0.16, 13.0});
        seq.push_back({10.756, petit::RhythmPose::Idle, 0.88, 0.35, 3.0});

        const auto notes = petit::RhythmDetector::parse_listen_notes(seq, t0, t1);
        EXPECT_EQ(notes.size(), std::size_t{3});
        EXPECT_EQ(notes[0].key, petit::RhythmPose::A);
        EXPECT_FALSE(notes[0].is_retrig);
        EXPECT_EQ(notes[1].key, petit::RhythmPose::A);
        EXPECT_TRUE(notes[1].is_retrig);
        EXPECT_EQ(notes[2].key, petit::RhythmPose::W);
    }
}

PETIT_TEST(HudValidMaskJoystickAndBiteGoldRingGuard) {
    // 1. 左下固定摇杆屏蔽区扩至等效 1280x720 的 (x <= 390, y >= 405)。
    const petit::Image m = petit::build_hud_valid_mask_small(1280, 720, false);
    EXPECT_EQ(m.row(405)[390], std::uint8_t{0});
    EXPECT_EQ(m.row(719)[0], std::uint8_t{0});
    EXPECT_EQ(m.row(405)[391], std::uint8_t{255});
    EXPECT_EQ(m.row(404)[390], std::uint8_t{255});

    // 2. BiteDetector::detect_cast_button_gold_ring：空心金环命中，实心铺屏/深蓝待机拒绝。
    petit::CoordMapper mapper(1280, 720);
    petit::Image idle(1280, 720, 3);
    idle.fill_bgr(86, 63, 11);
    EXPECT_FALSE(petit::BiteDetector::detect_cast_button_gold_ring(idle.view(), mapper));

    petit::Image solid_gold(1280, 720, 3);
    solid_gold.fill_bgr(75, 237, 255);
    EXPECT_FALSE(petit::BiteDetector::detect_cast_button_gold_ring(solid_gold.view(), mapper));

    auto draw_ring = [](int cx, int cy, double r_min, double r_max) {
        petit::Image img(1280, 720, 3);
        img.fill_bgr(86, 63, 11);
        for (int y = std::max(0, cy - 100); y < std::min(720, cy + 100); ++y) {
            for (int x = std::max(0, cx - 100); x < std::min(1280, cx + 100); ++x) {
                const double d = std::hypot(x - cx, y - cy);
                if (d >= r_min && d <= r_max) {
                    img.set_bgr(x, y, 75, 225, 252);
                }
            }
        }
        return img;
    };
    const petit::Image pulse_ring = draw_ring(1132, 526, 69.0, 80.0);
    EXPECT_TRUE(petit::BiteDetector::detect_cast_button_gold_ring(pulse_ring.view(), mapper));
    EXPECT_TRUE(petit::BiteDetector::cast_button_gold_ring_ratio(pulse_ring.view(), mapper) >= 0.95);

    const petit::Image centered_ring = draw_ring(1136, 546, 80.0, 88.0);
    EXPECT_TRUE(petit::BiteDetector::detect_cast_button_gold_ring(centered_ring.view(), mapper));
}
