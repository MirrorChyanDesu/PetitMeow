#include "test_framework.hpp"

#include <cmath>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "petit/tasks.hpp"

namespace {

class FakeClock final : public petit::IClock {
public:
    double t = 0.0;
    double now_s() const override { return t; }
    void sleep_s(double seconds) override {
        if (seconds > 0.0) t += seconds;
    }
};

class ScriptedTouchBackend final : public petit::ITouchBackend {
public:
    bool pressed[5] = {false, false, false, false, false};
    int clicks = 0;
    int downs = 0;
    int ups = 0;
    std::vector<petit::Point> clicked_points;

    bool touch_down(int contact, int /*x*/, int /*y*/, int /*pressure*/) override {
        if (contact >= 0 && contact < 5) pressed[contact] = true;
        ++downs;
        return true;
    }
    bool touch_move(int /*contact*/, int /*x*/, int /*y*/, int /*pressure*/) override { return true; }
    bool touch_up(int contact) override {
        if (contact >= 0 && contact < 5) pressed[contact] = false;
        ++ups;
        return true;
    }
    bool click(int x, int y, int /*contact*/, int /*pressure*/) override {
        ++clicks;
        clicked_points.push_back({x, y});
        return true;
    }
    bool swipe(int /*x1*/, int /*y1*/, int /*x2*/, int /*y2*/, int /*dur*/, int /*c*/, int /*p*/) override {
        return true;
    }
};

class LambdaFrameSource final : public petit::IFrameSource {
public:
    std::function<petit::Result<petit::Image>()> fn;
    explicit LambdaFrameSource(std::function<petit::Result<petit::Image>()> f) : fn(std::move(f)) {}
    petit::Result<petit::Image> capture() override { return fn(); }
};

class LambdaOcrProvider final : public petit::IOcrProvider {
public:
    std::function<std::vector<petit::OcrHit>(const petit::ImageView&, const petit::Rect&)> fn;
    explicit LambdaOcrProvider(
        std::function<std::vector<petit::OcrHit>(const petit::ImageView&, const petit::Rect&)> f)
        : fn(std::move(f)) {}
    std::vector<petit::OcrHit> recognize(const petit::ImageView& frame, const petit::Rect& roi) override {
        return fn ? fn(frame, roi) : std::vector<petit::OcrHit>{};
    }
};

class TagHudProbe final : public petit::IHudProbe {
public:
    // 约定：测试合成帧左上角像素 (0,0) 的 R 通道 == 1 表示空闲 HUD，== 0 表示抛竿/收竿中。
    bool is_idle_hud(const petit::ImageView& frame, const petit::CoordMapper& /*mapper*/) override {
        return !frame.empty() && frame.ptr(0, 0)[2] == 1;
    }
    bool is_rod_equipped(const petit::ImageView& /*frame*/, const petit::CoordMapper& /*mapper*/) override {
        return true;
    }
};

petit::Image make_bite_tpl() {
    petit::Image tpl(21, 22, 3);
    tpl.fill_bgr(25, 35, 50);
    for (int y = 2; y < 20; ++y) {
        for (int x = 2; x < 19; ++x) {
            const int d2 = (x - 10) * (x - 10) + (y - 11) * (y - 11);
            if (d2 <= 64 && d2 >= 16) tpl.set_bgr(x, y, 25, 200, 252);
        }
    }
    tpl.fill_rect_bgr({8, 3, 5, 9}, 80, 230, 255);
    return tpl;
}

petit::Image make_tagged_sea(bool idle_hud) {
    petit::Image img(1280, 720, 3);
    img.fill_bgr(165, 130, 60);
    img.set_bgr(0, 0, 0, 0, idle_hud ? 1 : 0);
    return img;
}

void stamp_zero_hunger(petit::Image& img, const petit::CoordMapper& mapper) {
    const auto hroi = mapper.roi("hunger_zero");
    for (int y = 2; y < 18; ++y) {
        for (int x = 1; x < 13; ++x) {
            if (x < 3 || x >= 11 || y < 4 || y >= 16) {
                img.set_bgr(hroi.x + 10 + x, hroi.y + 6 + y, 20, 140, 245);
            }
        }
    }
}

void draw_red_line(petit::Image& img) {
    for (int i = 0; i <= 180; ++i) {
        const int x = 480 + i;
        const int y = 240 + i / 2;
        for (int dy = -1; dy <= 1; ++dy) {
            img.set_bgr(x, y + dy, 20, 20, 240);
        }
    }
}

} // namespace

