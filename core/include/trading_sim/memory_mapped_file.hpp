#pragma once

#include <cstddef>     // std::byte, std::size_t
#include <filesystem>  // std::filesystem::path
#include <span>        // std::span — the whole-file view we hand out

// A read-only memory mapping of a whole file. Move-only: a copy would unmap the same memory twice.
//
// The platform code is in the .cpp so that <windows.h> and its macros stay out of every other file.
//
// The file must not shrink while mapped. Touching pages that no longer exist ends the process instead
// of returning an error.
namespace trading_sim {

class MemoryMappedFile {
public:
    // Throws std::runtime_error on failure. An empty file is valid and gives an empty view.
    explicit MemoryMappedFile(const std::filesystem::path& path);
    ~MemoryMappedFile();

    MemoryMappedFile(MemoryMappedFile&& other) noexcept;
    MemoryMappedFile& operator=(MemoryMappedFile&& other) noexcept;
    MemoryMappedFile(const MemoryMappedFile&) = delete;
    MemoryMappedFile& operator=(const MemoryMappedFile&) = delete;

    // Valid until this object is destroyed or moved from.
    [[nodiscard]] std::span<const std::byte> bytes() const noexcept {
        return {data_, size_};
    }
    [[nodiscard]] std::size_t size() const noexcept { return size_; }

private:
    // Safe to call twice.
    void release_() noexcept;

    const std::byte* data_ = nullptr;  // start of the mapped view (nullptr == empty)
    std::size_t      size_ = 0;        // mapped length in bytes
};

}  // namespace trading_sim
