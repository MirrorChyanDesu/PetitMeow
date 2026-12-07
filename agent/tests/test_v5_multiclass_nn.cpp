#include "test_framework.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "petit/coord_mapper.hpp"
#include "petit/fish_onnx.hpp"
#include "petit/image.hpp"
#include "petit/json_lite.hpp"
#include "petit/nav/island_cache.hpp"
#include "petit/nav/voxel_detector.hpp"
#include "petit/ort_fish_engine.hpp"
#include "petit/probe_runner.hpp"

namespace fs = std::filesystem;

namespace {

struct M5TempDir {
    fs::path path;
    explicit M5TempDir(const std::string& tag) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() / ("petit_m5_test_" + tag + "_" + std::to_string(stamp));
        fs::create_directories(path);
    }
    ~M5TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void write_bytes(const fs::path& p, const std::vector<std::uint8_t>& data) {
    fs::create_directories(p.parent_path());
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    if (!data.empty()) {
        ofs.write(reinterpret_cast<const char*>(data.data()),
                  static_cast<std::streamsize>(data.size()));
    }
}

void assert_json_strings_anonymous(const petit::JsonValue& val, const std::string& forbidden_tag) {
    if (val.is_string()) {
        const std::string& s = val.as_string();
        EXPECT_TRUE(s.find('/') == std::string::npos);
        EXPECT_TRUE(s.find('\\') == std::string::npos);
        EXPECT_TRUE(s.find(':') == std::string::npos);
        EXPECT_TRUE(s.find("..") == std::string::npos);
        if (!forbidden_tag.empty()) {
            EXPECT_TRUE(s.find(forbidden_tag) == std::string::npos);
        }
        return;
    }
    if (val.is_array()) {
        for (const auto& elem : val.as_array()) {
            assert_json_strings_anonymous(elem, forbidden_tag);
        }
        return;
    }
    if (val.is_object()) {
        for (const auto& kv : val.as_object()) {
            EXPECT_TRUE(kv.first.find('/') == std::string::npos);
            EXPECT_TRUE(kv.first.find('\\') == std::string::npos);
            EXPECT_TRUE(kv.first.find(':') == std::string::npos);
            assert_json_strings_anonymous(kv.second, forbidden_tag);
        }
    }
}

petit::Image make_synthetic_voxel_pano() {
    petit::Image pano(256, 256, 3);
    // 均匀草地底色（BGR）。
    pano.fill_bgr(70, 148, 82);
    // 绘制 1 棵高对比度暗绿树冠 + 底部暗树干，确保经典检测器稳定产出非空对象。
    pano.fill_rect_bgr({96, 88, 36, 32}, 32, 82, 26);
    pano.fill_rect_bgr({109, 120, 10, 14}, 24, 38, 56);
    // 添加 3 个亮橙红果点。
    pano.fill_rect_bgr({104, 96, 4, 4}, 20, 95, 235);
    pano.fill_rect_bgr({120, 98, 4, 4}, 20, 95, 235);
    pano.fill_rect_bgr({112, 108, 4, 4}, 20, 95, 235);
    return pano;
}

} // namespace

