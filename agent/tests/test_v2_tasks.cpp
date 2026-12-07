#include "test_framework.hpp"

#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

#include "petit/coord_mapper.hpp"
#include "petit/exploration_vision.hpp"
#include "petit/json_lite.hpp"
#include "petit/png_loader.hpp"
#include "petit/resource_resolver.hpp"
#include "petit/tasks.hpp"
#include "petit/tasks_v2.hpp"
#include "petit/touch_guard.hpp"
#include "../src/task_internal.hpp"

namespace fs = std::filesystem;

namespace {

class FakeClock final : public petit::IClock {
public:
    double t = 10.0;
    double now_s() const override { return t; }
    void sleep_s(double s) override {
        if (s > 0.0) t += s;
    }
};

class MockTouch final : public petit::ITouchBackend {
public:
    std::vector<petit::Point> clicks;
    int total_ops = 0;

    bool touch_down(int, int, int, int) override { ++total_ops; return true; }
    bool touch_move(int, int, int, int) override { ++total_ops; return true; }
    bool touch_up(int) override { ++total_ops; return true; }
    bool click(int x, int y, int, int) override {
        ++total_ops;
        clicks.push_back({x, y});
        return true;
    }
    bool swipe(int, int, int, int, int, int, int) override { ++total_ops; return true; }
};

class ScriptFrameSource final : public petit::IFrameSource {
public:
    explicit ScriptFrameSource(std::function<petit::Image(int)> f) : fn(std::move(f)) {}
    std::function<petit::Image(int)> fn;
    int index = 0;
    petit::Result<petit::Image> capture() override {
        return petit::Result<petit::Image>::success(fn(index++));
    }
};

class ScriptOcr final : public petit::IOcrProvider {
public:
    explicit ScriptOcr(std::function<std::vector<petit::OcrHit>(const petit::Rect&)> f) : fn(std::move(f)) {}
    std::function<std::vector<petit::OcrHit>(const petit::Rect&)> fn;
    std::vector<petit::OcrHit> recognize(const petit::ImageView&, const petit::Rect& roi) override {
        return fn ? fn(roi) : std::vector<petit::OcrHit>{};
    }
};

class RecordingInput final : public petit::IInputTextProvider {
public:
    std::vector<std::string> texts;
    bool input_text(std::string_view t) override {
        texts.emplace_back(t);
        return true;
    }
};

class RecordingLauncher final : public petit::IAppLauncher {
public:
    std::vector<std::string> launched;
    bool start_app(std::string_view pkg) override {
        launched.emplace_back(pkg);
        return true;
    }
};

struct TempDir {
    fs::path p;
    explicit TempDir(const std::string& tag) {
        const auto s = std::chrono::steady_clock::now().time_since_epoch().count();
        p = fs::temp_directory_path() / ("petit_v2_test_" + tag + "_" + std::to_string(s));
        fs::create_directories(p);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(p, ec);
    }
};

petit::Image blank_frame(std::uint8_t b = 40, std::uint8_t g = 40, std::uint8_t r = 40) {
    petit::Image img(1280, 720, 3);
    img.fill_bgr(b, g, r);
    return img;
}

bool roi_overlaps(const petit::Rect& a, const petit::Rect& b) {
    return a.x < b.right() && a.right() > b.x && a.y < b.bottom() && a.bottom() > b.y;
}

} // namespace

// 1. PetitStartGame：开始游戏 -> 进入游戏 -> 进服弹窗 -> 单帧 HUD 闪现不算 -> 连续 2 帧 HUD 才成功。
PETIT_TEST(StartGameFullSequenceRequiresTwoConsecutiveHudFrames) {
    FakeClock clock;
    int stage = 0;
    // stage: 0=开始游戏, 1=进入游戏, 2=进服弹窗, 3=单帧HUD闪现, 4=过场黑屏(打断streak), 5=HUD第1帧, 6=HUD第2帧
    class StageTouch final : public petit::ITouchBackend {
    public:
        explicit StageTouch(int& st) : st_(st) {}
        int& st_;
        bool touch_down(int, int, int, int) override { return true; }
        bool touch_move(int, int, int, int) override { return true; }
        bool touch_up(int) override { return true; }
        bool click(int, int, int, int) override {
            if (st_ == 0) st_ = 1;
            else if (st_ == 1) st_ = 2;
            else if (st_ == 2) st_ = 3;
            return true;
        }
        bool swipe(int, int, int, int, int, int, int) override { return true; }
    };
    StageTouch touch_be(stage);
    petit::TouchGuard guard(touch_be, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);
    int post_popup_frames = 0;

    ScriptFrameSource frames{[&](int) {
        if (stage >= 3) {
            ++post_popup_frames; // 1=闪现HUD, 2=黑屏打断, 3=HUD#1, 4=HUD#2
        }
        return blank_frame();
    }};
    ScriptOcr ocr{[&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        if (stage == 0 && roi == mapper.roi("title_btn")) {
            return {{"开始游戏", {590, 575, 100, 36}, 0.99}};
        }
        if (stage == 1 && roi == mapper.roi("title_btn")) {
            return {{"进入游戏", {590, 575, 100, 36}, 0.99}};
        }
        if (stage == 2 && roi == mapper.roi("reward_prompt")) {
            return {{"点击屏幕继续", {560, 650, 160, 36}, 0.99}};
        }
        if (stage >= 3 && roi == mapper.roi("top_right_hud") &&
            (post_popup_frames == 1 || post_popup_frames == 3 || post_popup_frames == 4)) {
            return {{"活动中心", {1020, 20, 80, 30}, 0.99}};
        }
        return {};
    }};

    petit::TaskContext ctx{};
    ctx.frames = &frames;
    ctx.touch = &guard;
    ctx.ocr = &ocr;
    ctx.clock = &clock;
    ctx.mapper = &mapper;

    petit::StartGameConfig cfg{};
    cfg.timeout_s = 120.0;
    const auto res = petit::run_start_game(ctx, cfg);
    EXPECT_TRUE(res.success);
    EXPECT_EQ(res.last_stage, petit::StartGameStage::ReadyHud);
    EXPECT_EQ(res.start_clicks, 1);
    EXPECT_EQ(res.enter_clicks, 1);
    EXPECT_EQ(res.popups_dismissed, 1);
    EXPECT_FALSE(res.stop_requested);
    EXPECT_EQ(post_popup_frames, 4); // 证明单帧闪现(frame 1)被 frame 2 打断，必须连续 2 帧(3,4)
}

