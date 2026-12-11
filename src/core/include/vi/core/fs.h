#pragma once
// File-system helpers shared by the tools: known folders, the per-user data directory, crash-safe
// file replacement, bounded reads and a OneDrive heuristic.
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace vi::fs {

struct Error {
  uint32_t win32 = 0;  // GetLastError() value (0 when the failure is not a Win32 error)
  std::string message;
};

enum class KnownFolder { Documents, LocalAppData };

// SHGetKnownFolderPath(FOLDERID_Documents / FOLDERID_LocalAppData, KF_FLAG_DEFAULT); the returned buffer is
// released with CoTaskMemFree. Documents may be redirected (e.g. OneDrive Known Folder Move).
std::expected<std::filesystem::path, Error> known_folder(KnownFolder folder);

// Environment variable that overrides data_dir(). Tests ALWAYS set it to a temporary directory, so no test
// ever touches the real per-user data directory.
inline constexpr wchar_t kDataDirEnv[] = L"VI_DATA_DIR";

// %VI_DATA_DIR% when set and non-empty, otherwise <LocalAppData>/studious-palm-tree. The directory is NOT
// created. Throws std::runtime_error only if neither source is available (LocalAppData lookup failed).
std::filesystem::path data_dir();

// Crash-safe replacement of `target` with `bytes`:
//   1. write a temporary file in the SAME directory (<name>.vi-<pid>-<n>.tmp) opened with
//      FILE_FLAG_WRITE_THROUGH, then FlushFileBuffers;
//   2. ReplaceFileW(target, temp) if the target exists (keeps its ACLs, attributes, creation time),
//      otherwise MoveFileExW(temp, target, MOVEFILE_WRITE_THROUGH).
// A reader therefore sees either the old or the new content, never a mix. The parent directory must exist.
// While another process holds the target without delete sharing (ERROR_UNABLE_TO_REMOVE_REPLACED or
// ERROR_SHARING_VIOLATION), step 2 is retried for about 2 s; both files keep their names in between.
// On failure the temporary file is removed, except when it may hold the only copy of the data: after
// ERROR_UNABLE_TO_MOVE_REPLACEMENT_2 (the OS already moved the original aside), and after
// ERROR_UNABLE_TO_MOVE_REPLACEMENT when the follow-up rename also fails (the original is already gone).
// A crash between steps 1 and 2 can leave a stale <name>.vi-<pid>-<n>.tmp beside the target; it is never read.
std::expected<void, Error> atomic_write(const std::filesystem::path& target, std::span<const std::byte> bytes);
std::expected<void, Error> atomic_write(const std::filesystem::path& target, std::string_view bytes);

// Whole-file read. Fails with ERROR_FILE_TOO_LARGE when the file is larger than max_bytes.
std::expected<std::string, Error> read_file(const std::filesystem::path& path, size_t max_bytes = size_t{64} << 20);

// HEURISTIC: true when `path` lies at or under the folder named by the OneDrive, OneDriveConsumer or
// OneDriveCommercial environment variable (set by the OneDrive client for the signed-in user). Comparison is
// component-wise and case-insensitive on the lexically normalised absolute paths; links and junctions are
// not resolved, and a OneDrive root that is not exported through those variables is not detected.
bool is_under_onedrive(const std::filesystem::path& path);

}  // namespace vi::fs