PETIT_TEST(M5MultiClassYoloDecodeEnd2EndAndUltralytics) {
    // 1. 校验规范 9 类与旧 3 类标签表。
    EXPECT_EQ(petit::kDefaultMultiClassLabels.size(), std::size_t{9});
    EXPECT_EQ(petit::kDefaultMultiClassLabels[0], "fish");
    EXPECT_EQ(petit::kDefaultMultiClassLabels[1], "bobber_idle");
    EXPECT_EQ(petit::kDefaultMultiClassLabels[2], "bobber_bite");
    EXPECT_EQ(petit::kDefaultMultiClassLabels[3], "coral");
    EXPECT_EQ(petit::kDefaultMultiClassLabels[4], "shell");
    EXPECT_EQ(petit::kDefaultMultiClassLabels[5], "bug");
    EXPECT_EQ(petit::kDefaultMultiClassLabels[6], "tree_plain");
    EXPECT_EQ(petit::kDefaultMultiClassLabels[7], "tree_fruit");
    EXPECT_EQ(petit::kDefaultMultiClassLabels[8], "building");

    EXPECT_EQ(petit::kLegacyFishLabels.size(), std::size_t{3});
    EXPECT_EQ(petit::kLegacyFishLabels[0], "fishA");
    EXPECT_EQ(petit::kLegacyFishLabels[1], "yupiao");
    EXPECT_EQ(petit::kLegacyFishLabels[2], "yupiao2");

    petit::LetterboxInfo info{};
    info.input_size = 640;
    info.resized_w = 640;
    info.resized_h = 360;
    info.pad_x = 0;
    info.pad_y = 140;
    info.scale = 0.5;
    info.src_w = 1280;
    info.src_h = 720;

    const float nan_v = std::numeric_limits<float>::quiet_NaN();
    const auto labels9 = petit::default_multiclass_label_list();

    // 2. End-to-end [1, N, 6]：验证同类 NMS 抑制、跨类重叠保留、padding 丢弃、NaN 丢弃、越界标签与 allowed_classes。
    petit::RawYoloTensor e2e{1, 7, 6, {
        100.0f, 240.0f, 160.0f, 280.0f, 0.90f, 0.0f, // fish -> (200,200,120,80)
        102.0f, 241.0f, 162.0f, 281.0f, 0.72f, 0.0f, // 与上框同类高 IoU -> 抑制
        101.0f, 240.0f, 161.0f, 280.0f, 0.85f, 3.0f, // coral 跨类重叠 -> 保留！
        300.0f, 200.0f, 340.0f, 250.0f, 0.78f, 7.0f, // tree_fruit -> (600,120,80,100)
        400.0f, 200.0f, 430.0f, 230.0f, 0.25f, 8.0f, // 低分 -> 丢弃
        10.0f,  10.0f,  40.0f,  40.0f,  0.95f, 4.0f, // 完全位于顶部 padding -> 丢弃
        nan_v,  200.0f, 250.0f, 240.0f, 0.99f, 5.0f, // NaN -> 丢弃
    }};
    const auto d_e2e = petit::decode_multiclass_yolo_output(e2e, info, 0.38, 0.45, labels9);
    EXPECT_EQ(d_e2e.size(), std::size_t{3});
    EXPECT_EQ(d_e2e[0].class_id, 0);
    EXPECT_EQ(d_e2e[0].label, std::string("fish"));
    EXPECT_EQ(d_e2e[0].box, (petit::Rect{200, 200, 120, 80}));
    EXPECT_NEAR(d_e2e[0].score, 0.90, 1e-5);
    EXPECT_EQ(d_e2e[1].class_id, 3);
    EXPECT_EQ(d_e2e[1].label, std::string("coral"));
    EXPECT_EQ(d_e2e[2].class_id, 7);
    EXPECT_EQ(d_e2e[2].label, std::string("tree_fruit"));
    EXPECT_EQ(d_e2e[2].box, (petit::Rect{600, 120, 80, 100}));

    // allowed_classes 仅保留 {0, 7}。
    const auto d_e2e_filt =
        petit::decode_multiclass_yolo_output(e2e, info, 0.38, 0.45, labels9, {0, 7});
    EXPECT_EQ(d_e2e_filt.size(), std::size_t{2});
    EXPECT_EQ(d_e2e_filt[0].class_id, 0);
    EXPECT_EQ(d_e2e_filt[1].class_id, 7);

    // 越界类别 ID 回退 "class_<id>"；超大/负溢出 raw_cls 安全丢弃不触发 lround 域溢出。
    petit::RawYoloTensor e2e_oob{1, 3, 6, {
        100.0f, 240.0f, 140.0f, 280.0f, 0.80f, 12.0f,
        100.0f, 240.0f, 140.0f, 280.0f, 0.95f, 1e20f,
        100.0f, 240.0f, 140.0f, 280.0f, 0.95f, -1e20f,
    }};
    const auto d_oob = petit::decode_multiclass_yolo_output(e2e_oob, info, 0.38, 0.45, labels9);
    EXPECT_EQ(d_oob.size(), std::size_t{1});
    EXPECT_EQ(d_oob[0].label, std::string("class_12"));

    // 3. 标准 Ultralytics [1, 4+C, N] = [1, 13, 5]（同时覆盖 N <= 4+C 时基于 labels 消歧）。
    constexpr int kC = 9;
    constexpr int kCols = 4 + kC;
    constexpr int kN = 5;
    petit::RawYoloTensor ultra{1, kCols, kN, std::vector<float>(static_cast<std::size_t>(kCols * kN), 0.01f)};
    auto set_cf = [&](int col, int anchor, float v) {
        ultra.data[static_cast<std::size_t>(col * kN + anchor)] = v;
    };
    // anchor 0: fish (cls 0), cx=130, cy=260, bw=60, bh=40 -> (100,240)-(160,280) -> src (200,200,120,80)
    set_cf(0, 0, 130.0f); set_cf(1, 0, 260.0f); set_cf(2, 0, 60.0f); set_cf(3, 0, 40.0f); set_cf(4 + 0, 0, 0.92f);
    // anchor 1: fish 同类高重叠 -> 应被 NMS 抑制
    set_cf(0, 1, 132.0f); set_cf(1, 1, 261.0f); set_cf(2, 1, 60.0f); set_cf(3, 1, 40.0f); set_cf(4 + 0, 1, 0.76f);
    // anchor 2: bobber_bite (cls 2) 与 anchor 0 跨类完全重叠 -> 应保留！
    set_cf(0, 2, 130.0f); set_cf(1, 2, 260.0f); set_cf(2, 2, 60.0f); set_cf(3, 2, 40.0f); set_cf(4 + 2, 2, 0.84f);
    // anchor 3: building (cls 8), cx=450, cy=300, bw=80, bh=60 -> (410,270)-(490,330) -> src (820,260,160,120)
    set_cf(0, 3, 450.0f); set_cf(1, 3, 300.0f); set_cf(2, 3, 80.0f); set_cf(3, 3, 60.0f); set_cf(4 + 8, 3, 0.65f);
    // anchor 4: 低分 shell (cls 4) -> 丢弃
    set_cf(0, 4, 220.0f); set_cf(1, 4, 300.0f); set_cf(2, 4, 20.0f); set_cf(3, 4, 20.0f); set_cf(4 + 4, 4, 0.30f);

    const auto d_ultra = petit::decode_multiclass_yolo_output(ultra, info, 0.38, 0.45, labels9);
    EXPECT_EQ(d_ultra.size(), std::size_t{3});
    EXPECT_EQ(d_ultra[0].label, std::string("fish"));
    EXPECT_EQ(d_ultra[0].box, (petit::Rect{200, 200, 120, 80}));
    EXPECT_EQ(d_ultra[1].label, std::string("bobber_bite"));
    EXPECT_EQ(d_ultra[1].class_id, 2);
    EXPECT_EQ(d_ultra[2].label, std::string("building"));
    EXPECT_EQ(d_ultra[2].box, (petit::Rect{820, 260, 160, 120}));

    // 3b. [1, 13, 6] 消歧：dim2 == 6 但 dim1 == 4 + labels.size() (13 != 6)，必须走 Ultralytics 而非 end2end。
    constexpr int kN6 = 6;
    petit::RawYoloTensor ultra_n6{
        1, kCols, kN6, std::vector<float>(static_cast<std::size_t>(kCols * kN6), 0.01f)};
    auto set_cf6 = [&](int col, int anchor, float v) {
        ultra_n6.data[static_cast<std::size_t>(col * kN6 + anchor)] = v;
    };
    set_cf6(0, 2, 130.0f); set_cf6(1, 2, 260.0f); set_cf6(2, 2, 60.0f); set_cf6(3, 2, 40.0f);
    set_cf6(4 + 3, 2, 0.89f); // coral -> src (200,200,120,80)
    set_cf6(0, 5, 340.0f); set_cf6(1, 5, 290.0f); set_cf6(2, 5, 40.0f); set_cf6(3, 5, 30.0f);
    set_cf6(4 + 7, 5, 0.77f); // tree_fruit -> src (640,270,80,60)
    const auto d_n6 = petit::decode_multiclass_yolo_output(ultra_n6, info, 0.38, 0.45, labels9);
    EXPECT_EQ(d_n6.size(), std::size_t{2});
    EXPECT_EQ(d_n6[0].class_id, 3);
    EXPECT_EQ(d_n6[0].label, std::string("coral"));
    EXPECT_EQ(d_n6[0].box, (petit::Rect{200, 200, 120, 80}));
    EXPECT_EQ(d_n6[1].class_id, 7);
    EXPECT_EQ(d_n6[1].label, std::string("tree_fruit"));

    // 4. 转置 Ultralytics [1, N, 4+C] = [1, 3, 13]。
    petit::RawYoloTensor ultra_t{1, 3, kCols, std::vector<float>(static_cast<std::size_t>(3 * kCols), 0.01f)};
    auto set_cl = [&](int anchor, int col, float v) {
        ultra_t.data[static_cast<std::size_t>(anchor * kCols + col)] = v;
    };
    set_cl(0, 0, 200.0f); set_cl(0, 1, 280.0f); set_cl(0, 2, 40.0f); set_cl(0, 3, 20.0f); set_cl(0, 4 + 5, 0.81f); // bug
    set_cl(1, 0, 201.0f); set_cl(1, 1, 280.0f); set_cl(1, 2, 40.0f); set_cl(1, 3, 20.0f); set_cl(1, 4 + 5, 0.60f); // 同类抑制
    set_cl(2, 0, 360.0f); set_cl(2, 1, 300.0f); set_cl(2, 2, 50.0f); set_cl(2, 3, 50.0f); set_cl(2, 4 + 6, 0.88f); // tree_plain

    const auto d_ut = petit::decode_multiclass_yolo_output(ultra_t, info, 0.38, 0.45, labels9);
    EXPECT_EQ(d_ut.size(), std::size_t{2});
    EXPECT_EQ(d_ut[0].class_id, 6);
    EXPECT_EQ(d_ut[0].label, std::string("tree_plain"));
    EXPECT_EQ(d_ut[1].class_id, 5);
    EXPECT_EQ(d_ut[1].label, std::string("bug"));

    // 5. 与既有单类 decode_yolo_fish_output 索引 0 完全一致。
    const auto legacy_fish = petit::decode_yolo_fish_output(e2e, info, 0.38, 0.45, 0);
    const auto multi_fish = petit::decode_multiclass_yolo_output(e2e, info, 0.38, 0.45, {}, {0});
    EXPECT_EQ(legacy_fish.size(), std::size_t{2}); // end2end 旧接口不做 NMS
    EXPECT_EQ(multi_fish.size(), std::size_t{1});  // 多类接口执行按类 NMS
    EXPECT_EQ(multi_fish[0].box.x, static_cast<int>(legacy_fish[0].x1));
    EXPECT_EQ(multi_fish[0].box.y, static_cast<int>(legacy_fish[0].y1));
}