// 1b. 回归测试：纯白(255)/纯黑(0)/纯灰(128) 开屏下 CCoeffNormed 与 TemplateHudProbe 必须返回 0.0，绝不误判进服！
PETIT_TEST(StartGameRejectsWhiteSplashAndFlatTemplateMatch) {
    petit::Image tpl(43, 55, 3);
    for (int y = 0; y < tpl.height(); ++y) {
        auto* row = tpl.row(y);
        for (int x = 0; x < tpl.width(); ++x) {
            const std::uint8_t v = ((x + y) % 5 == 0 || (x > 16 && x < 26 && y > 8 && y < 46)) ? 245 : 42;
            row[x * 3 + 0] = v;
            row[x * 3 + 1] = v;
            row[x * 3 + 2] = v;
        }
    }
    petit::TemplateHudProbe probe;
    probe.set_rod_action_template(tpl);
    petit::CoordMapper mapper(1280, 720);

    for (const std::uint8_t solid : {std::uint8_t{255}, std::uint8_t{0}, std::uint8_t{128}}) {
        petit::Image frame = blank_frame(solid, solid, solid);
        EXPECT_NEAR(probe.rod_match_score(frame.view(), mapper), 0.0, 1e-6);
        EXPECT_FALSE(probe.is_idle_hud(frame.view(), mapper));
        const auto m = petit::match_template_best(
            petit::to_gray8(frame.view().subview({1118, 632, 74, 80})).view(),
            petit::to_gray8(tpl.view()).view(),
            petit::MatchMethod::CCoeffNormed);
        EXPECT_NEAR(m.score, 0.0, 1e-6);
    }

    // 真实开屏序列：白屏 miHoYo(2帧) -> 健康忠告(1帧) -> 下半屏宽区域「开始游戏」 -> 「点击进入」 -> 连续2帧主世界
    FakeClock clock;
    int seq = 0;
    bool clicked_start = false;
    bool clicked_enter = false;
    class WideTouch final : public petit::ITouchBackend {
    public:
        WideTouch(bool& s, bool& e) : s_(s), e_(e) {}
        bool& s_;
        bool& e_;
        bool touch_down(int, int, int, int) override { return true; }
        bool touch_move(int, int, int, int) override { return true; }
        bool touch_up(int) override { return true; }
        bool click(int, int, int, int) override {
            if (!s_) s_ = true;
            else if (!e_) e_ = true;
            return true;
        }
        bool swipe(int, int, int, int, int, int, int) override { return true; }
    } touch_be(clicked_start, clicked_enter);
    petit::TouchGuard guard(touch_be, petit::capability_for_backend(petit::BackendMode::Shizuku));
    ScriptFrameSource frames{[&](int) {
        ++seq;
        if (seq <= 2) return blank_frame(255, 255, 255); // 纯白 miHoYo 开屏
        return blank_frame(90, 120, 150);
    }};
    const petit::Rect wide_roi = mapper.map_roi({petit::Anchor::BottomCenter, -490.0, -340.0, 980.0, 320.0});
    ScriptOcr ocr{[&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        if (seq <= 2) return {};
        if (seq == 3 && roi == mapper.roi("center_dialog")) {
            return {{"抵制不良游戏", {460, 300, 200, 36}, 0.99}};
        }
        if (seq >= 4 && !clicked_start && roi == wide_roi) {
            return {{"开始游戏", {580, 480, 120, 36}, 0.98}};
        }
        if (clicked_start && !clicked_enter && roi == wide_roi) {
            return {{"点击进入", {580, 500, 120, 36}, 0.98}};
        }
        if (clicked_enter && roi == mapper.roi("top_right_hud")) {
            return {{"络米足迹", {1010, 20, 90, 30}, 0.99}};
        }
        return {};
    }};
    petit::TaskContext ctx{};
    ctx.frames = &frames;
    ctx.touch = &guard;
    ctx.ocr = &ocr;
    ctx.hud_probe = &probe;
    ctx.clock = &clock;
    ctx.mapper = &mapper;
    petit::StartGameConfig cfg{};
    cfg.timeout_s = 120.0;
    const auto res = petit::run_start_game(ctx, cfg);
    EXPECT_TRUE(res.success);
    EXPECT_EQ(res.start_clicks, 1);
    EXPECT_EQ(res.enter_clicks, 1);
    EXPECT_TRUE(seq >= 7); // 绝不能在 seq==2 纯白开屏退出
}

// 2. PetitStartGame：热更新确认 + 重启弹窗重拉起。
PETIT_TEST(StartGameHotUpdateAndRestartAutoRelaunch) {
    FakeClock clock;
    int phase = 0; // 0=热更新, 1=重启弹窗, 2=重拉起后HUD
    class PhaseTouch final : public petit::ITouchBackend {
    public:
        explicit PhaseTouch(int& ph) : ph_(ph) {}
        int& ph_;
        bool touch_down(int, int, int, int) override { return true; }
        bool touch_move(int, int, int, int) override { return true; }
        bool touch_up(int) override { return true; }
        bool click(int, int, int, int) override {
            if (ph_ < 2) ++ph_;
            return true;
        }
        bool swipe(int, int, int, int, int, int, int) override { return true; }
    };
    PhaseTouch touch_be(phase);
    petit::TouchGuard guard(touch_be, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);
    RecordingLauncher launcher;

    ScriptFrameSource frames{[&](int) { return blank_frame(); }};
    ScriptOcr ocr{[&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        if (phase == 0 && roi == mapper.roi("center_dialog")) {
            return {{"发现新版本资源更新", {450, 260, 240, 36}, 0.99},
                    {"立即更新", {590, 420, 100, 36}, 0.99}};
        }
        if (phase == 1 && roi == mapper.roi("center_dialog")) {
            return {{"更新完成需要重启游戏", {450, 260, 240, 36}, 0.99},
                    {"确认", {590, 420, 100, 36}, 0.99}};
        }
        if (phase >= 2 && roi == mapper.roi("top_right_hud")) {
            return {{"星湾", {1050, 20, 60, 30}, 0.99}};
        }
        return {};
    }};

    petit::TaskContext ctx{};
    ctx.frames = &frames;
    ctx.touch = &guard;
    ctx.ocr = &ocr;
    ctx.clock = &clock;
    ctx.mapper = &mapper;
    ctx.app_launcher = &launcher;

    petit::StartGameConfig cfg{};
    cfg.package = "com.miHoYo.Planet";
    cfg.auto_relaunch = true;
    const auto res = petit::run_start_game(ctx, cfg);
    EXPECT_TRUE(res.success);
    EXPECT_EQ(res.update_confirms, 1);
    EXPECT_EQ(res.restart_confirms, 1);
    EXPECT_EQ(res.relaunches, 1);
    EXPECT_EQ(launcher.launched.size(), std::size_t{1});
    EXPECT_EQ(launcher.launched[0], std::string("com.miHoYo.Planet"));
}

