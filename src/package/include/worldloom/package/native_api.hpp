#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>

// One exported C entry point. Service tables are borrowed from the module and
// stay valid for its lifetime. No constructor has to register with a process.
// C++ service tables use the same WorldLoom SDK ABI, STL and shared CRT.
#if defined(_WIN32)
#define WORLDLOOM_NATIVE_ENTRY extern "C" __declspec(dllexport)
#define WORLDLOOM_NATIVE_CALL __cdecl
#else
#define WORLDLOOM_NATIVE_ENTRY extern "C" __attribute__((visibility("default")))
#define WORLDLOOM_NATIVE_CALL
#endif

namespace worldloom::package::native {
inline constexpr std::uint32_t ApiVersion=1;
inline constexpr const char* EntryName="worldloom_extension_v1";
#define WL_NATIVE_STRING_I(x) #x
#define WL_NATIVE_STRING(x) WL_NATIVE_STRING_I(x)
inline constexpr char SdkAbi[]="worldloom-sdk/1"
#if defined(_MSC_VER)
    "-msvc" WL_NATIVE_STRING(_MSC_VER) "-iter" WL_NATIVE_STRING(_ITERATOR_DEBUG_LEVEL)
# if defined(_DLL)
    "-shared"
# else
    "-static"
# endif
#elif defined(_LIBCPP_VERSION)
    "-libcpp" WL_NATIVE_STRING(_LIBCPP_ABI_VERSION)
#elif defined(__GLIBCXX__)
    "-libstdcpp" WL_NATIVE_STRING(_GLIBCXX_RELEASE) "-cxx11" WL_NATIVE_STRING(_GLIBCXX_USE_CXX11_ABI)
# if defined(_GLIBCXX_DEBUG)
    "-debug"
# endif
#else
    "-other"
#endif
    ;
#undef WL_NATIVE_STRING_I
#undef WL_NATIVE_STRING

struct Service {
    const char* kind;
    const char* key;
    std::size_t bytes;
    const void* table;
};
template<class Table>
constexpr Service Provide(const char* kind,const char* key,const Table& value) noexcept {
    return {kind,key,sizeof(Table),&value};
}

struct Imports {
    std::uint32_t version;
    std::size_t bytes;
    const char* abi;
    const Service* services;
    std::size_t count;
    template<class Table>
    [[nodiscard]] const Table* Find(std::string_view family,std::string_view id) const noexcept {
        for (std::size_t i=0;i<count;++i) {
            const auto& item=services[i];
            if (family==item.kind && id==item.key && item.bytes==sizeof(Table))
                return static_cast<const Table*>(item.table);
        }
        return nullptr;
    }
};

struct Exports {
    std::uint32_t version;
    std::size_t bytes;
    const char* abi;
    const char* id;
    const char* release;
    const Service* services;
    std::size_t count;
};
using Entry=const Exports* (WORLDLOOM_NATIVE_CALL *)(const Imports*) noexcept;
static_assert(std::is_standard_layout_v<Exports> && std::is_standard_layout_v<Imports>);
inline bool Compatible(const Imports* host) noexcept {
    return host && host->version==ApiVersion && host->bytes==sizeof(Imports) &&
           host->abi && std::string_view(host->abi)==SdkAbi;
}
template<std::size_t Count>
constexpr Exports Publish(const char* id,const char* release,const Service (&services)[Count]) noexcept {
    return {ApiVersion,sizeof(Exports),SdkAbi,id,release,services,Count};
}
} // namespace worldloom::package::native
