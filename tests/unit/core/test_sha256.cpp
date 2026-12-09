// vi::sha256 (Windows CNG): FIPS 180-2 example vectors, streaming == one-shot, file hashing.
#include <windows.h>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "vi/core/sha256.h"
#include "vi/core/test.h"

// FIPS 180-2, Appendix B (SHA-256 examples) plus the empty message.
VI_TEST(sha256_fips_180_2_vectors) {
  VI_CHECK_EQ(vi::sha256_hex(std::string_view("abc")),
              std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
  VI_CHECK_EQ(vi::sha256_hex(std::string_view("")),
              std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
  VI_CHECK_EQ(vi::sha256_hex(std::string_view("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")),
              std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
  const std::string million(1000000, 'a');  // > 64 KiB: exercises the internal chunking
  VI_CHECK_EQ(vi::sha256_hex(million), std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}

VI_TEST(sha256_streaming_equals_one_shot) {
  std::string data(3 * vi::kSha256BlockBytes + 12345, '\0');
  uint32_t x = 0x12345678u;
  for (char& c : data) {
    x = x * 1664525u + 1013904223u;  // deterministic LCG fill
    c = static_cast<char>(x >> 24);
  }
  const std::string one = vi::sha256_hex(data);
  VI_CHECK_EQ(one.size(), size_t{64});
  vi::Sha256 h;
  VI_REQUIRE(h.ok());
  size_t off = 0;
  for (size_t piece : {size_t{1}, size_t{63}, size_t{64}, vi::kSha256BlockBytes + 1, size_t{100000}}) {
    VI_CHECK(h.update(std::string_view(data).substr(off, piece)));
    off += piece;
  }
  VI_CHECK(h.update(std::string_view(data).substr(off)));
  VI_CHECK_EQ(h.finish_hex(), one);
  VI_CHECK(h.finish_hex().empty());  // spent
  VI_CHECK(!h.update(std::string_view("x")));
}

VI_TEST(sha256_file) {
  wchar_t tmp[MAX_PATH + 1] = {};
  VI_REQUIRE(GetTempPathW(MAX_PATH + 1, tmp) != 0);
  const std::filesystem::path dir =
      std::filesystem::path(tmp) / (L"vi_test_sha256_" + std::to_wstring(GetCurrentProcessId()));
  std::filesystem::create_directories(dir);
  const std::filesystem::path f = dir / L"blob.bin";
  std::string data(2 * vi::kSha256BlockBytes + 123, 'q');
  data[7] = '\0';
  {
    std::ofstream o(f, std::ios::binary);
    o.write(data.data(), static_cast<std::streamsize>(data.size()));
  }
  auto r = vi::sha256_file(f);
  VI_REQUIRE(r.has_value());
  VI_CHECK_EQ(*r, vi::sha256_hex(data));
  auto missing = vi::sha256_file(dir / L"missing.bin");
  VI_CHECK(!missing.has_value());
  if (!missing) VI_CHECK_EQ(missing.error().code, static_cast<uint32_t>(ERROR_FILE_NOT_FOUND));
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}