// 3. PetitStartGame：验证码登录守卫绝不盲点 + 超时返回 false 并 post_stop。
PETIT_TEST(StartGameLoginGuardNeverClicksBlindlyAndTimeoutPostsStop) {
    FakeClock clock;
    MockTouch touch_be;
    petit::TouchGuard guard(touch_be, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);
    bool stop_called = false;

    ScriptFrameSource frames{[&](int) { return blank_frame(); }};
    ScriptOcr ocr{[&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        if (roi_overlaps(roi, mapper.roi("center_dialog"))) {
            return {{"请输入手机验证码登录", {460, 280, 240, 36}, 0.99},
                    {"确认", {590, 420, 100, 36}, 0.99}};
        }
        return {};
    }};

    petit::TaskContext ctx{};
    ctx.frames = &frames;
    ctx.touch = &guard;
    ctx.ocr = &ocr;
    ctx.clock = &clock;
    ctx.mapper = &mapper;
    ctx.request_task_stop = [&]() { stop_called = true; };

    petit::StartGameConfig cfg{};
    cfg.timeout_s = 10.0;
    const auto res = petit::run_start_game(ctx, cfg);
    EXPECT_FALSE(res.success);
    EXPECT_EQ(res.last_stage, petit::StartGameStage::TimedOut);
    EXPECT_TRUE(res.login_guard_triggered);
    EXPECT_TRUE(res.stop_requested);
    EXPECT_TRUE(stop_called);
    EXPECT_EQ(touch_be.clicks.size(), std::size_t{0}); // 严禁盲点！
}

// 4. PetitClaimMail & PetitClaimEvents（严排 购买/充值/前往/祈愿）。
PETIT_TEST(ClaimMailAndEventsRespectForbiddenKeywords) {
    FakeClock clock;
    MockTouch touch_be;
    petit::TouchGuard guard(touch_be, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);

    // 4a. Mail
    {
        int mail_claims = 0;
        ScriptFrameSource frames{[](int) { return blank_frame(); }};
        ScriptOcr ocr{[&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
            if (roi.y < 100 && roi.x < 100) return {{"飞件箱", {40, 30, 80, 30}, 0.99}};
            if (roi.y >= 600 && roi.x >= 200 && mail_claims < 2) {
                ++mail_claims;
                return {{"领取全部", {280, 645, 90, 32}, 0.99}};
            }
            return {};
        }};
        petit::TaskContext ctx{};
        ctx.frames = &frames; ctx.touch = &guard; ctx.ocr = &ocr; ctx.clock = &clock; ctx.mapper = &mapper;
        const auto r = petit::run_claim_mail(ctx, petit::ClaimMailConfig{false});
        EXPECT_TRUE(r.ok);
        EXPECT_EQ(r.tabs_visited, 2);
        EXPECT_EQ(r.claimed_count, 2);
    }

    // 4b. Events：只点安全「一键领取」，严排「立即购买 / 充值 / 前往 / 祈愿」。
    {
        touch_be.clicks.clear();
        int safe_left = 1;
        ScriptFrameSource frames{[](int) { return blank_frame(); }};
        ScriptOcr ocr{[&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
            if (roi.x < 100 && roi.y < 100) return {{"活动中心", {40, 30, 100, 30}, 0.99}};
            if (roi.x < 100 && roi.y >= 120) return {{"每日签到", {60, 180, 110, 32}, 0.99}};
            if (roi.x >= 270) {
                std::vector<petit::OcrHit> list = {
                    {"立即购买", {400, 500, 90, 30}, 0.99},
                    {"去充值", {520, 500, 90, 30}, 0.99},
                    {"前往", {640, 500, 60, 30}, 0.99},
                    {"祈愿", {760, 500, 60, 30}, 0.99},
                };
                if (safe_left > 0) {
                    --safe_left;
                    list.push_back({"一键领取", {920, 520, 100, 36}, 0.99});
                }
                return list;
            }
            return {};
        }};
        petit::TaskContext ctx{};
        ctx.frames = &frames; ctx.touch = &guard; ctx.ocr = &ocr; ctx.clock = &clock; ctx.mapper = &mapper;
        const auto r = petit::run_claim_events(ctx, petit::ClaimEventsConfig{3});
        EXPECT_TRUE(r.ok);
        EXPECT_EQ(r.claimed_count, 1);
        EXPECT_TRUE(r.skipped_forbidden >= 4);
        // 核验没有任何点击落在付费按钮 (400..820, 500..530)。
        for (const auto& pt : touch_be.clicks) {
            EXPECT_FALSE(pt.x >= 400 && pt.x <= 820 && pt.y >= 500 && pt.y <= 530);
        }
    }
}

// 5. PetitRedeemCodes：读取 redeem_codes.json + 自定义码去重 + 结果汇总。
PETIT_TEST(RedeemCodesLoadsJsonDedupsAndSummarizes) {
    TempDir tmp("redeem");
    fs::create_directories(tmp.p / "resource/data");
    {
        std::ofstream ofs(tmp.p / "resource/data/redeem_codes.json", std::ios::binary);
        ofs << R"({"updated_at":"2026-12-04","codes":["CODE_OK","CODE_USED"]})";
    }
    petit::ResourceResolver rr(tmp.p / "resource", tmp.p / "overrides");

    FakeClock clock;
    MockTouch touch_be;
    petit::TouchGuard guard(touch_be, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);
    RecordingInput input;

    ScriptFrameSource frames{[](int) { return blank_frame(); }};
    ScriptOcr ocr{[&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        if (roi.y == 140 && roi.h == 105) return {{"请输入兑换码", {576, 162, 128, 23}, 0.99}};
        if (roi.y == 405 && roi.h == 95) return {{"兑换", {600, 440, 80, 26}, 0.99}};
        if (roi.y == 140 && roi.h == 380) return {{"兑换提示", {580, 200, 100, 30}, 0.99}};
        if (roi.y == 210 && roi.h == 200) {
            const std::size_t n = input.texts.size();
            if (n == 1) return {{"兑换成功，奖励已发至飞件箱", {460, 300, 260, 30}, 0.99}};
            if (n == 2) return {{"该兑换码已被使用", {460, 300, 220, 30}, 0.99}};
            return {{"操作过于频繁，请稍后再试", {460, 300, 220, 30}, 0.99}};
        }
        return {};
    }};

    petit::TaskContext ctx{};
    ctx.frames = &frames; ctx.touch = &guard; ctx.ocr = &ocr; ctx.clock = &clock;
    ctx.mapper = &mapper; ctx.text_input = &input; ctx.resolver = &rr;

    petit::RedeemCodesConfig cfg{};
    cfg.use_builtin = true;
    cfg.custom_codes = "code_ok, CODE_RETRY"; // code_ok 大小写去重
    const auto r = petit::run_redeem_codes(ctx, cfg);
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.total_attempted, 3);
    EXPECT_EQ(r.succeeded, 1);
    EXPECT_EQ(r.already_or_invalid, 1);
    EXPECT_EQ(r.retryable_errors, 1);
}

