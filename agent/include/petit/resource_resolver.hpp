#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace petit {

// 三层资源路径解析器（遵循共享契约 #5）：
// - overrides/images/<rel> > resource/image/<rel>
// - overrides/model/<rel>  > resource/model/<rel>
// - overrides/profiles/<rel> > resource/presets/<rel>
class ResourceResolver {
public:
    ResourceResolver() = default;
    ResourceResolver(std::filesystem::path resource_root, std::filesystem::path overrides_root);

    // 根据工作目录 piRoot 与环境变量 PETIT_OVERRIDES_DIR 自动构造。
    static ResourceResolver from_environment(const std::filesystem::path& pi_root);

    const std::filesystem::path& resource_root() const { return resource_root_; }
    const std::filesystem::path& overrides_root() const { return overrides_root_; }

    // 额外只读兜底层（例如测试夹具或内置默认资源），优先级最低。
    void set_fallback_resource_root(std::filesystem::path root) { fallback_root_ = std::move(root); }

    std::optional<std::filesystem::path> resolve_image(std::string_view rel_path) const;
    std::optional<std::filesystem::path> resolve_model(std::string_view rel_path) const;
    std::optional<std::filesystem::path> resolve_profile(std::string_view rel_path) const;
    std::optional<std::filesystem::path> resolve_data(std::string_view rel_path) const;

    // 按从低到高优先级返回所有已存在的 profile 文件路径，用于增量 merge。
    std::vector<std::filesystem::path> profile_layer_paths(int width, int height) const;

private:
    static bool is_safe_relative(std::string_view rel_path);
    std::optional<std::filesystem::path> resolve_first(const std::filesystem::path& override_sub,
                                                       const std::filesystem::path& resource_sub,
                                                       std::string_view rel_path) const;

    std::filesystem::path resource_root_;
    std::filesystem::path overrides_root_;
    std::filesystem::path fallback_root_;
};

} // namespace petit
