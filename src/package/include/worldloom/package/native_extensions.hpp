#pragma once

#include <worldloom/package/native_api.hpp>
#include <worldloom/core/value.hpp>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace worldloom::package::native {
using Key=std::pair<std::string,std::string>;
using ServiceKey=std::pair<std::string,std::string>;
struct Release {
    Key identity;
    std::string target;
    std::filesystem::path directory;
    core::Value manifest;
    std::vector<Key> dependencies;
    [[nodiscard]] std::string Route() const;
    [[nodiscard]] bool Provides(std::string_view kind,std::string_view key) const;
    [[nodiscard]] bool ReadAsset(std::string_view group,std::string_view name,std::string& bytes) const;
    using StreamSink=std::function<void(std::uintmax_t,std::string_view)>;
    [[nodiscard]] bool StreamFile(std::string_view part,const StreamSink& sink,std::string& error) const;
    [[nodiscard]] core::Value RuntimeManifest() const;
};
struct Module;
struct Binding {
    std::vector<std::shared_ptr<const Module>> modules;
    std::vector<Release> releases;
    std::map<ServiceKey,Service> capabilities;
    core::Value declared{core::Value::Array{}};

    template<class Table>
    [[nodiscard]] const Table* Find(std::string_view kind,std::string_view key) const {
        const auto item=capabilities.find({std::string(kind),std::string(key)});
        return item!=capabilities.end() && item->second.bytes==sizeof(Table)
            ?static_cast<const Table*>(item->second.table):nullptr;
    }
    [[nodiscard]] const Release* Owner(std::string_view kind,std::string_view key) const;
    [[nodiscard]] core::Value Lock() const;
    void Write(core::Value::Object& data) const;
};
using Dependencies=std::shared_ptr<const Binding>;

class Catalog {
public:
    explicit Catalog(std::filesystem::path root={},bool studio=false,std::vector<Service> host={});
    [[nodiscard]] const std::filesystem::path& Root() const noexcept {return root_;}
    [[nodiscard]] bool Resolve(const core::Value& definition,Dependencies& result,std::string& error,bool activate=true);
    [[nodiscard]] bool Describe(const Key& identity,std::string_view target,Release& output,std::string& error) const;
    [[nodiscard]] std::vector<Release> Installed() const;
    [[nodiscard]] std::vector<Release> AssetOwners() const;
    [[nodiscard]] core::Value Inventory() const;
private:
    std::filesystem::path root_;
    bool studio_;
    std::vector<Service> services_;
    mutable std::mutex mutex_;
    std::map<Key,std::weak_ptr<const Binding>> cache_;
    std::map<Key,Release> asset_owners_;
    [[nodiscard]] bool Activate(const Release& release,const std::vector<Dependencies>& prerequisites,
                                Dependencies& loaded,std::string& error);
};

[[nodiscard]] std::shared_ptr<Catalog> Local();
void Configure(std::shared_ptr<Catalog> catalog);
[[nodiscard]] bool Combine(const std::vector<Dependencies>& inputs,Dependencies& result,std::string& error);
[[nodiscard]] core::Value RequirementSchema();
[[nodiscard]] bool ReadRequirements(const core::Value* items,std::vector<Key>& result,std::string& error);
[[nodiscard]] core::Value Requirements(const std::vector<Key>& keys);
[[nodiscard]] std::string Platform();
[[nodiscard]] std::filesystem::path DefaultRoot();

// Binding is scoped to one definition while compiling nested rules and models.
// A present but empty binding excludes providers of every other work.
class Scope {
    const Dependencies* prior_;
    Dependencies value_;
public:
    explicit Scope(Dependencies value) noexcept;
    ~Scope();
    Scope(const Scope&)=delete;
    Scope& operator=(const Scope&)=delete;
    [[nodiscard]] static const Dependencies* Current() noexcept;
};
} // namespace worldloom::package::native