// 5b. 手机端完整导航（慢速手机展开动画 -> 左侧竖排设置栏 -> 账号 -> 前往兑换 -> Unity 底部输入条确定 -> 珊瑚红内联气泡 + 倒计时 -> 清空 -> 退回大世界）。
PETIT_TEST(RedeemCodesMobileFullNavigationAndUnityBar) {
    enum class Screen { World, PhoneAnimating, PhoneOpen, SettingsCtrl, SettingsAccount, Modal };
    Screen screen = Screen::World;
    int phone_polls = 0;
    bool unity_bar_open = false;
    bool inline_err_visible = false;
    int cooldown_polls = 0;
    int unity_confirm_clicks = 0;
    int clear_clicks = 0;

    struct StateTouch final : petit::ITouchBackend {
        std::function<void(int, int)> on_click;
        bool click(int x, int y, int, int) override {
            if (on_click) on_click(x, y);
            return true;
        }
        bool touch_down(int, int, int, int) override { return true; }
        bool touch_move(int, int, int, int) override { return true; }
        bool touch_up(int) override { return true; }
        bool swipe(int, int, int, int, int, int, int) override { return true; }
    } touch_be;

    touch_be.on_click = [&](int x, int y) {
        if (screen == Screen::World && x >= 42 && x <= 88 && y >= 11 && y <= 42) {
            screen = Screen::PhoneAnimating;
            phone_polls = 0;
        } else if (screen == Screen::PhoneOpen && x >= 175 && x <= 225 && y >= 630 && y <= 676) {
            screen = Screen::SettingsCtrl;
        } else if (screen == Screen::PhoneOpen && x >= 53 && x <= 107 && y >= 43 && y <= 95) {
            screen = Screen::World;
        } else if (screen == Screen::SettingsCtrl && x >= 42 && x <= 98 && y >= 408 && y <= 464) {
            screen = Screen::SettingsAccount;
        } else if ((screen == Screen::SettingsCtrl || screen == Screen::SettingsAccount) && x >= 1180 && y <= 80) {
            screen = Screen::PhoneOpen;
        } else if (screen == Screen::SettingsAccount && x >= 941 && x <= 1168 && y >= 226 && y <= 279) {
            screen = Screen::Modal;
        } else if (screen == Screen::Modal) {
            if (unity_bar_open && x >= 1155 && y >= 616) {
                unity_bar_open = false;
                ++unity_confirm_clicks;
            } else if (x >= 738 && x <= 762 && y >= 301 && y <= 325) {
                inline_err_visible = false;
                ++clear_clicks;
            } else if (x >= 440 && x <= 730 && y >= 289 && y <= 337) {
                unity_bar_open = true;
            } else if (x >= 519 && x <= 761 && y >= 423 && y <= 481) {
                inline_err_visible = true;
                cooldown_polls = 2;
            } else if (x >= 880 && x <= 920 && y >= 155 && y <= 198) {
                screen = Screen::SettingsAccount;
            }
        }
    };

    FakeClock clock;
    petit::TouchGuard guard(touch_be, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);
    RecordingInput input;

    ScriptFrameSource frames{[&](int) {
        if (screen == Screen::PhoneAnimating) {
            if (++phone_polls >= 3) screen = Screen::PhoneOpen;
        }
        petit::Image img = blank_frame();
        if (screen == Screen::Modal && inline_err_visible) {
            // BGR 珊瑚红（对应实测 RGB≈(201, 100, 72)）
            img.fill_rect_bgr({543, 239, 194, 38}, 72, 100, 201);
        }
        if (screen == Screen::Modal && unity_bar_open) {
            img.fill_rect_bgr({0, 616, 1280, 104}, 255, 255, 255);
        }
        return img;
    }};

    ScriptOcr ocr{[&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        if (screen == Screen::PhoneOpen && roi == mapper.roi("phone_apps")) {
            return {{"络米足迹", {485, 236, 66, 20}, 0.98}};
        }
        if (screen == Screen::SettingsCtrl && roi.x == 40 && roi.y == 15) {
            return {{"设置", {97, 20, 36, 18}, 0.98}, {"控制", {97, 45, 47, 22}, 0.98}};
        }
        if (screen == Screen::SettingsAccount) {
            if (roi.x == 40 && roi.y == 15) return {{"设置", {97, 20, 36, 18}, 0.98}, {"账号", {97, 45, 47, 22}, 0.98}};
            if (roi.x == 900 && roi.y == 165) return {{"前往兑换", {1000, 242, 108, 22}, 0.98}};
        }
        if (screen == Screen::Modal) {
            if (roi.y == 140 && roi.h == 105) return {{"请输入兑换码", {576, 162, 128, 23}, 0.99}};
            if (unity_bar_open && roi.x == 1120 && roi.y == 600) return {{"确定", {1188, 656, 53, 25}, 0.99}};
            if (roi.y == 405 && roi.h == 95) {
                if (cooldown_polls > 0) {
                    --cooldown_polls;
                    return {{"兑换（3s）", {604, 440, 101, 24}, 0.99}};
                }
                return {{"兑换", {615, 440, 50, 24}, 0.99}};
            }
            if (inline_err_visible && roi.y == 225 && roi.h == 68) {
                return {{"兑换码已被使用", {568, 247, 144, 21}, 0.99}};
            }
        }
        return {};
    }};

    petit::TaskContext ctx{};
    ctx.frames = &frames; ctx.touch = &guard; ctx.ocr = &ocr; ctx.clock = &clock;
    ctx.mapper = &mapper; ctx.text_input = &input;

    petit::RedeemCodesConfig cfg{};
    cfg.use_builtin = false;
    cfg.custom_codes = "XBGD1204, XBGD1204CC";
    const auto r = petit::run_redeem_codes(ctx, cfg);
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.total_attempted, 2);
    EXPECT_EQ(r.already_or_invalid, 2);
    EXPECT_EQ(unity_confirm_clicks, 2);
    EXPECT_EQ(clear_clicks, 1);
    EXPECT_TRUE(screen == Screen::World);
}