PETIT_TEST(M5MultiClassMaaDetectParamAndDetailCompat) {
    const auto labels9 = petit::default_multiclass_label_list();
    const petit::Rect roi{32, 92, 1216, 493};

    // 1. 9 类参数构造（NCNN EP）。
    const std::string param_mc = petit::build_maa_multiclass_detect_param(
        "fishing/petit_multi_n.onnx",
        labels9,
        {0, 1, 2, 3, 7},
        0.42,
        roi,
        petit::InferenceEp::Ncnn);
    const auto parsed_mc = petit::parse_json(param_mc);
    EXPECT_TRUE(parsed_mc.ok());
    EXPECT_EQ(parsed_mc.value.find("model")->as_string(), std::string("fishing/petit_multi_n.onnx"));
    EXPECT_EQ(parsed_mc.value.find("labels")->as_array().size(), std::size_t{9});
    EXPECT_EQ(parsed_mc.value.find("labels")->as_array()[0].as_string(), std::string("fish"));
    EXPECT_EQ(parsed_mc.value.find("labels")->as_array()[8].as_string(), std::string("building"));
    EXPECT_EQ(parsed_mc.value.find("expected")->as_array().size(), std::size_t{5});
    EXPECT_EQ(parsed_mc.value.find("threshold")->as_array().size(), std::size_t{5});
    EXPECT_NEAR(parsed_mc.value.find("threshold")->as_array()[0].as_double(), 0.42, 1e-6);
    EXPECT_EQ(parsed_mc.value.find("inference_ep")->as_string(), std::string("ncnn"));

    // 默认 Auto 不附带 inference_ep；labels 为空回退 9 类默认表；threshold 裁剪到 [0.05, 0.99]。
    const std::string param_auto = petit::build_maa_multiclass_detect_param(
        "fishing/petit_multi_n.onnx", {}, {0, 8}, 1.5, roi, petit::InferenceEp::Auto);
    const auto parsed_auto = petit::parse_json(param_auto);
    EXPECT_TRUE(parsed_auto.ok());
    EXPECT_FALSE(parsed_auto.value.contains("inference_ep"));
    EXPECT_EQ(parsed_auto.value.find("labels")->as_array().size(), std::size_t{9});
    EXPECT_NEAR(parsed_auto.value.find("threshold")->as_array()[0].as_double(), 0.99, 1e-6);

    // 2. 旧 3 类 build_maa_nn_detect_param 向后兼容。
    const std::string param_legacy =
        petit::build_maa_nn_detect_param(roi, "fishing/fish_n_640.onnx", 0.38, 0);
    const auto parsed_leg = petit::parse_json(param_legacy);
    EXPECT_TRUE(parsed_leg.ok());
    EXPECT_EQ(parsed_leg.value.find("labels")->as_array().size(), std::size_t{3});
    EXPECT_EQ(parsed_leg.value.find("labels")->as_array()[0].as_string(), std::string("fishA"));
    EXPECT_EQ(parsed_leg.value.find("labels")->as_array()[1].as_string(), std::string("yupiao"));
    EXPECT_EQ(parsed_leg.value.find("labels")->as_array()[2].as_string(), std::string("yupiao2"));
    EXPECT_EQ(parsed_leg.value.find("expected")->as_array().size(), std::size_t{1});
    EXPECT_EQ(parsed_leg.value.find("expected")->as_array()[0].as_int(), 0);
    EXPECT_FALSE(parsed_leg.value.contains("inference_ep"));

    // 3. parse_maa_multiclass_detect_detail 保留所有请求类别并映射规范标签。
    const std::string detail = R"({"all":[
        {"cls_index":0,"label":"fishA","score":0.86,"box":[300,260,40,28]},
        {"cls_index":2,"label":"yupiao2","score":0.79,"box":[510,310,18,22]},
        {"cls_index":5,"score":0.64,"box":[720,400,26,24]},
        {"cls_index":7,"label":"tree_fruit","score":0.38,"box":[880,180,52,60]},
        {"cls_index":7,"label":"tree_fruit","score":0.37,"box":[900,180,52,60]}
    ]})";
    const auto all_dets =
        petit::parse_maa_multiclass_detect_detail(detail, labels9, {}, 0.38);
    EXPECT_EQ(all_dets.size(), std::size_t{4});
    EXPECT_EQ(all_dets[0].label, std::string("fish"));
    EXPECT_EQ(all_dets[0].box, (petit::Rect{300, 260, 40, 28}));
    EXPECT_EQ(all_dets[1].class_id, 2);
    EXPECT_EQ(all_dets[1].label, std::string("bobber_bite"));
    EXPECT_EQ(all_dets[2].class_id, 5);
    EXPECT_EQ(all_dets[2].label, std::string("bug"));
    EXPECT_EQ(all_dets[3].class_id, 7);
    EXPECT_NEAR(all_dets[3].score, 0.38, 1e-6);

    const auto subset =
        petit::parse_maa_multiclass_detect_detail(detail, labels9, {2, 5}, 0.0);
    EXPECT_EQ(subset.size(), std::size_t{2});
    EXPECT_EQ(subset[0].class_id, 2);
    EXPECT_EQ(subset[1].class_id, 5);

    // 旧 parse_maa_nn_detect_detail 委托过滤单类 / -1 保留全类。
    const auto leg_only_fish = petit::parse_maa_nn_detect_detail(detail, 0.38, 0);
    EXPECT_EQ(leg_only_fish.size(), std::size_t{1});
    EXPECT_NEAR(leg_only_fish[0].score, 0.86, 1e-6);
    EXPECT_NEAR(leg_only_fish[0].x2, 340.0, 1e-6);

    const auto leg_all = petit::parse_maa_nn_detect_detail(detail, 0.38, -1);
    EXPECT_EQ(leg_all.size(), std::size_t{4});

    // filtered 数组兼容。
    const std::string filt_only =
        R"({"filtered":[{"cls_index":3,"score":0.73,"box":[120,240,30,30]}]})";
    const auto from_filtered =
        petit::parse_maa_multiclass_detect_detail(filt_only, labels9, {3});
    EXPECT_EQ(from_filtered.size(), std::size_t{1});
    EXPECT_EQ(from_filtered[0].label, std::string("coral"));
}

