#include "test_framework.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "petit/coord_mapper.hpp"
#include "petit/image.hpp"
#include "petit/json_lite.hpp"
#include "petit/png_loader.hpp"
#include "petit/resource_resolver.hpp"
#include "petit/thermal_policy.hpp"
#include "petit/touch_guard.hpp"

namespace fs = std::filesystem;

namespace {

struct TempDir {
    fs::path path;
    explicit TempDir(const std::string& tag) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() / ("petit_agent_test_" + tag + "_" + std::to_string(stamp));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void write_text_file(const fs::path& p, const std::string& content) {
    fs::create_directories(p.parent_path());
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
}

class RecordingTouchBackend final : public petit::ITouchBackend {
public:
    struct Event {
        std::string op;
        int contact = 0;
        int x = 0;
        int y = 0;
    };

    std::vector<Event> events;

    bool touch_down(int contact, int x, int y, int /*pressure*/) override {
        events.push_back({"down", contact, x, y});
        return true;
    }
    bool touch_move(int contact, int x, int y, int /*pressure*/) override {
        events.push_back({"move", contact, x, y});
        return true;
    }
    bool touch_up(int contact) override {
        events.push_back({"up", contact, 0, 0});
        return true;
    }
    bool click(int x, int y, int contact, int /*pressure*/) override {
        events.push_back({"click", contact, x, y});
        return true;
    }
    bool swipe(int x1, int y1, int /*x2*/, int /*y2*/, int /*duration_ms*/, int contact, int /*pressure*/) override {
        events.push_back({"swipe", contact, x1, y1});
        return true;
    }
};

} // namespace

PETIT_TEST(JsonLiteParseAndDump) {
    const std::string raw =
        R"({"name":"星布喵","esc":"a\nb\t\"\\","uni":"\u661f\uD83D\uDC31","num":-12.5e1,"int":42,"ok":true,"arr":[1,false,null]})";
    auto res = petit::parse_json(raw);
    EXPECT_TRUE(res.ok());
    const auto& obj = res.value;
    EXPECT_TRUE(obj.is_object());
    EXPECT_EQ(obj.find("name")->as_string(), std::string("星布喵"));
    EXPECT_EQ(obj.find("esc")->as_string(), std::string("a\nb\t\"\\"));
    EXPECT_EQ(obj.find("uni")->as_string(), std::string("星\xF0\x9F\x90\xB1"));
    EXPECT_NEAR(obj.find("num")->as_double(), -125.0, 1e-9);
    EXPECT_EQ(obj.find("int")->as_int(), 42);
    EXPECT_TRUE(obj.find("ok")->as_bool());
    EXPECT_EQ(obj.find("arr")->as_array().size(), std::size_t{3});

    auto rt = petit::parse_json(obj.dump());
    EXPECT_TRUE(rt.ok());
    EXPECT_EQ(rt.value.find("name")->as_string(), std::string("星布喵"));
    EXPECT_EQ(rt.value.find("int")->as_int(), 42);
}

PETIT_TEST(JsonLiteRejectsMalformed) {
    EXPECT_FALSE(petit::parse_json("").ok());
    EXPECT_FALSE(petit::parse_json("{bad:1}").ok());
    EXPECT_FALSE(petit::parse_json("{\"a\":01}").ok());
    EXPECT_FALSE(petit::parse_json("{\"a\":\"unterminated}").ok());
    EXPECT_FALSE(petit::parse_json("[1,2,]").ok());
    EXPECT_FALSE(petit::parse_json("true trailing").ok());
    EXPECT_FALSE(petit::parse_json("\"\\uD800\"").ok());

    std::string deep(100, '[');
    deep.append(100, ']');
    EXPECT_FALSE(petit::parse_json(deep).ok());
}

PETIT_TEST(PngLoaderRejectsCorruptAndReadsRealTemplates) {
    const std::uint8_t bad_bytes[] = {1, 2, 3, 4, 5, 6, 7, 8};
    EXPECT_FALSE(petit::decode_png_bytes(bad_bytes, sizeof(bad_bytes)).ok());
    EXPECT_FALSE(petit::load_png_file("nonexistent_petit_template.png").ok());

    const fs::path repo_res(PETIT_REPO_RESOURCE_DIR);
    const fs::path bite_path = repo_res / "image/fishing/bite_icon.png";
    EXPECT_TRUE(fs::exists(bite_path));
    {
        auto r = petit::load_png_file(bite_path);
        EXPECT_TRUE(r.ok());
        EXPECT_EQ(r.value.width(), 26);
        EXPECT_EQ(r.value.height(), 34);
        EXPECT_TRUE(r.value.channels() >= 3);
    }

    const fs::path quote_path = repo_res / "image/dialogue/bubble_quote.png";
    EXPECT_TRUE(fs::exists(quote_path));
    {
        auto r = petit::load_png_file(quote_path);
        EXPECT_TRUE(r.ok());
        EXPECT_EQ(r.value.width(), 31);
        EXPECT_EQ(r.value.height(), 21);
        EXPECT_EQ(r.value.channels(), 4);
    }

    const fs::path zero_path = repo_res / "image/exploration/food_zero_mask.png";
    EXPECT_TRUE(fs::exists(zero_path));
    {
        auto r = petit::load_png_file(zero_path);
        EXPECT_TRUE(r.ok());
        EXPECT_EQ(r.value.width(), 15);
        EXPECT_EQ(r.value.height(), 20);
    }

    const fs::path empty_path = repo_res / "image/exploration/food_empty.png";
    EXPECT_TRUE(fs::exists(empty_path));
    {
        auto r = petit::load_png_file(empty_path);
        EXPECT_TRUE(r.ok());
        EXPECT_EQ(r.value.width(), 33);
        EXPECT_EQ(r.value.height(), 30);
    }
}