PETIT_TEST(ExtractCatchNameAndSummary) {
    // 括号优先。
    auto n1 = petit::extract_catch_name({"恭喜首次钓到了「星光鲤」新纪录！"});
    EXPECT_TRUE(n1.has_value());
    EXPECT_EQ(*n1, std::string("星光鲤"));

    // 前缀 + 尾部数量剥离。
    auto n2 = petit::extract_catch_name({"恭喜钓到了 金枪鱼 x2"});
    EXPECT_TRUE(n2.has_value());
    EXPECT_EQ(*n2, std::string("金枪鱼"));

    auto n3 = petit::extract_catch_name({"+1 虹鳟鱼"});
    EXPECT_TRUE(n3.has_value());
    EXPECT_EQ(*n3, std::string("虹鳟鱼"));

    auto n4 = petit::extract_catch_name({"获得 蓝鳍金枪鱼 1条"});
    EXPECT_TRUE(n4.has_value());
    EXPECT_EQ(*n4, std::string("蓝鳍金枪鱼"));

    // dialogue_only 拒绝无前缀普通旁白。
    EXPECT_FALSE(petit::extract_catch_name({"小鲤鱼"}, /*dialogue_only=*/true).has_value());
    EXPECT_TRUE(petit::extract_catch_name({"小鲤鱼"}, /*dialogue_only=*/false).has_value());

    // 忽略词与纯英文/超长过滤。
    EXPECT_FALSE(petit::extract_catch_name({"点击继续"}).has_value());
    EXPECT_FALSE(petit::extract_catch_name({"新纪录"}).has_value());
    EXPECT_FALSE(petit::extract_catch_name({"GoldenFish"}).has_value());
    EXPECT_FALSE(petit::extract_catch_name({"获得 一二三四五六七八九十一"}).has_value());

    std::map<std::string, int> counts{{"金枪鱼", 3}, {"星光鲤", 1}};
    const std::string summary = petit::format_harvest_summary(counts, 5);
    EXPECT_EQ(summary, std::string("金枪鱼 ×3、星光鲤 ×1（未识别名称 ×1）"));
}