PETIT_TEST(M5HudMaskAndInferenceEpMapping) {
    // 1. InferenceEp 字符串解析与 MaaFramework 枚举值映射。
    EXPECT_EQ(petit::parse_inference_ep("auto"), petit::InferenceEp::Auto);
    EXPECT_EQ(petit::parse_inference_ep("  AUTO\t"), petit::InferenceEp::Auto);
    EXPECT_EQ(petit::parse_inference_ep("cpu"), petit::InferenceEp::Cpu);
    EXPECT_EQ(petit::parse_inference_ep("Cpu"), petit::InferenceEp::Cpu);
    EXPECT_EQ(petit::parse_inference_ep("ncnn"), petit::InferenceEp::Ncnn);
    EXPECT_EQ(petit::parse_inference_ep(" NCNN "), petit::InferenceEp::Ncnn);
    EXPECT_EQ(petit::parse_inference_ep("cuda"), petit::InferenceEp::Auto);
    EXPECT_EQ(petit::parse_inference_ep(""), petit::InferenceEp::Auto);

    EXPECT_EQ(petit::inference_ep_to_maa_value(petit::InferenceEp::Auto), 0);
    EXPECT_EQ(petit::inference_ep_to_maa_value(petit::InferenceEp::Cpu), 1);
    EXPECT_EQ(petit::inference_ep_to_maa_value(petit::InferenceEp::Ncnn), 6);
    EXPECT_EQ(std::string(petit::inference_ep_to_string(petit::InferenceEp::Auto)), "auto");
    EXPECT_EQ(std::string(petit::inference_ep_to_string(petit::InferenceEp::Cpu)), "cpu");
    EXPECT_EQ(std::string(petit::inference_ep_to_string(petit::InferenceEp::Ncnn)), "ncnn");

    // 2. HUD 掩膜清零左下摇杆与右下动作按钮，同时保留上方水域像素。
    petit::CoordMapper m720(1280, 720);
    petit::Image frame(1280, 720, 3);
    frame.fill_bgr(205, 130, 35);
    petit::mask_hud_for_fish_detect(frame, m720);

    // 上方水域与中间水面保持原色。
    EXPECT_EQ(frame.ptr(640, 180)[0], std::uint8_t{205});
    EXPECT_EQ(frame.ptr(640, 180)[1], std::uint8_t{130});
    EXPECT_EQ(frame.ptr(640, 180)[2], std::uint8_t{35});
    EXPECT_EQ(frame.ptr(391, 405)[0], std::uint8_t{205});
    EXPECT_EQ(frame.ptr(390, 404)[0], std::uint8_t{205});
    EXPECT_EQ(frame.ptr(959, 520)[0], std::uint8_t{205});
    EXPECT_EQ(frame.ptr(960, 519)[0], std::uint8_t{205});

    // 左下摇杆与右下按钮区域全通道清零。
    for (int ch = 0; ch < 3; ++ch) {
        EXPECT_EQ(frame.ptr(0, 719)[ch], std::uint8_t{0});
        EXPECT_EQ(frame.ptr(200, 560)[ch], std::uint8_t{0});
        EXPECT_EQ(frame.ptr(390, 405)[ch], std::uint8_t{0});
        EXPECT_EQ(frame.ptr(960, 520)[ch], std::uint8_t{0});
        EXPECT_EQ(frame.ptr(1279, 719)[ch], std::uint8_t{0});
    }
}