PETIT_TEST(CoordMapperExact16x9AndWideNotchAndOverrides) {
    // 16:9 1280x720 与 MaaPetit #3 像素级一致。
    petit::CoordMapper m720(1280, 720);
    EXPECT_NEAR(m720.scale(), 1.0, 1e-9);
    EXPECT_EQ(m720.roi("bite_search"), (petit::Rect{80, 40, 1120, 620}));
    EXPECT_EQ(m720.roi("red_line"), (petit::Rect{80, 100, 1120, 480}));
    EXPECT_EQ(m720.roi("fish_detect"), (petit::Rect{32, 92, 1216, 493}));
    EXPECT_EQ(m720.roi("rod_action"), (petit::Rect{1108, 304, 114, 112}));
    EXPECT_EQ(m720.roi("hunger_zero"), (petit::Rect{1078, 234, 46, 46}));
    EXPECT_EQ(m720.roi("food_slot"), (petit::Rect{1118, 210, 94, 94}));
    EXPECT_EQ(m720.roi("low_stamina_strip"), (petit::Rect{585, 168, 110, 34}));
    EXPECT_EQ(m720.roi("low_stamina_toast"), (petit::Rect{380, 148, 520, 74}));
    EXPECT_EQ(m720.roi("center_toast"), (petit::Rect{260, 110, 760, 250}));
    EXPECT_EQ(m720.roi("bubble_interior"), (petit::Rect{360, 535, 560, 145}));
    EXPECT_EQ(m720.roi("bubble_quote"), (petit::Rect{926, 480, 68, 50}));
    EXPECT_EQ(m720.roi("dialogue_choice"), (petit::Rect{650, 80, 560, 500}));
    EXPECT_EQ(m720.roi("dialogue_dots"), (petit::Rect{605, 662, 70, 33}));
    EXPECT_EQ(m720.roi("dialogue_arrow"), (petit::Rect{615, 682, 50, 36}));
    EXPECT_EQ(m720.roi("dialogue_text"), (petit::Rect{325, 520, 625, 145}));
    EXPECT_EQ(m720.roi("catch_toast"), (petit::Rect{55, 380, 220, 68}));
    EXPECT_EQ(m720.roi("overeat_choice"), (petit::Rect{650, 260, 560, 280}));
    EXPECT_EQ(m720.point("wheel_rod"), (petit::Point{1038, 63}));

    // 20:9 (2400x1080, scale=1.5)：右下锚点贴右边，底部居中保持水平居中。
    petit::CoordMapper m20_9(2400, 1080);
    EXPECT_NEAR(m20_9.scale(), 1.5, 1e-9);
    const auto rod_20 = m20_9.roi("rod_action");
    EXPECT_EQ(rod_20, (petit::Rect{2400 - 258, 1080 - 624, 171, 168}));
    const auto cont_20 = m20_9.point("dialogue_continue");
    EXPECT_EQ(cont_20, (petit::Point{1200, 930}));

    // 21:9 (2520x1080) + 挖孔安全区 (120, 0, 80, 0)。
    auto ins = petit::CoordMapper::parse_safe_insets("120, 0, 80, 0");
    EXPECT_TRUE(ins.ok());
    petit::CoordMapper m21_9(2520, 1080, ins.value);
    EXPECT_EQ(m21_9.safe_rect(), (petit::Rect{120, 0, 2320, 1080}));
    EXPECT_NEAR(m21_9.scale(), 1.5, 1e-9);
    // center_left catch_toast 从 safe.x=120 起算：120 + 55*1.5 = 202.5 -> 203
    const auto toast_21 = m21_9.roi("catch_toast");
    EXPECT_EQ(toast_21.x, 203);
    EXPECT_EQ(m21_9.roi("rod_action").x, 2440 - 258);
    EXPECT_FALSE(petit::CoordMapper::parse_safe_insets("10,20,30").ok());
    EXPECT_FALSE(petit::CoordMapper::parse_safe_insets("10,-1,0,0").ok());

    // Profile 增量覆写：default.json < <w>x<h>.json。
    TempDir tmp("coord");
    write_text_file(tmp.path / "overrides/profiles/default.json",
                    R"({"points":{"cast_button":{"anchor":"bottom_right","dx":-100,"dy":-50},"eat_button":{"anchor":"bottom_right","dx":-200,"dy":-100}}})");
    write_text_file(tmp.path / "overrides/profiles/2400x1080.json",
                    R"({"points":{"cast_button":{"anchor":"bottom_right","dx":-80,"dy":-40}}})");
    petit::ResourceResolver resolver(tmp.path / "resource", tmp.path / "overrides");
    auto loaded = m20_9.load_profiles(resolver);
    EXPECT_TRUE(loaded.ok());
    EXPECT_EQ(loaded.value.size(), std::size_t{2});
    EXPECT_EQ(m20_9.point("cast_button"), (petit::Point{2400 - 120, 1080 - 60}));
    EXPECT_EQ(m20_9.point("eat_button"), (petit::Point{2400 - 300, 1080 - 150}));
    // 未覆写的 ROI 保持不变。
    EXPECT_EQ(m20_9.roi("rod_action"), rod_20);

    // 校验仓库内 default_anchors.json 可正常解析。
    const fs::path preset = fs::path(PETIT_REPO_RESOURCE_DIR) / "presets/default_anchors.json";
    EXPECT_TRUE(fs::exists(preset));
    {
        petit::CoordMapper mp(1280, 720);
        EXPECT_TRUE(mp.apply_profile_file(preset).ok());
        EXPECT_EQ(mp.roi("rod_action"), (petit::Rect{1108, 304, 114, 112}));
        EXPECT_EQ(mp.roi("bubble_quote"), (petit::Rect{926, 480, 68, 50}));
        EXPECT_EQ(mp.roi("dialogue_text"), (petit::Rect{325, 520, 625, 145}));
    }
}

