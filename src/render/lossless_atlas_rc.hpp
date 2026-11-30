#pragma once
#include <cstddef>
#include <cstdint>
#if __has_include("render/native_icon_atlas_table.hpp")
#include "render/native_icon_atlas_table.hpp"
#elif __has_include("native_icon_atlas_table.hpp")
#include "native_icon_atlas_table.hpp"
#endif
namespace icefeather::textures::lossless_rc {
inline constexpr int kRcId_native_icons1024 = 201;
inline constexpr std::size_t kRawBytes_native_icons1024 = 4194304u;
inline constexpr std::uint32_t kCrc32_native_icons1024 = 0xE50CB148u;
inline constexpr int kRcId_prox_normal_wav = 204;
inline constexpr std::size_t kRawBytes_prox_normal_wav = 5634506u;
inline constexpr std::uint32_t kCrc32_prox_normal_wav = 0xFBCE995Du;
inline constexpr int kRcId_prox_boss_wav = 205;
inline constexpr std::size_t kRawBytes_prox_boss_wav = 7554518u;
inline constexpr std::uint32_t kCrc32_prox_boss_wav = 0x9D48B721u;
} // namespace icefeather::textures::lossless_rc
