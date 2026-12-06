#pragma once

#include <string>
#include <string_view>

namespace vrctt::core {

// Extracts a `.tar.bz2` archive natively in-process using bundled libbz2 + POSIX/USTAR/GNU/PAX tar reader.
// Works on every stock Windows 10/11 system (unlike built-in Windows `tar.exe`, which lacks libbz2).
[[nodiscard]] bool extract_tar_bz2(std::string_view archive_path,
                                   std::string_view dest_dir,
                                   std::string*     err_out = nullptr);

// Dispatches `.tar.bz2` to `extract_tar_bz2()` and `.zip`/`.tar.gz`/`.tar` to Windows built-in `tar.exe`.
[[nodiscard]] bool extract_archive(std::string_view archive_path,
                                   std::string_view dest_dir,
                                   std::string*     err_out = nullptr);

} // namespace vrctt::core