PETIT_TEST(ResourceResolverLayerPriorityAndTraversalGuard) {
    TempDir tmp("res");
    const fs::path res_img = (tmp.path / "resource/image/fishing/bite_icon.png").lexically_normal();
    const fs::path ov_img = (tmp.path / "overrides/images/fishing/bite_icon.png").lexically_normal();
    const fs::path res_model = (tmp.path / "resource/model/fishing/fish_n_640.onnx").lexically_normal();
    const fs::path ov_model = (tmp.path / "overrides/model/fishing/fish_n_640.onnx").lexically_normal();
    const fs::path res_preset = (tmp.path / "resource/presets/default.json").lexically_normal();
    const fs::path ov_prof = (tmp.path / "overrides/profiles/default.json").lexically_normal();
    write_text_file(res_img, "base");
    write_text_file(res_model, "base_m");
    write_text_file(res_preset, "{}");

    petit::ResourceResolver rr(tmp.path / "resource", tmp.path / "overrides");
    EXPECT_EQ(rr.resolve_image("fishing/bite_icon.png").value(), res_img);
    EXPECT_EQ(rr.resolve_model("fishing/fish_n_640.onnx").value(), res_model);
    EXPECT_EQ(rr.resolve_profile("default.json").value(), res_preset);

    write_text_file(ov_img, "override");
    write_text_file(ov_model, "override_m");
    write_text_file(ov_prof, "{}");
    EXPECT_EQ(rr.resolve_image("fishing/bite_icon.png").value(), ov_img);
    EXPECT_EQ(rr.resolve_model("fishing/fish_n_640.onnx").value(), ov_model);
    EXPECT_EQ(rr.resolve_profile("default.json").value(), ov_prof);

    // 路径穿越必须被拒绝。
    EXPECT_FALSE(rr.resolve_image("../secret.txt").has_value());
    EXPECT_FALSE(rr.resolve_image("fishing/../../secret.txt").has_value());
    EXPECT_FALSE(rr.resolve_image("").has_value());
}

