#pragma once

// A value or an error, for the library's fallible calls. A small stand-in for
// std::expected (C++23), so the library does not depend on the standard
// library's version of it. The interface is the subset the library uses:
// has_value, value, error, operator bool, operator*, operator->, value_or, and
// unexpected.

#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>
#include <variant>

namespace rwz {

template <class E>
class unexpected {
public:
	constexpr explicit unexpected(E error) : error_(std::move(error)) {}
	constexpr const E& error() const& noexcept
	{
		return error_;
	}
	constexpr E& error() & noexcept
	{
		return error_;
	}
	constexpr E&& error() && noexcept
	{
		return std::move(error_);
	}

private:
	E error_;
};

template <class E>
unexpected(E) -> unexpected<E>;

namespace detail {
struct empty_value {};
} // namespace detail

// MSVC reports C4625/C4626 for the copy operations of a result of a move-only
// type: they exist, and are deleted, as they must be (the element cannot be
// copied). Nothing copies them, so the warnings are suppressed for this class.
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4625 4626)
#endif
template <class T, class E>
class expected {
	using storage_type = std::conditional_t<std::is_void_v<T>, detail::empty_value, T>;

public:
	using value_type = T;
	using error_type = E;

	// A void result is a success by default: `return {};`.
	template <class U = T, std::enable_if_t<std::is_void_v<U>, int> = 0>
	constexpr expected() : data_(std::in_place_index<0>)
	{}

	template <class U = T,
	          std::enable_if_t<!std::is_void_v<U> && std::is_constructible_v<T, U&&>, int> = 0>
	constexpr expected(U&& value)
	        : data_(std::in_place_index<0>, std::forward<U>(value))
	{}

	template <class G, std::enable_if_t<std::is_constructible_v<E, G&&>, int> = 0>
	constexpr expected(unexpected<G> error)
	        : data_(std::in_place_index<1>, std::move(error).error())
	{}

	// Copies follow the element type: a move-only T makes the expected
	// move-only. The copy operations are constrained, so they are absent
	// (not declared as deleted) when T cannot be copied, which MSVC reports
	// as C4625/C4626.
	expected(const expected&)
	        requires std::is_copy_constructible_v<storage_type> &&
		                 std::is_copy_constructible_v<E>
	= default;
	expected(expected&&) = default;
	expected& operator=(const expected&)
	        requires std::is_copy_assignable_v<storage_type> && std::is_copy_assignable_v<E>
	= default;
	expected& operator=(expected&&) = default;

	[[nodiscard]] constexpr bool has_value() const noexcept
	{
		return data_.index() == 0;
	}
	constexpr explicit operator bool() const noexcept
	{
		return has_value();
	}

	constexpr storage_type& value() &
	{
		return std::get<0>(data_);
	}
	constexpr const storage_type& value() const&
	{
		return std::get<0>(data_);
	}
	constexpr storage_type&& value() &&
	{
		return std::get<0>(std::move(data_));
	}

	constexpr E& error() &
	{
		return std::get<1>(data_);
	}
	constexpr const E& error() const&
	{
		return std::get<1>(data_);
	}
	constexpr E&& error() &&
	{
		return std::get<1>(std::move(data_));
	}

	constexpr storage_type& operator*() &
	{
		return std::get<0>(data_);
	}
	constexpr const storage_type& operator*() const&
	{
		return std::get<0>(data_);
	}
	constexpr storage_type* operator->()
	{
		return std::addressof(std::get<0>(data_));
	}
	constexpr const storage_type* operator->() const
	{
		return std::addressof(std::get<0>(data_));
	}

	template <class U>
	constexpr T value_or(U&& fallback) const&
	{
		return has_value() ? std::get<0>(data_)
		                   : static_cast<T>(std::forward<U>(fallback));
	}

private:
	std::variant<storage_type, E> data_;
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

} // namespace rwz
