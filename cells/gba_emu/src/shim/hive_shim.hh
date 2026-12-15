// Stand-in for the Imagine / EmuFramework pieces the GBA.emu core touches.
// The core files are compiled from the pristine upstream tree with their `import x;` lines replaced by
// `#include "hive_shim.hh"` (see ../../cmake/patch_core.cmake); everything they need from the framework is here.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <functional>
#include <memory>
#include <numeric>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace IG
{

class IO;
class ApplicationContext {};

template<class F>
struct ScopeGuard
{
	F f;
	~ScopeGuard() { f(); }
};
template<class F> ScopeGuard(F) -> ScopeGuard<F>;
template<class F> ScopeGuard<F> scopeGuard(F f) { return {std::move(f)}; }

[[noreturn]] inline void unreachable() { __builtin_unreachable(); }

template<class In, class Out>
inline Out *copy_n(In *src, size_t n, Out *dst)
{
	std::copy_n(src, n, dst);
	return dst + n;
}

// Owning byte buffer. Implicitly converts to a pointer because the core passes it to fread/fwrite/memcpy.
class ByteBuffer
{
public:
	ByteBuffer() = default;
	explicit ByteBuffer(size_t size): data_{std::make_unique<uint8_t[]>(size)}, size_{size} {}
	ByteBuffer(ByteBuffer &&) = default;
	ByteBuffer &operator=(ByteBuffer &&) = default;
	// `buffer = size` allocates a zeroed buffer of that size (Imagine's behaviour; the core relies on it)
	template<class T> requires(std::is_integral_v<T> || std::is_enum_v<T>) ByteBuffer &operator=(T size) { return *this = ByteBuffer{static_cast<size_t>(size)}; }
	uint8_t *data() const { return data_.get(); }
	size_t size() const { return size_; }
	uint8_t &operator[](size_t i) const { return data_[i]; }
	operator uint8_t *() const { return data_.get(); }
	std::span<uint8_t> span() const { return {data_.get(), size_}; }
	explicit operator bool() const { return data_ != nullptr; }
	void reset() { data_.reset(); size_ = 0; }
	bool isMappedFile() const { return false; }
private:
	std::unique_ptr<uint8_t[]> data_;
	size_t size_{};
};

namespace FileUtils
{
inline FILE *fopenUri(ApplicationContext, const char *path, const char *mode) { return std::fopen(path, mode); }
}

}

namespace EmuEx
{

class EmuSystemTaskContext {};
class EmuVideo {};
class EmuAudio {};

struct SystemLogger
{
	template<class... A> void debug(std::format_string<A...>, A &&...) const {}
	template<class... A> void info(std::format_string<A...>, A &&...) const {}
	template<class... A> void warn(std::format_string<A...>, A &&...) const {}
	template<class... A> void error(std::format_string<A...>, A &&...) const {}
};

inline constexpr SystemLogger log{};

struct GbaSystem
{
	static constexpr SystemLogger log{};
	int sensorX{}, sensorY{}, sensorZ{};
	uint8_t darknessLevel{0xee};
};

}

// Imagine's mayAliasInt.h and ConditionalMember (a member that exists only when the condition holds; always present here)
typedef uint16_t __attribute__((may_alias)) uint16a;
typedef uint32_t __attribute__((may_alias)) uint32a;
typedef uint64_t __attribute__((may_alias)) uint64a;
template<bool, class T> using ConditionalMember = T;

inline void assume(bool cond) { if(!cond) __builtin_unreachable(); }