// 5c. ClaimVision 多尺度模板匹配：手机端 1.15x 放大图标可在 1.0x 未达标时命中。
PETIT_TEST(ClaimVisionMultiScaleMatches115xMobileIcons) {
    petit::Image tpl(36, 36, 3);
    tpl.fill_bgr(45, 50, 58);
    tpl.fill_rect_bgr({6, 6, 24, 5}, 240, 240, 240);
    tpl.fill_rect_bgr({15, 6, 6, 24}, 240, 240, 240);
    tpl.fill_rect_bgr({22, 22, 8, 8}, 240, 240, 240);

    const petit::Image scaled = petit::resize(tpl.view(), 41, 41, petit::InterpMode::Bilinear); // ~1.14x
    petit::Image frame(1280, 720, 3);
    frame.fill_bgr(45, 50, 58);
    for (int y = 0; y < scaled.height(); ++y) {
        std::memcpy(frame.ptr(48, 416 + y), scaled.row(y), static_cast<std::size_t>(scaled.width()) * 3);
    }

    petit::ClaimVision cv;
    cv.set_settings_account(tpl);
    const auto hit = cv.find_settings_account(frame.view(), {20, 95, 100, 420}, 1.0, 0.85);
    EXPECT_TRUE(hit.has_value());
    EXPECT_TRUE(std::abs(hit->x - 68) <= 2 && std::abs(hit->y - 436) <= 2);
}

// 6. PetitCoastalFishing / PetitCoastalPickup / PetitExplorationAssist / PetitInspectUI。
PETIT_TEST(CoastalPickupAvoidsPierNpcBlocksSnowballAndEvadesWater) {
    FakeClock clock;
    MockTouch touch_be;
    petit::TouchGuard guard(touch_be, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);
    int frame_no = 0;

    ScriptFrameSource frames{[&](int) {
        petit::Image img(1280, 720, 3);
        img.fill_bgr(120, 175, 200);
        if (frame_no == 0) {
            // 脚下和前方全是深海 -> 触发防涉水急转。
            img.fill_bgr(210, 120, 18);
        } else {
            // 左侧深海，右侧安全沙滩。
            img.fill_rect_bgr({0, 100, 420, 560}, 210, 120, 18);
        }
        ++frame_no;
        return img;
    }};
    int ocr_round = 0;
    ScriptOcr ocr{[&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        if (roi != mapper.roi("item_tag")) return {};
        ++ocr_round;
        if (ocr_round == 1) return {{"艾莎莎尼", {640, 380, 80, 28}, 0.99}};
        if (ocr_round == 2) return {{"雪球", {640, 380, 60, 28}, 0.99}};
        return {{"碎贝壳", {640, 400, 70, 28}, 0.99}};
    }};

    petit::TaskContext ctx{};
    ctx.frames = &frames; ctx.touch = &guard; ctx.ocr = &ocr; ctx.clock = &clock; ctx.mapper = &mapper;

    petit::CoastalPickupConfig cfg{};
    cfg.patrol_minutes = 0.25; // 15s，足够覆盖涉水急转 + 码头 NPC 避让 + 雪球冷却 + 拾取
    cfg.max_cycles = 1;
    cfg.filter_mode = "shell_coral";
    cfg.block_snowball = true;
    const auto r = petit::run_coastal_pickup(ctx, cfg);
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.cycles_completed, 1);
    EXPECT_TRUE(r.water_evades >= 1);
    EXPECT_TRUE(r.pier_npc_avoided >= 1);
    EXPECT_TRUE(r.snowballs_blocked >= 1);
    EXPECT_TRUE(r.items_picked >= 1);
}

PETIT_TEST(CoastalFishingDetectsFishAndPatrolsCleanly) {
    FakeClock clock;
    MockTouch touch_be;
    petit::TouchGuard guard(touch_be, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);
    petit::BiteDetector bite; // 无模板，走等咬超时分支验证完整状态机不卡死

    ScriptFrameSource frames{[](int idx) {
        petit::Image img(320, 180, 3);
        img.fill_bgr(120, 175, 200);
        img.fill_rect_bgr({0, 25, 170, 140}, 195, 125, 18);
        if (idx == 0) {
            img.fill_rect_bgr({70, 75, 10, 6}, 130, 50, 10); // 暗鱼影
        }
        return img;
    }};

    petit::TaskContext ctx{};
    ctx.frames = &frames; ctx.touch = &guard; ctx.clock = &clock; ctx.mapper = &mapper; ctx.bite = &bite;

    petit::PatrolFishingConfig cfg{};
    cfg.patrol_minutes = 0.06;
    cfg.bite_timeout_s = 1.0;
    cfg.use_onnx = false;
    const auto r = petit::run_coastal_fishing(ctx, cfg);
    EXPECT_TRUE(r.ok);
    EXPECT_TRUE(r.fish_sighted >= 1);
    EXPECT_TRUE(r.casts_attempted >= 1);
    EXPECT_EQ(guard.active_count(), 0);
}

