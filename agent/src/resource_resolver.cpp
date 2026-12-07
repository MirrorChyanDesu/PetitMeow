#include "petit/resource_resolver.hpp"

#include <cstdlib>
#include <system_error>

namespace petit {

namespace {

bool file_exists(const std::filesystem::path& p) {
    if (p.empty()) {
        return false;
    }
    std::error_code ec;
    return std::filesystem::is_regular_file(p, ec) && !ec;
}

} // namespace

ResourceResolver::ResourceResolver(std::filesystem::path resource_root,
                                   std::filesystem::path overrides_root)
    : resource_root_(std::move(resource_root)),
      overrides_root_(std::move(overrides_root)) {}

ResourceResolver ResourceResolver::from_environment(const std::filesystem::path& pi_root) {
    std::filesystem::path res_root = pi_root / "resource";
    std::error_code ec;
    if (!std::filesystem::exists(res_root, ec)) {
        // 兼容直接以 resource 目录作为工作目录的布局。
        if (std::filesystem::exists(pi_root / "image", ec)) {
            res_root = pi_root;
        }
    }
    std::filesystem::path ov_root = pi_root / "overrides";
    if (const char* env_ov = std::getenv("PETIT_OVERRIDES_DIR"); env_ov != nullptr && env_ov[0] != '\0') {
        ov_root = std::filesystem::path(env_ov);
    }
    return ResourceResolver(std::move(res_root), std::move(ov_root));
}

bool ResourceResolver::is_safe_relative(std::string_view rel_path) {
    if (rel_path.empty()) {
        return false;
    }
    const std::filesystem::path p(rel_path);
    if (p.is_absolute() || p.has_root_name() || p.has_root_directory()) {
        return false;
    }
    // 禁止路径穿越跳出 overrides / resource 根目录。
    for (const auto& part : p) {
        if (part == "..") {
            return false;
        }
    }
    return true;
}

std::optional<std::filesystem::path> ResourceResolver::resolve_first(
    const std::filesystem::path& override_sub,
    const std::filesystem::path& resource_sub,
    std::string_view rel_path) const {
    if (!is_safe_relative(rel_path)) {
        return std::nullopt;
    }
    const std::filesystem::path rel(rel_path);
    if (!overrides_root_.empty()) {
        const auto p = (overrides_root_ / override_sub / rel).lexically_normal();
        if (file_exists(p)) {
            return p;
        }
    }
    if (!resource_root_.empty()) {
        const auto p = (resource_root_ / resource_sub / rel).lexically_normal();
        if (file_exists(p)) {
            return p;
        }
    }
    if (!fallback_root_.empty()) {
        const auto p = (fallback_root_ / resource_sub / rel).lexically_normal();
        if (file_exists(p)) {
            return p;
        }
    }
    return std::nullopt;
}

std::optional<std::filesystem::path> ResourceResolver::resolve_image(std::string_view rel_path) const {
    // 共享契约 #5：overrides/images/<rel> > resource/image/<rel>
    return resolve_first("images", "image", rel_path);
}

std::optional<std::filesystem::path> ResourceResolver::resolve_model(std::string_view rel_path) const {
    return resolve_first("model", "model", rel_path);
}

std::optional<std::filesystem::path> ResourceResolver::resolve_profile(std::string_view rel_path) const {
    return resolve_first("profiles", "presets", rel_path);
}

std::optional<std::filesystem::path> ResourceResolver::resolve_data(std::string_view rel_path) const {
    return resolve_first("data", "data", rel_path);
}

std::vector<std::filesystem::path> ResourceResolver::profile_layer_paths(int width, int height) const {
    std::vector<std::filesystem::path> layers;
    const std::string res_name = std::to_string(width) + "x" + std::to_string(height) + ".json";

    auto push_if_exists = [&](const std::filesystem::path& p) {
        if (file_exists(p)) {
            layers.push_back(p);
        }
    };

    // 优先级从低到高依次叠加，实现增量覆写：fallback -> resource/presets -> overrides/profiles。
    if (!fallback_root_.empty()) {
        push_if_exists(fallback_root_ / "presets" / "default_anchors.json");
        push_if_exists(fallback_root_ / "presets" / "default.json");
        push_if_exists(fallback_root_ / "presets" / res_name);
    }
    if (!resource_root_.empty()) {
        push_if_exists(resource_root_ / "presets" / "default_anchors.json");
        push_if_exists(resource_root_ / "presets" / "default.json");
        push_if_exists(resource_root_ / "presets" / res_name);
    }
    if (!overrides_root_.empty()) {
        push_if_exists(overrides_root_ / "profiles" / "default.json");
        push_if_exists(overrides_root_ / "profiles" / res_name);
    }
    return layers;
}

} // namespace petit
