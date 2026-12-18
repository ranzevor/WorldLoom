#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>
#include <memory>
#include <atomic>

namespace worldloom::apps::game_archive {

struct Dependency {
    std::string id;
    std::string content_id;
    std::filesystem::path root;
};

struct Inputs {
    std::filesystem::path runtime;
    std::filesystem::path client_root;
    std::filesystem::path package_root;
    std::string manifest;
    bool web{};
    bool platform_locked{};
    std::string package_content_id{};
    std::vector<Dependency> dependencies{};
    std::filesystem::path license_root{};
    std::span<const std::uint8_t> opening{};
};

class Archive {
public:
    struct Layout;
    Archive()=default;
    explicit Archive(std::shared_ptr<const Layout> blocks):blocks_(std::move(blocks)) {}
    [[nodiscard]] std::size_t size() const;
    [[nodiscard]] std::size_t Resident() const;
    [[nodiscard]] std::string ContentId() const;
    [[nodiscard]] bool Read(std::size_t offset,std::size_t length,std::string& bytes) const;
private:
    std::shared_ptr<const Layout> blocks_;
};

[[nodiscard]] bool Build(const Inputs& inputs, Archive& archive, std::string& error,
                         const std::filesystem::path& additional_server = {},
                         const std::atomic_bool* cancel = nullptr);

} // namespace worldloom::apps::game_archive