PETIT_TEST(M5FallbackVoxelDetectorPrimaryAndFallbacks) {
    M5TempDir tmp("voxel_fb");
    const fs::path valid_model = tmp.path / "voxel_n.onnx";
    write_bytes(valid_model, {0x08u, 0x08u, 0x12u, 0x05u, 'v', 'o', 'x', 'e', 'l'});
    const fs::path empty_model = tmp.path / "empty.onnx";
    write_bytes(empty_model, {});
    const fs::path missing_model = tmp.path / "does_not_exist.onnx";

    const petit::Image pano = make_synthetic_voxel_pano();
    petit::nav::IslandMeta meta{};
    meta.tile_size_px = 32.0;
    meta.pano_w = pano.width();
    meta.pano_h = pano.height();
    meta.grid_w = 8;
    meta.grid_h = 8;

    petit::nav::ClassicalVoxelObjectDetector classical;
    const auto classical_ref = classical.detect(pano.view(), meta);
    EXPECT_TRUE(classical_ref.ok());

    // A. 有效 ONNX 主检测器命中（返回对象 + 语义格）。
    auto det_ok = petit::nav::make_voxel_object_detector(
        valid_model,
        [](const petit::ImageView&, const petit::nav::IslandMeta&) {
            petit::nav::OnnxVoxelRawOutput raw{};
            raw.mask_w = 8;
            raw.mask_h = 8;
            raw.semantic_mask.assign(64, static_cast<std::uint8_t>(petit::nav::VoxelSemanticClass::Walkable));
            raw.semantic_mask[9] = static_cast<std::uint8_t>(petit::nav::VoxelSemanticClass::Cliff1);
            raw.boxes.push_back({petit::nav::VoxelSemanticClass::TreeFruit, 96.0, 96.0, 32.0, 32.0, 0.97});
            return petit::Result<petit::nav::OnnxVoxelRawOutput>::success(std::move(raw));
        });
    EXPECT_TRUE(det_ok.has_primary_onnx());
    const auto r_ok = det_ok.detect(pano.view(), meta);
    EXPECT_TRUE(r_ok.ok());
    EXPECT_TRUE(det_ok.used_onnx());
    EXPECT_EQ(det_ok.onnx_hit_count(), std::uint64_t{1});
    EXPECT_EQ(det_ok.fallback_count(), std::uint64_t{0});
    EXPECT_EQ(r_ok.value.objects.size(), std::size_t{1});
    EXPECT_EQ(r_ok.value.objects[0].detector, std::string("onnx_voxel_v2"));
    EXPECT_EQ(r_ok.value.grid.get(1, 1), petit::nav::GridCellKind::Cliff1);

    // B. 仅含非可行走语义掩膜（无框）的 ONNX 结果同样视为有效命中。
    auto det_mask_only = petit::nav::make_voxel_object_detector(
        valid_model,
        [](const petit::ImageView&, const petit::nav::IslandMeta&) {
            petit::nav::OnnxVoxelRawOutput raw{};
            raw.mask_w = 4;
            raw.mask_h = 4;
            raw.semantic_mask.assign(16, static_cast<std::uint8_t>(petit::nav::VoxelSemanticClass::Walkable));
            raw.semantic_mask[0] = static_cast<std::uint8_t>(petit::nav::VoxelSemanticClass::Water);
            return petit::Result<petit::nav::OnnxVoxelRawOutput>::success(std::move(raw));
        });
    const auto r_mask = det_mask_only.detect(pano.view(), meta);
    EXPECT_TRUE(r_mask.ok());
    EXPECT_TRUE(det_mask_only.used_onnx());
    EXPECT_EQ(det_mask_only.fallback_count(), std::uint64_t{0});

    // C. 回调抛出异常 -> 透明回退经典检测器。
    auto det_throw = petit::nav::make_voxel_object_detector(
        valid_model,
        [](const petit::ImageView&, const petit::nav::IslandMeta&)
            -> petit::Result<petit::nav::OnnxVoxelRawOutput> {
            throw std::runtime_error("simulated ORT crash");
        });
    EXPECT_TRUE(det_throw.has_primary_onnx());
    const auto r_throw = det_throw.detect(pano.view(), meta);
    EXPECT_TRUE(r_throw.ok());
    EXPECT_FALSE(det_throw.used_onnx());
    EXPECT_EQ(det_throw.fallback_count(), std::uint64_t{1});
    EXPECT_EQ(r_throw.value.objects.size(), classical_ref.value.objects.size());

    // D. 回调返回全空输出（无框且无非 Walkable 掩膜）-> 透明回退经典检测器。
    auto det_empty_out = petit::nav::make_voxel_object_detector(
        valid_model,
        [](const petit::ImageView&, const petit::nav::IslandMeta&) {
            return petit::Result<petit::nav::OnnxVoxelRawOutput>::success({});
        });
    const auto r_empty = det_empty_out.detect(pano.view(), meta);
    EXPECT_TRUE(r_empty.ok());
    EXPECT_FALSE(det_empty_out.used_onnx());
    EXPECT_EQ(det_empty_out.fallback_count(), std::uint64_t{1});
    EXPECT_EQ(r_empty.value.objects.size(), classical_ref.value.objects.size());

    // E. 回调返回尺寸损坏的 semantic_mask -> 透明回退经典检测器。
    auto det_bad_mask = petit::nav::make_voxel_object_detector(
        valid_model,
        [](const petit::ImageView&, const petit::nav::IslandMeta&) {
            petit::nav::OnnxVoxelRawOutput raw{};
            raw.mask_w = 4;
            raw.mask_h = 4;
            raw.semantic_mask = {1u, 2u}; // 期望 16 字节
            return petit::Result<petit::nav::OnnxVoxelRawOutput>::success(std::move(raw));
        });
    const auto r_bad = det_bad_mask.detect(pano.view(), meta);
    EXPECT_TRUE(r_bad.ok());
    EXPECT_FALSE(det_bad_mask.used_onnx());
    EXPECT_EQ(det_bad_mask.fallback_count(), std::uint64_t{1});

    // F. 模型缺失 / 0 字节文件 / 空回调 -> 不挂载 ONNX 主检测器，直走经典路径。
    auto dummy_cb = [](const petit::ImageView&, const petit::nav::IslandMeta&) {
        return petit::Result<petit::nav::OnnxVoxelRawOutput>::failure("should not be invoked");
    };
    auto det_missing = petit::nav::make_voxel_object_detector(missing_model, dummy_cb);
    EXPECT_FALSE(det_missing.has_primary_onnx());
    EXPECT_EQ(det_missing.name(), std::string("classical_voxel_v1"));
    EXPECT_TRUE(det_missing.detect(pano.view(), meta).ok());
    EXPECT_FALSE(det_missing.used_onnx());
    EXPECT_EQ(det_missing.fallback_count(), std::uint64_t{1});

    auto det_zero = petit::nav::make_voxel_object_detector(empty_model, dummy_cb);
    EXPECT_FALSE(det_zero.has_primary_onnx());

    auto det_null_cb = petit::nav::make_voxel_object_detector(valid_model, nullptr);
    EXPECT_FALSE(det_null_cb.has_primary_onnx());
    EXPECT_TRUE(det_null_cb.detect(pano.view(), meta).ok());
    EXPECT_EQ(det_null_cb.fallback_count(), std::uint64_t{1});
}