PETIT_TEST(FixedFishingFullFlowWithRedlineReleaseInvariant) {
    petit::CoordMapper mapper(1280, 720);
    FakeClock clock;
    ScriptedTouchBackend backend;
    petit::TouchGuard guard(backend, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::ThermalPolicy thermal;
    petit::BiteDetector bite;
    const auto tpl = make_bite_tpl();
    EXPECT_TRUE(bite.set_template(tpl, 1.0));
    petit::FoodVision food;
    petit::DialogueDetector dialogue;
    TagHudProbe hud;

    enum class Phase { Idle, Casting, Waiting, Bite, ReelingLift, ReelingRed, ReelingClear, CaughtIdle };
    Phase phase = Phase::Idle;
    double reel_start = 0.0;
    int red_captures = 0;
    bool red_capture_held_violation = false;
    int clear_frames = 0;

    LambdaFrameSource frames([&]() -> petit::Result<petit::Image> {
        if (phase == Phase::Idle) {
            if (backend.downs > 0) {
                phase = Phase::Casting;
                return petit::Result<petit::Image>::success(make_tagged_sea(false));
            }
            return petit::Result<petit::Image>::success(make_tagged_sea(true));
        }
        if (phase == Phase::Casting) {
            phase = Phase::Waiting;
            return petit::Result<petit::Image>::success(make_tagged_sea(false));
        }
        if (phase == Phase::Waiting) {
            phase = Phase::Bite;
            auto img = make_tagged_sea(false);
            for (int y = 0; y < tpl.height(); ++y) {
                for (int x = 0; x < tpl.width(); ++x) {
                    const auto* p = tpl.ptr(x, y);
                    img.set_bgr(600 + x, 300 + y, p[0], p[1], p[2]);
                }
            }
            return petit::Result<petit::Image>::success(std::move(img));
        }
        if (phase == Phase::Bite) {
            reel_start = clock.now_s();
            phase = Phase::ReelingLift;
            return petit::Result<petit::Image>::success(make_tagged_sea(false));
        }
        if (phase == Phase::ReelingLift) {
            if (clock.now_s() - reel_start >= 1.15) {
                phase = Phase::ReelingRed;
                auto img = make_tagged_sea(false);
                draw_red_line(img);
                return petit::Result<petit::Image>::success(std::move(img));
            }
            return petit::Result<petit::Image>::success(make_tagged_sea(false));
        }
        if (phase == Phase::ReelingRed) {
            ++red_captures;
            // 不变量：进入红线控线态后的每一次抓帧都必须保持松键！
            if (backend.pressed[0]) {
                red_capture_held_violation = true;
            }
            if (red_captures >= 5) {
                phase = Phase::ReelingClear;
                return petit::Result<petit::Image>::success(make_tagged_sea(false));
            }
            auto img = make_tagged_sea(false);
            draw_red_line(img);
            return petit::Result<petit::Image>::success(std::move(img));
        }
        if (phase == Phase::ReelingClear) {
            if (++clear_frames >= 2) {
                phase = Phase::CaughtIdle;
            }
            return petit::Result<petit::Image>::success(make_tagged_sea(false));
        }
        return petit::Result<petit::Image>::success(make_tagged_sea(true));
    });

    LambdaOcrProvider ocr([&](const petit::ImageView& /*f*/, const petit::Rect& roi) {
        std::vector<petit::OcrHit> hits;
        if (roi == mapper.roi("catch_toast") && phase == Phase::CaughtIdle) {
            hits.push_back({"获得 金枪鱼 x1", roi, 0.99});
        }
        return hits;
    });

    petit::TaskContext ctx{};
    ctx.frames = &frames;
    ctx.touch = &guard;
    ctx.ocr = &ocr;
    ctx.clock = &clock;
    ctx.mapper = &mapper;
    ctx.thermal = &thermal;
    ctx.bite = &bite;
    ctx.food = &food;
    ctx.dialogue = &dialogue;
    ctx.hud_probe = &hud;

    auto cfg = petit::FixedFishingConfig::from_json(
        R"({"max_casts":1,"cast_hold_ms":350,"bite_timeout_s":18,"reel_timeout_s":45,"auto_eat":true,"ocr_catch_name":true,"gentle_redline":true})");
    const auto res = petit::run_fixed_fishing(ctx, cfg);

    EXPECT_EQ(res.reason, petit::FishingStopReason::CompletedMaxCasts);
    EXPECT_EQ(res.casts_attempted, 1);
    EXPECT_EQ(res.total_catches, 1);
    EXPECT_TRUE(res.red_events >= 1);
    EXPECT_TRUE(res.pulse_taps >= 1);
    EXPECT_FALSE(red_capture_held_violation);
    EXPECT_FALSE(backend.pressed[0]);
    EXPECT_EQ(res.harvest_counts.at("金枪鱼"), 1);
}

PETIT_TEST(FixedFishingEatCircuitBreakerAndOvereatCancel) {
    petit::CoordMapper mapper(1280, 720);
    FakeClock clock;
    ScriptedTouchBackend backend;
    petit::TouchGuard guard(backend, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::ThermalPolicy thermal;
    petit::BiteDetector bite;
    EXPECT_TRUE(bite.set_template(make_bite_tpl(), 1.0));
    petit::FoodVision food;
    petit::DialogueDetector dialogue;
    TagHudProbe hud;

    // 1. 持续零饥饿不恢复 -> 达到 MAX_EAT_ATTEMPTS=2 后必须熔断！
    LambdaFrameSource always_hungry([&]() {
        auto img = make_tagged_sea(true);
        stamp_zero_hunger(img, mapper);
        return petit::Result<petit::Image>::success(std::move(img));
    });
    LambdaOcrProvider empty_ocr(nullptr);

    petit::TaskContext ctx{};
    ctx.frames = &always_hungry;
    ctx.touch = &guard;
    ctx.ocr = &empty_ocr;
    ctx.clock = &clock;
    ctx.mapper = &mapper;
    ctx.thermal = &thermal;
    ctx.bite = &bite;
    ctx.food = &food;
    ctx.dialogue = &dialogue;
    ctx.hud_probe = &hud;

    petit::FixedFishingConfig cfg{};
    cfg.max_casts = 5;
    const auto res = petit::run_fixed_fishing(ctx, cfg);
    EXPECT_EQ(res.reason, petit::FishingStopReason::EatCircuitBroken);
    EXPECT_EQ(res.eat_attempts, petit::kMaxEatAttempts);
    EXPECT_EQ(backend.clicks, petit::kMaxEatAttempts);

    // 2. 过饱确认弹窗：点击吃食后弹出"还不是很饿"与"取消"，自动点取消且不连按二次吃食。
    backend.clicks = 0;
    backend.clicked_points.clear();
    int eat_polls = 0;
    LambdaOcrProvider overeat_ocr([&](const petit::ImageView& /*f*/, const petit::Rect& roi) {
        std::vector<petit::OcrHit> hits;
        if (eat_polls > 0 && roi == mapper.roi("overeat_choice")) {
            hits.push_back({"继续食用", {862, 354, 125, 46}, 0.98});
            hits.push_back({"取消", {862, 410, 88, 47}, 0.99});
        }
        return hits;
    });
    LambdaFrameSource overeat_frames([&]() {
        if (backend.clicks > 0) ++eat_polls;
        auto img = make_tagged_sea(true);
        stamp_zero_hunger(img, mapper);
        return petit::Result<petit::Image>::success(std::move(img));
    });
    ctx.frames = &overeat_frames;
    ctx.ocr = &overeat_ocr;

    const auto eat_res = petit::run_auto_eat(ctx, petit::AutoEatConfig{});
    EXPECT_EQ(eat_res.outcome, petit::EatOutcome::OvereatDismissed);
    EXPECT_TRUE(eat_res.overeat_cancelled);
    EXPECT_EQ(eat_res.attempts, 1);
    EXPECT_EQ(backend.clicks, 2); // 1 次吃食 + 1 次点击"取消"
    EXPECT_EQ(backend.clicked_points[1], (petit::Point{906, 433}));
}

PETIT_TEST(FixedFishingBagFullRejectSpotAndThermalPause) {
    petit::CoordMapper mapper(1280, 720);
    FakeClock clock;
    ScriptedTouchBackend backend;
    petit::TouchGuard guard(backend, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::ThermalPolicy thermal;
    petit::BiteDetector bite;
    EXPECT_TRUE(bite.set_template(make_bite_tpl(), 1.0));
    TagHudProbe hud;
    LambdaFrameSource idle_frames([&]() { return petit::Result<petit::Image>::success(make_tagged_sea(true)); });

    petit::TaskContext ctx{};
    ctx.frames = &idle_frames;
    ctx.touch = &guard;
    ctx.clock = &clock;
    ctx.mapper = &mapper;
    ctx.thermal = &thermal;
    ctx.bite = &bite;
    ctx.hud_probe = &hud;

    // 背包已满。
    LambdaOcrProvider bag_ocr([&](const petit::ImageView&, const petit::Rect&) {
        return std::vector<petit::OcrHit>{{"背包空间不足", {400, 180, 200, 40}, 0.98}};
    });
    ctx.ocr = &bag_ocr;
    EXPECT_EQ(petit::run_fixed_fishing(ctx, petit::FixedFishingConfig{}).reason,
              petit::FishingStopReason::BagFullOrToolBroken);

    // 抛竿被拒。
    LambdaOcrProvider reject_ocr([&](const petit::ImageView&, const petit::Rect&) {
        if (backend.downs > 0) {
            return std::vector<petit::OcrHit>{{"离水面近一点再试", {400, 180, 200, 40}, 0.98}};
        }
        return std::vector<petit::OcrHit>{};
    });
    ctx.ocr = &reject_ocr;
    EXPECT_EQ(petit::run_fixed_fishing(ctx, petit::FixedFishingConfig{}).reason,
              petit::FishingStopReason::RejectCastSpot);

    // 温控 pause。
    thermal.set_state_for_test({petit::ThermalLevel::Pause, 48.0, 0.0, 1, true});
    EXPECT_EQ(petit::run_fixed_fishing(ctx, petit::FixedFishingConfig{}).reason,
              petit::FishingStopReason::ThermalPaused);
}

PETIT_TEST(AutoDialogueAdvancesWaitsDotsAndPausesOnChoice) {
    petit::CoordMapper mapper(1280, 720);
    FakeClock clock;
    ScriptedTouchBackend backend;
    petit::TouchGuard guard(backend, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::DialogueDetector dd;

    int step = 0;
    LambdaFrameSource frames([&]() {
        petit::Image img(1280, 720, 3);
        img.fill_bgr(90, 110, 90);
        img.fill_rect_bgr({350, 528, 580, 168}, 212, 234, 236);
        img.fill_rect_bgr({420, 575, 160, 14}, 60, 75, 95);
        if (step == 1) {
            // 三点等待波浪：不点击。
            img.fill_rect_bgr({614, 670, 10, 10}, 120, 130, 140);
            img.fill_rect_bgr({636, 670, 10, 10}, 120, 130, 140);
            img.fill_rect_bgr({658, 670, 10, 10}, 120, 130, 140);
        } else if (step >= 2) {
            // 选项胶囊：暂停。
            img.fill_rect_bgr({880, 280, 140, 44}, 42, 46, 53);
            img.fill_rect_bgr({900, 294, 60, 12}, 235, 235, 235);
        }
        ++step;
        return petit::Result<petit::Image>::success(std::move(img));
    });

    petit::TaskContext ctx{};
    ctx.frames = &frames;
    ctx.touch = &guard;
    ctx.clock = &clock;
    ctx.mapper = &mapper;
    ctx.dialogue = &dd;

    const auto cfg = petit::AutoDialogueConfig::from_json(R"({"pause_on_choice":true,"tap_while_typing":true})");
    const auto res = petit::run_auto_dialogue(ctx, cfg);
    EXPECT_EQ(res.reason, petit::DialogueStopReason::PausedOnChoice);
    EXPECT_EQ(res.taps, 1);
    EXPECT_EQ(res.waiting_dots_polls, 1);
}