PETIT_TEST(TouchGuardRaiiExceptionAndAccessibilityDowngrade) {
    RecordingTouchBackend backend;
    const auto shizuku_cap = petit::capability_for_backend(petit::BackendMode::Shizuku);
    EXPECT_EQ(shizuku_cap.max_contacts, 5);
    EXPECT_NEAR(shizuku_cap.red_tap_pulse_s, 0.045, 1e-6);
    EXPECT_NEAR(shizuku_cap.red_release_s, 0.115, 1e-6);

    bool caught = false;
    try {
        petit::TouchGuard guard(backend, shizuku_cap);
        EXPECT_TRUE(guard.down(0, 100, 200));
        EXPECT_TRUE(guard.down(2, 300, 400));
        EXPECT_FALSE(guard.down(5, 1, 1)); // 超出 0..4
        EXPECT_EQ(guard.active_count(), 2);
        throw std::runtime_error("simulated crash");
    } catch (const std::runtime_error&) {
        caught = true;
    }
    EXPECT_TRUE(caught);
    // 析构时必须释放 contact 0 与 2。
    int up0 = 0, up2 = 0;
    for (const auto& ev : backend.events) {
        if (ev.op == "up" && ev.contact == 0) ++up0;
        if (ev.op == "up" && ev.contact == 2) ++up2;
    }
    EXPECT_EQ(up0, 1);
    EXPECT_EQ(up2, 1);

    // 急停释放并阻止后续 down。
    backend.events.clear();
    petit::TouchGuard guard2(backend, shizuku_cap);
    EXPECT_TRUE(guard2.down(1, 50, 60));
    guard2.emergency_stop();
    EXPECT_EQ(guard2.active_count(), 0);
    EXPECT_FALSE(guard2.down(0, 10, 10));
    EXPECT_FALSE(guard2.click(10, 10));

    // Accessibility 保守能力：单指 + 85ms / 195ms。
    const auto a11y_cap = petit::capability_for_backend(petit::BackendMode::Accessibility);
    EXPECT_EQ(a11y_cap.max_contacts, 1);
    EXPECT_FALSE(a11y_cap.high_freq_touch);
    EXPECT_NEAR(a11y_cap.red_tap_pulse_s, 0.085, 1e-6);
    EXPECT_NEAR(a11y_cap.red_release_s, 0.195, 1e-6);
    petit::TouchGuard guard_a11y(backend, a11y_cap);
    EXPECT_TRUE(guard_a11y.down(0, 10, 20));
    EXPECT_FALSE(guard_a11y.down(1, 30, 40));
}

PETIT_TEST(ThermalPolicyStatesAndCorruptGuard) {
    TempDir tmp("thermal");
    const fs::path tf = tmp.path / "thermal_state.json";
    petit::ThermalPolicy tp(tf, 0.5);

    // 文件不存在默认 Normal。
    EXPECT_FALSE(tp.should_pause());
    EXPECT_NEAR(tp.target_fps(petit::ActivityPhase::Idle), 2.5, 1e-6);
    EXPECT_NEAR(tp.target_fps(petit::ActivityPhase::Dialogue), 2.5, 1e-6);
    EXPECT_NEAR(tp.target_fps(petit::ActivityPhase::WaitBite), 18.0, 1e-6);
    EXPECT_NEAR(tp.target_fps(petit::ActivityPhase::Reel), 26.0, 1e-6);

    // Throttle (>=44C, fps_scale=0.5)。
    write_text_file(tf, R"({"level":"throttle","temp_c":44.5,"fps_scale":0.5,"updated_ms":1733480000000})");
    EXPECT_TRUE(tp.poll_now());
    EXPECT_TRUE(tp.is_throttled());
    EXPECT_FALSE(tp.should_pause());
    EXPECT_NEAR(tp.target_fps(petit::ActivityPhase::Idle), 1.25, 1e-6);
    EXPECT_NEAR(tp.target_fps(petit::ActivityPhase::WaitBite), 9.0, 1e-6);
    EXPECT_NEAR(tp.target_fps(petit::ActivityPhase::Reel), 13.0, 1e-6);

    // 半写入/损坏 JSON 保留上次有效 throttle 状态。
    write_text_file(tf, R"({"level":"pau)");
    std::string err;
    EXPECT_FALSE(tp.poll_now(&err));
    EXPECT_FALSE(err.empty());
    EXPECT_TRUE(tp.is_throttled());

    // Pause (>=47C)。
    write_text_file(tf, R"({"level":"pause","temp_c":47.2,"fps_scale":0.0,"updated_ms":1733480005000})");
    EXPECT_TRUE(tp.poll_now());
    EXPECT_TRUE(tp.should_pause());
    EXPECT_NEAR(tp.target_fps(petit::ActivityPhase::Reel), 0.0, 1e-6);
}

int main() {
    int passed = 0;
    int failed = 0;
    for (const auto& tc : petit::test::registry()) {
        try {
            tc.fn();
            std::cout << "[PASS] " << tc.name << "\n";
            ++passed;
        } catch (const std::exception& e) {
            std::cerr << "[FAIL] " << tc.name << ": " << e.what() << "\n";
            ++failed;
        } catch (...) {
            std::cerr << "[FAIL] " << tc.name << ": unknown exception\n";
            ++failed;
        }
    }
    std::cout << "\nSummary: " << passed << " passed, " << failed << " failed (total "
              << (passed + failed) << ")\n";
    return failed == 0 ? 0 : 1;
}