PETIT_TEST(M5OnnxModelDescriptorInspection) {
    M5TempDir tmp("onnx_desc");

    // 1. 合法合成 ModelProto 头部（ir_version=8 + producer_name）。
    const fs::path good = tmp.path / "nested" / "synth_multi.onnx";
    write_bytes(good, {0x08u, 0x08u, 0x12u, 0x05u, 'p', 'e', 't', 'i', 't'});
    const auto d_good = petit::inspect_onnx_model_descriptor(good);
    EXPECT_TRUE(d_good.exists);
    EXPECT_EQ(d_good.size_bytes, std::uint64_t{9});
    EXPECT_TRUE(d_good.has_magic_ok);
    EXPECT_EQ(d_good.filename, std::string("synth_multi.onnx"));
    EXPECT_TRUE(d_good.filename.find('/') == std::string::npos);
    EXPECT_TRUE(d_good.filename.find('\\') == std::string::npos);
    EXPECT_TRUE(d_good.filename.find(':') == std::string::npos);

    // 2. 其他合法 ModelProto 首个字段标签（单字节 0x3A/0x42 与双字节 0xA2 0x01 / 0xCA 0x01 / 0xD2 0x01）。
    const fs::path good_graph = tmp.path / "graph_first.onnx";
    write_bytes(good_graph, {0x3Au, 0x02u, 0x0Au, 0x00u});
    EXPECT_TRUE(petit::inspect_onnx_model_descriptor(good_graph).has_magic_ok);

    const fs::path good_training = tmp.path / "training_first.onnx";
    write_bytes(good_training, {0xA2u, 0x01u, 0x02u, 0x0Au, 0x00u});
    EXPECT_TRUE(petit::inspect_onnx_model_descriptor(good_training).has_magic_ok);

    const fs::path good_funcs = tmp.path / "functions_first.onnx";
    write_bytes(good_funcs, {0xCAu, 0x01u, 0x02u, 0x0Au, 0x00u});
    EXPECT_TRUE(petit::inspect_onnx_model_descriptor(good_funcs).has_magic_ok);

    const fs::path good_cfg = tmp.path / "config_first.onnx";
    write_bytes(good_cfg, {0xD2u, 0x01u, 0x00u});
    EXPECT_TRUE(petit::inspect_onnx_model_descriptor(good_cfg).has_magic_ok);

    // 3. 损坏/非 ONNX 内容（ASCII 文本 / BMP "BM..." / ir_version 越界 / 截断与超长 varint / 单字节）。
    const fs::path bad_text = tmp.path / "plain.onnx";
    write_bytes(bad_text, {'n', 'o', 't', '_', 'o', 'n', 'n', 'x'});
    const auto d_bad = petit::inspect_onnx_model_descriptor(bad_text);
    EXPECT_TRUE(d_bad.exists);
    EXPECT_EQ(d_bad.size_bytes, std::uint64_t{8});
    EXPECT_FALSE(d_bad.has_magic_ok);

    // 短 BMP："BM..." 0x42 + len 0x4D (77) > 剩余字节 -> 拒绝。
    const fs::path bad_bmp_short = tmp.path / "short_bmp.onnx";
    write_bytes(bad_bmp_short, {'B', 'M', 0x10u, 0x00u, 0x00u, 0x00u, 0u, 0u, 0u, 0u, 0x0Eu, 0u, 0u, 0u, 0u, 0u});
    EXPECT_FALSE(petit::inspect_onnx_model_descriptor(bad_bmp_short).has_magic_ok);

    // 完整 >=79B 标准 BMP 文件头同样拒绝。
    std::vector<std::uint8_t> bmp_full(96u, 0u);
    bmp_full[0] = 'B';
    bmp_full[1] = 'M';
    bmp_full[2] = 96u;
    const fs::path bad_bmp_full = tmp.path / "full_bmp.onnx";
    write_bytes(bad_bmp_full, bmp_full);
    EXPECT_FALSE(petit::inspect_onnx_model_descriptor(bad_bmp_full).has_magic_ok);

    // 截断 varint 与超过 10 字节未终止 varint 均拒绝。
    const fs::path bad_trunc_varint = tmp.path / "trunc_varint.onnx";
    write_bytes(bad_trunc_varint, {0x08u, 0x80u, 0x80u, 0x80u});
    EXPECT_FALSE(petit::inspect_onnx_model_descriptor(bad_trunc_varint).has_magic_ok);

    const fs::path bad_trunc_2b = tmp.path / "trunc_2b_tag.onnx";
    write_bytes(bad_trunc_2b, {0xA2u, 0x01u});
    EXPECT_FALSE(petit::inspect_onnx_model_descriptor(bad_trunc_2b).has_magic_ok);

    const fs::path bad_long_varint = tmp.path / "long_varint.onnx";
    write_bytes(bad_long_varint, {0x08u, 0x81u, 0x81u, 0x81u, 0x81u, 0x81u, 0x81u, 0x81u, 0x81u, 0x81u, 0x81u, 0x01u});
    EXPECT_FALSE(petit::inspect_onnx_model_descriptor(bad_long_varint).has_magic_ok);

    // 声称长度超出文件剩余字节的 length-delimited 字段拒绝。
    const fs::path bad_len_overflow = tmp.path / "len_overflow.onnx";
    write_bytes(bad_len_overflow, {0x3Au, 0x40u, 0x0Au, 0x00u});
    EXPECT_FALSE(petit::inspect_onnx_model_descriptor(bad_len_overflow).has_magic_ok);

    const fs::path bad_ir0 = tmp.path / "ir0.onnx";
    write_bytes(bad_ir0, {0x08u, 0x00u, 0x12u, 0x00u});
    EXPECT_FALSE(petit::inspect_onnx_model_descriptor(bad_ir0).has_magic_ok);

    // ir_version = 1001 (0xE9 0x07) > 1000 -> 拒绝。
    const fs::path bad_ir_hi = tmp.path / "ir_high.onnx";
    write_bytes(bad_ir_hi, {0x08u, 0xE9u, 0x07u});
    EXPECT_FALSE(petit::inspect_onnx_model_descriptor(bad_ir_hi).has_magic_ok);

    const fs::path one_byte = tmp.path / "tiny.onnx";
    write_bytes(one_byte, {0x08u});
    EXPECT_FALSE(petit::inspect_onnx_model_descriptor(one_byte).has_magic_ok);

    // 4. 空文件。
    const fs::path empty = tmp.path / "empty.onnx";
    write_bytes(empty, {});
    const auto d_empty = petit::inspect_onnx_model_descriptor(empty);
    EXPECT_TRUE(d_empty.exists);
    EXPECT_EQ(d_empty.size_bytes, std::uint64_t{0});
    EXPECT_FALSE(d_empty.has_magic_ok);
    EXPECT_EQ(d_empty.filename, std::string("empty.onnx"));

    // 5. 缺失文件。
    const fs::path missing = tmp.path / "missing_model.onnx";
    const auto d_missing = petit::inspect_onnx_model_descriptor(missing);
    EXPECT_FALSE(d_missing.exists);
    EXPECT_EQ(d_missing.size_bytes, std::uint64_t{0});
    EXPECT_FALSE(d_missing.has_magic_ok);
    EXPECT_EQ(d_missing.filename, std::string("missing_model.onnx"));

#ifdef PETIT_REPO_RESOURCE_DIR
    // 6. 若仓库真实 fish_n_640.onnx 存在，校验其通过轻量 magic 检查。
    const fs::path real_fish =
        fs::path(PETIT_REPO_RESOURCE_DIR) / "model" / "detect" / "fishing" / "fish_n_640.onnx";
    std::error_code ec;
    if (fs::is_regular_file(real_fish, ec) && !ec) {
        const auto d_real = petit::inspect_onnx_model_descriptor(real_fish);
        EXPECT_TRUE(d_real.exists);
        EXPECT_TRUE(d_real.size_bytes > 1000000u);
        EXPECT_TRUE(d_real.has_magic_ok);
        EXPECT_EQ(d_real.filename, std::string("fish_n_640.onnx"));
    }
#endif
}