PETIT_TEST(ExplorationAssistPriorityAndInspectUiExport) {
    FakeClock clock;
    MockTouch touch_be;
    petit::TouchGuard guard(touch_be, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);
    petit::DialogueDetector dlg;

    // 帧 0：同时存在奶油对话气泡 + 黄色跳跃提示 + 拾取「拾取」 -> 对话必须阻塞拾取与跳跃！
    // 帧 1..8：无对话（过 0.55s 保护期后） -> 拒绝「拾取雪球」，触发「采集贝壳」与跳跃。
    int idx = 0;
    ScriptFrameSource frames{[&](int) {
        petit::Image img = blank_frame(30, 30, 30);
        img.fill_rect_bgr({952, 371, 80, 80}, 20, 215, 240); // 黄色跳跃提示 (jump_prompt 924,343,136,136)
        if (idx == 0) {
            // 填充奶油对话气泡体及深色墨水文字像素（满足 kMinInkRatio >= 0.003）。
            img.fill_rect_bgr({360, 535, 560, 145}, 215, 242, 248);
            img.fill_rect_bgr({410, 575, 180, 18}, 42, 48, 56);
        }
        ++idx;
        return img;
    }};
    ScriptOcr ocr{[&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        if (roi_overlaps(roi, mapper.roi("pickup_prompt"))) {
            if (idx <= 8) return {{"拾取雪球", {920, 360, 90, 28}, 0.99}};
            return {{"采集贝壳", {920, 360, 90, 28}, 0.99}};
        }
        return {};
    }};

    petit::TaskContext ctx{};
    ctx.frames = &frames; ctx.touch = &guard; ctx.ocr = &ocr;
    ctx.clock = &clock; ctx.mapper = &mapper; ctx.dialogue = &dlg;

    petit::ExplorationAssistConfig ecfg{};
    ecfg.enable_rhythm = false;
    ecfg.enable_cooking = false;
    ecfg.max_ticks = 12;
    const auto er = petit::run_exploration_assist(ctx, ecfg);
    EXPECT_TRUE(er.ok);
    EXPECT_TRUE(er.pickups_rejected >= 1);
    EXPECT_TRUE(er.pickups >= 1);
    EXPECT_TRUE(er.jumps >= 1);

    // PetitInspectUI：验证写出 BMP + JSON 报告。
    TempDir tmp("inspect");
    ctx.debug_root = tmp.p;
    const auto ir = petit::run_inspect_ui(ctx, petit::InspectUiConfig{"smoke_v2"});
    EXPECT_TRUE(ir.ok);
    EXPECT_TRUE(fs::exists(ir.image_path));
    EXPECT_TRUE(fs::exists(ir.report_path));
    {
        std::ifstream bifs(ir.image_path, std::ios::binary);
        char sig[2] = {};
        bifs.read(sig, 2);
        EXPECT_EQ(sig[0], 'B');
        EXPECT_EQ(sig[1], 'M');
    }
    {
        std::ifstream jifs(ir.report_path, std::ios::binary);
        std::ostringstream oss;
        oss << jifs.rdbuf();
        const auto parsed = petit::parse_json(oss.str());
        EXPECT_TRUE(parsed.ok());
        EXPECT_EQ(parsed.value.find("tag")->as_string(), std::string("smoke_v2"));
    }
}

PETIT_TEST(NpcChatAndAutoNavigateStateMachines) {
    FakeClock clock;
    int chat_step = 0; // 0=主菜单(找你聊天), 1=回复选项(触发输入弹窗), 2=输入弹窗(点取消), 3=回到主菜单(完成1轮)
    class ChatTouch final : public petit::ITouchBackend {
    public:
        explicit ChatTouch(int& s) : s_(s) {}
        int& s_;
        bool touch_down(int, int, int, int) override { return true; }
        bool touch_move(int, int, int, int) override { return true; }
        bool touch_up(int) override { return true; }
        bool click(int, int, int, int) override {
            ++s_;
            return true;
        }
        bool swipe(int, int, int, int, int, int, int) override { return true; }
    };
    ChatTouch ctouch(chat_step);
    petit::TouchGuard guard(ctouch, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);

    ScriptFrameSource cframes{[&](int) {
        petit::Image img = blank_frame(30, 30, 30);
        if (chat_step == 2) {
            // 暖米白自由文本输入弹窗。
            img.fill_rect_bgr({410, 220, 460, 210}, 190, 225, 240);
        } else {
            img.fill_rect_bgr({360, 535, 560, 145}, 215, 242, 248);
            img.fill_rect_bgr({410, 575, 180, 18}, 42, 48, 56);
        }
        return img;
    }};
    ScriptOcr cocr{[&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        if (chat_step == 2 && roi.y >= 445 && roi.h <= 90) {
            return {{"取消", {460, 480, 80, 32}, 0.99}};
        }
        if (roi == mapper.roi("dialogue_choice")) {
            if (chat_step == 0 || chat_step >= 3) {
                return {{"送礼", {900, 180, 80, 30}, 0.99},
                        {"找你聊天", {900, 240, 120, 30}, 0.99},
                        {"再见", {900, 300, 80, 30}, 0.99}};
            }
            if (chat_step == 1) {
                return {{"今天天气真好", {900, 220, 160, 30}, 0.99}};
            }
        }
        return {};
    }};
    petit::TaskContext ctx{};
    ctx.frames = &cframes; ctx.touch = &guard; ctx.ocr = &cocr; ctx.clock = &clock; ctx.mapper = &mapper;
    petit::NpcChatConfig ncfg{};
    ncfg.rounds = 1;
    ncfg.nav_mode = "nearby_only";
    const auto cres = petit::run_npc_chat(ctx, ncfg);
    EXPECT_TRUE(cres.ok);
    EXPECT_EQ(cres.rounds_completed, 1);
    EXPECT_EQ(cres.text_modals_cancelled, 1);

    // AutoNavigate：识别目标交互名牌即到达。
    MockTouch nav_touch;
    petit::TouchGuard nav_guard(nav_touch, petit::capability_for_backend(petit::BackendMode::Shizuku));
    int nav_frames = 0;
    ScriptFrameSource nframes{[&](int) { ++nav_frames; return blank_frame(50, 80, 50); }};
    ScriptOcr nocr{[&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        if (nav_frames >= 2 && roi == mapper.roi("pickup_prompt")) {
            return {{"云果", {920, 350, 70, 28}, 0.99}};
        }
        return {};
    }};
    ctx.frames = &nframes; ctx.touch = &nav_guard; ctx.ocr = &nocr;
    petit::AutoNavigateConfig acfg{};
    acfg.target_name = "云果";
    acfg.timeout_s = 15.0;
    const auto ares = petit::run_auto_navigate(ctx, acfg);
    EXPECT_TRUE(ares.ok);
    EXPECT_TRUE(ares.arrived);
}

