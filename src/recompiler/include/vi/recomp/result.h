#pragma once
// Error-carrying result type used by every vi_recomp parser / analysis entry point.
// Malformed input is always reported through Result<T> (never through crashes or exceptions).
#include <cstdint>
#include <expected>
#include <string>
#include <utility>

namespace vi::recomp {

struct Error {
  std::string message;
  uint64_t offset = 0;  // file offset or virtual address the error refers to (0 if not applicable)
};

template <class T>
using Result = std::expected<T, Error>;

inline std::unexpected<Error> make_error(std::string message, uint64_t offset = 0) {
  return std::unexpected(Error{std::move(message), offset});
}

}  // namespace vi::recomp
