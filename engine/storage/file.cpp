#include "engine/storage/file.hpp"

#include "engine/common/utf8.hpp"

#include <cstdio>
#include <filesystem>
#include <format>
#include <memory>
#include <system_error>
#include <vector>

namespace quarry::storage {

Result<std::string> read_file(const std::string& path) {
    const auto problem = [&](const std::string& reason) {
        return fail(ErrorCode::file, std::format("{} cannot be read: {}", path, reason));
    };
    if (utf8::find_invalid(path) != path.size())
        return problem("the name is not UTF-8");
    const std::filesystem::path name(std::u8string(path.begin(), path.end()));
    std::error_code error;
    if (!std::filesystem::exists(name, error))
        return problem("there is no such file");
    if (std::filesystem::is_directory(name, error))
        return problem("it is a folder");
#ifdef _WIN32
    std::FILE* opened = nullptr;
    if (_wfopen_s(&opened, name.c_str(), L"rb") != 0)
        opened = nullptr;
#else
    std::FILE* const opened = std::fopen(name.c_str(), "rb");
#endif
    if (opened == nullptr)
        return problem("the system does not open it");
    const auto close = [](std::FILE* file) { static_cast<void>(std::fclose(file)); };
    const std::unique_ptr<std::FILE, decltype(close)> file(opened, close);
    std::string content;
    static constexpr std::size_t block = std::size_t{1} << 20U;
    std::vector<char> buffer(block);
    std::size_t count = 0;
    do {
        count = std::fread(buffer.data(), 1, block, file.get());
        content.append(buffer.data(), count);
    } while (count == block);
    if (std::ferror(file.get()) != 0)
        return problem("the system stopped with an error");
    return content;
}

} // namespace quarry::storage