PETIT_TEST(AutoPickupDarkPillOcrWithTemplateAndRejectCache) {
    FakeClock clock;
    MockTouch touch_be;
    petit::TouchGuard guard(touch_be, petit::capability_for_backend(petit::BackendMode::Shizuku));
    petit::CoordMapper mapper(1280, 720);
    petit::VisionBundle vb;
    // 构造一个不会命中合成胶囊的「拾取」占位模板，确保 has_template()==true 时仍放行炭棕胶囊局部 OCR。
    petit::Image fake_tpl(84, 36, 3);
    fake_tpl.fill_bgr(43, 47, 54);
    for (int y = 4; y < 32; y += 3) {
        fake_tpl.fill_rect_bgr({6, y, 40, 1}, 240, 245, 250);
    }
    vb.pickup.set_pickup_template(fake_tpl);
    EXPECT_TRUE(vb.pickup.has_template());

    int tick = 0;
    ScriptFrameSource frames{[&](int) {
        ++tick;
        petit::Image img = blank_frame(140, 175, 195);
        img.fill_rect_bgr({682, 391, 234, 59}, 43, 47, 54);
        if (tick <= 3) {
            img.fill_rect_bgr({720, 412, 32, 14}, 220, 228, 232); // 「坐下」签名
        } else {
            img.fill_rect_bgr({790, 410, 72, 18}, 220, 228, 232); // 切换为「采摘」签名
        }
        return img;
    }};

    int ocr_calls = 0;
    ScriptOcr ocr{[&](const petit::Rect& roi) -> std::vector<petit::OcrHit> {
        ++ocr_calls;
        EXPECT_TRUE(roi.w >= 140 && roi.h >= 30);
        if (tick <= 3) return {{"坐下", roi, 0.99}};
        return {{"采摘", roi, 0.99}};
    }};

    std::vector<std::string> logs;
    petit::TaskContext ctx{};
    ctx.frames = &frames;
    ctx.touch = &guard;
    ctx.ocr = &ocr;
    ctx.clock = &clock;
    ctx.mapper = &mapper;
    ctx.vision = &vb;
    ctx.log = [&](std::string_view m) { logs.emplace_back(m); };

    petit::AutoPickupConfig pcfg{};
    pcfg.max_ticks = 4;
    const auto res = petit::run_auto_pickup(ctx, pcfg);
    EXPECT_TRUE(res.ok);
    EXPECT_EQ(res.pickups_rejected, 1); // 坐下被拒并缓存，帧 2/3 不重复 OCR
    EXPECT_EQ(res.pickups, 1);
    EXPECT_EQ(ocr_calls, 2);            // 仅帧 1(坐下) 与帧 4(采摘) 各 OCR 一次
    EXPECT_EQ(touch_be.clicks.size(), std::size_t{1});
    EXPECT_TRUE(std::abs(touch_be.clicks[0].x - 799) <= 2);
    EXPECT_TRUE(std::abs(touch_be.clicks[0].y - 420) <= 2);
    bool logged_pick = false;
    for (const auto& l : logs) {
        if (l.find("采摘") != std::string::npos) logged_pick = true;
    }
    EXPECT_TRUE(logged_pick);
}

PETIT_TEST(YellowCatchHoldTimingAndSingleFingerAimCancel) {
    // 1. 赶海钳/捕虫网必须使用 down(0, cast_button) 保持 0.42s 后 up(0)，而非瞬点 click。
    {
        FakeClock clock;
        struct TimedTouch final : public petit::ITouchBackend {
            explicit TimedTouch(FakeClock& c) : clk(c) {}
            FakeClock& clk;
            int clicks = 0;
            double down_t = -1.0;
            double up_t = -1.0;
            petit::Point down_pt{};
            bool touch_down(int contact, int x, int y, int) override {
                if (contact == 0) { down_t = clk.now_s(); down_pt = {x, y}; }
                return true;
            }
            bool touch_move(int, int, int, int) override { return true; }
            bool touch_up(int contact) override {
                if (contact == 0) up_t = clk.now_s();
                return true;
            }
            bool click(int, int, int, int) override { ++clicks; return true; }
            bool swipe(int, int, int, int, int, int, int) override { return true; }
        } tb(clock);

        petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
        petit::CoordMapper mapper(1280, 720);
        petit::ResourceResolver rr(PETIT_REPO_RESOURCE_DIR, "");
        petit::VisionBundle vb;
        if (auto p = rr.resolve_image("exploration/tongs_catch_icon.png"); p) {
            auto tpl = petit::load_png_file(*p);
            EXPECT_TRUE(tpl.ok());
            vb.yellow_catch.set_tongs_template(tpl.value);

            ScriptFrameSource frames{[&](int) {
                petit::Image img = blank_frame(60, 90, 60);
                for (int y = 0; y < tpl.value.height(); ++y) {
                    for (int x = 0; x < tpl.value.width(); ++x) {
                        const auto* sp = tpl.value.ptr(x, y);
                        if (tpl.value.channels() < 4 || sp[3] >= 128) {
                            img.set_bgr(540 + x, 260 + y, sp[0], sp[1], sp[2]);
                        }
                    }
                }
                return img;
            }};
            petit::TaskContext ctx{};
            ctx.frames = &frames; ctx.touch = &guard; ctx.clock = &clock; ctx.mapper = &mapper; ctx.vision = &vb;
            petit::YellowCatchTaskConfig ycfg{};
            ycfg.max_catches = 1;
            ycfg.max_ticks = 5;
            const auto r = petit::run_auto_tongs(ctx, ycfg);
            EXPECT_TRUE(r.ok);
            EXPECT_EQ(r.tongs_caught, 1);
            EXPECT_EQ(tb.clicks, 0);
            EXPECT_EQ(tb.down_pt, (petit::Point{1136, 546}));
            EXPECT_TRUE((tb.up_t - tb.down_t) >= 0.419);
            EXPECT_EQ(guard.active_count(), 0);
        }
    }

    // 2. 单指浮标瞄准与下滑取消：在 Accessibility 单指模式下仅用 contact 0，取消滑至 (1136,661) 等 0.20s 松手。
    {
        FakeClock clock;
        struct AimTouch final : public petit::ITouchBackend {
            struct Ev { std::string op; int c; int x; int y; double t; };
            explicit AimTouch(FakeClock& cl) : clk(cl) {}
            FakeClock& clk;
            std::vector<Ev> evs;
            bool touch_down(int c, int x, int y, int) override { evs.push_back({"down", c, x, y, clk.now_s()}); return true; }
            bool touch_move(int c, int x, int y, int) override { evs.push_back({"move", c, x, y, clk.now_s()}); return true; }
            bool touch_up(int c) override { evs.push_back({"up", c, 0, 0, clk.now_s()}); return true; }
            bool click(int x, int y, int c, int) override { evs.push_back({"click", c, x, y, clk.now_s()}); return true; }
            bool swipe(int x1, int y1, int, int, int, int c, int) override { evs.push_back({"swipe", c, x1, y1, clk.now_s()}); return true; }
        } tb(clock);

        petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Accessibility));
        petit::CoordMapper mapper(1280, 720);
        petit::VisionBundle vb;
        petit::Image miss_tpl(24, 30, 3);
        miss_tpl.fill_bgr(120, 80, 20);
        miss_tpl.fill_rect_bgr({8, 6, 8, 18}, 245, 245, 245);
        vb.bobber.set_templates({}, miss_tpl);

        // 持续在 (640,320) 呈现红圈陆地浮标，促使单指摇杆朝目标 (240,120) 推至半径上限后取消。
        ScriptFrameSource frames{[](int) {
            petit::Image img(1280, 720, 3);
            img.fill_bgr(110, 160, 120);
            for (int a = 0; a < 360; ++a) {
                const double rad = a * 3.14159265 / 180.0;
                for (int t = -2; t <= 2; ++t) {
                    img.set_bgr(static_cast<int>(std::lround(640 + (42 + t) * std::cos(rad))),
                                static_cast<int>(std::lround(320 + (30 + t) * std::sin(rad))),
                                20, 20, 235);
                }
            }
            return img;
        }};
        petit::TaskContext ctx{};
        ctx.frames = &frames; ctx.touch = &guard; ctx.clock = &clock; ctx.mapper = &mapper; ctx.vision = &vb;
        const auto ar = petit::detail::aim_and_cast_reticle(
            ctx, {240, 120}, 0.20, 0.80, /*strict_hit=*/true, /*cancel_down=*/true);
        EXPECT_TRUE(ar.cancelled);
        EXPECT_FALSE(ar.cast_released);
        EXPECT_EQ(guard.active_count(), 0);

        bool saw_cancel_pos = false;
        double cancel_move_t = -1.0;
        double up_t = -1.0;
        for (std::size_t i = 0; i < tb.evs.size(); ++i) {
            const auto& e = tb.evs[i];
            EXPECT_EQ(e.c, 0);
            if (e.op == "move" && e.x == 1136 && e.y == 661) {
                saw_cancel_pos = true;
                cancel_move_t = e.t;
            } else if (e.op == "move" && !saw_cancel_pos) {
                // 取消前的瞄准移动（排除取消中点）须留在 <= 85px 安全半径内。
                if (i + 2 < tb.evs.size() && !(tb.evs[i + 1].x == 1136 && tb.evs[i + 1].y == 661)) {
                    EXPECT_TRUE(std::hypot(e.x - 1136, e.y - 546) <= 86.0);
                }
            } else if (e.op == "up") {
                up_t = e.t;
            }
        }
        EXPECT_TRUE(saw_cancel_pos);
        EXPECT_TRUE((up_t - cancel_move_t) >= 0.199);
    }
}