PETIT_TEST(M5ProbeWaterVisionReportsAnonymousNnModels) {
    M5TempDir tmp("probe_nn_meta");
    const fs::path pi_root = tmp.path / "secret_user_home_12345";
    const fs::path res_root = pi_root / "resource";
    const fs::path ov_root = pi_root / "overrides";
    fs::create_directories(ov_root);

    write_bytes(res_root / "model" / "detect" / "fishing" / "fish_n_640.onnx",
                {0x08u, 0x08u, 0x12u, 0x04u, 'f', 'i', 's', 'h'});
    write_bytes(res_root / "model" / "detect" / "fishing" / "petit_multi_n.onnx",
                {0x08u, 0x09u, 0x12u, 0x05u, 'm', 'u', 'l', 't', 'i', 0x3Au, 0x00u});

    petit::Image img(320, 180, 3);
    img.fill_bgr(110, 175, 205);
    img.fill_rect_bgr({0, 20, 160, 150}, 210, 120, 20);
    const fs::path png_path = tmp.path / "water_sample.png";
    const auto saved = petit::nav::save_png_file(png_path, img.view());
    EXPECT_TRUE(saved.ok());

    petit::ProbeOptions opts{};
    opts.default_pi_root = pi_root;
    opts.default_overrides_dir = ov_root;

    petit::JsonValue req = petit::JsonValue::object();
    req.set("op", "inspect_water_vision");
    req.set("image_path", png_path.string());
    req.set("mode", "ocean");
    req.set("use_onnx", false);

    const auto resp = petit::run_probe_request(req, opts);
    EXPECT_EQ(resp.exit_code, petit::kProbeExitOk);
    const auto* nn = resp.body.find("nn_models");
    EXPECT_TRUE(nn != nullptr && nn->is_object());

    const auto* m_fish = nn->find("fish_n_640.onnx");
    EXPECT_TRUE(m_fish != nullptr && m_fish->is_object());
    EXPECT_TRUE(m_fish->find("exists")->as_bool());
    EXPECT_EQ(m_fish->find("size_bytes")->as_int64(), std::int64_t{8});
    EXPECT_TRUE(m_fish->find("has_magic_ok")->as_bool());
    EXPECT_EQ(m_fish->find("filename")->as_string(), std::string("fish_n_640.onnx"));

    const auto* m_multi = nn->find("petit_multi_n.onnx");
    EXPECT_TRUE(m_multi != nullptr && m_multi->is_object());
    EXPECT_TRUE(m_multi->find("exists")->as_bool());
    EXPECT_EQ(m_multi->find("size_bytes")->as_int64(), std::int64_t{11});
    EXPECT_TRUE(m_multi->find("has_magic_ok")->as_bool());
    EXPECT_EQ(m_multi->find("filename")->as_string(), std::string("petit_multi_n.onnx"));

    const auto* m_voxel = nn->find("voxel_n.onnx");
    EXPECT_TRUE(m_voxel != nullptr && m_voxel->is_object());
    EXPECT_FALSE(m_voxel->find("exists")->as_bool());
    EXPECT_EQ(m_voxel->find("size_bytes")->as_int64(), std::int64_t{0});
    EXPECT_FALSE(m_voxel->find("has_magic_ok")->as_bool());
    EXPECT_EQ(m_voxel->find("filename")->as_string(), std::string("voxel_n.onnx"));

    // 严格匿名校验：nn_models 绝不能包含任何路径分隔符、盘符冒号或目录名/PII。
    assert_json_strings_anonymous(*nn, "secret_user_home_12345");
    const std::string dumped = nn->dump();
    EXPECT_TRUE(dumped.find('/') == std::string::npos);
    EXPECT_TRUE(dumped.find('\\') == std::string::npos);
    EXPECT_TRUE(dumped.find("secret_user_home_12345") == std::string::npos);
}