PETIT_TEST(EnsureRodEquippedGuardAndGoldRingWaitBiteFallback) {
    struct UnequippedHud final : public petit::IHudProbe {
        bool rod_ready = false;
        bool is_idle_hud(const petit::ImageView& f, const petit::CoordMapper&) override {
            return !f.empty() && f.ptr(0, 0)[2] == 1;
        }
        bool is_rod_equipped(const petit::ImageView&, const petit::CoordMapper&) override {
            return rod_ready;
        }
    };

    // 1. 工具栏未展开（帧差=0 且无 OCR）绝不能点击 wheel_rod (1038,63) 误触「星湾」。
    {
        FakeClock clock;
        MockTouch tb;
        petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
        petit::CoordMapper mapper(1280, 720);
        petit::BiteDetector bite;
        UnequippedHud hud;
        bool stop_flag = false;
        int cap_cnt = 0;
        ScriptFrameSource frames{[&](int) {
            ++cap_cnt;
            if (cap_cnt >= 6) stop_flag = true;
            auto img = blank_frame(86, 63, 11);
            img.set_bgr(0, 0, 0, 0, 1);
            return img;
        }};
        petit::TaskContext ctx{};
        ctx.frames = &frames; ctx.touch = &guard; ctx.clock = &clock; ctx.mapper = &mapper;
        ctx.bite = &bite; ctx.hud_probe = &hud;
        ctx.is_stopping = [&]() { return stop_flag; };
        petit::FixedFishingConfig cfg{};
        cfg.max_casts = 1;
        cfg.auto_aim = false;
        cfg.auto_eat = false;
        cfg.bite_timeout_s = 1.0;
        (void)petit::run_fixed_fishing(ctx, cfg);

        int wheel_clicks = 0, starbay_misclicks = 0;
        for (const auto& pt : tb.clicks) {
            if (pt == petit::Point{1165, 360}) ++wheel_clicks;
            if (pt == petit::Point{1038, 63}) ++starbay_misclicks;
        }
        EXPECT_TRUE(wheel_clicks >= 2);
        EXPECT_EQ(starbay_misclicks, 0);
    }

    // 2. 工具栏展开（(960,40,150,220) 帧差 >= 18）允许点击 wheel_rod；WaitBite 外圈金环兜底触发收线。
    {
        FakeClock clock;
        MockTouch tb;
        petit::TouchGuard guard(tb, petit::capability_for_backend(petit::BackendMode::Shizuku));
        petit::CoordMapper mapper(1280, 720);
        petit::BiteDetector bite; // 故意不加载模板，仅验证金环兜底！
        UnequippedHud hud;
        int stage = 0; // 0=pre, 1=expanded, 2=casting_done, 3=gold_ring_bite, 4..=caught_idle
        ScriptFrameSource frames{[&](int) {
            auto img = blank_frame(86, 63, 11);
            if (stage == 0) {
                img.set_bgr(0, 0, 0, 0, 1);
                if (!tb.clicks.empty()) {
                    stage = 1;
                    img.fill_rect_bgr({960, 40, 150, 220}, 235, 235, 235); // 帧差 > 150
                }
                return img;
            }
            if (stage == 1) {
                hud.rod_ready = true;
                stage = 2;
                img.set_bgr(0, 0, 0, 0, 0); // 确认抛竿已离开空闲态
                return img;
            }
            if (stage == 2) {
                stage = 3;
                img.set_bgr(0, 0, 0, 0, 0);
                for (int y = 440; y <= 612; ++y) {
                    for (int x = 1046; x <= 1218; ++x) {
                        const double d = std::hypot(x - 1132, y - 526);
                        if (d >= 69.0 && d <= 80.0) img.set_bgr(x, y, 75, 225, 252);
                    }
                }
                return img;
            }
            img.set_bgr(0, 0, 0, 0, 1); // 收线后恢复空闲 HUD -> 上鱼
            return img;
        }};
        petit::TaskContext ctx{};
        ctx.frames = &frames; ctx.touch = &guard; ctx.clock = &clock; ctx.mapper = &mapper;
        ctx.bite = &bite; ctx.hud_probe = &hud;
        petit::FixedFishingConfig cfg{};
        cfg.max_casts = 1;
        cfg.auto_aim = false;
        cfg.auto_eat = false;
        cfg.ocr_catch_name = false;
        cfg.idle_confirm_min_s = 0.0;
        const auto res = petit::run_fixed_fishing(ctx, cfg);
        bool clicked_rod = false;
        for (const auto& pt : tb.clicks) {
            if (pt == petit::Point{1038, 63}) clicked_rod = true;
        }
        EXPECT_TRUE(clicked_rod);
        EXPECT_EQ(res.total_catches, 1);
    }
}
