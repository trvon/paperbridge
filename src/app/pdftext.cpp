#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <utf8proc.h>
#include <paperbridge/app/pdf.hpp>

// The part of the zpdf C API that is used here.
extern "C" {
struct ZpdfDocument;
ZpdfDocument* zpdf_open_memory(const std::uint8_t* data, std::size_t size);
void zpdf_close(ZpdfDocument* document);
bool zpdf_is_locked(ZpdfDocument* document);
int zpdf_page_count(ZpdfDocument* document);
void zpdf_set_page_decompress_limit(ZpdfDocument* document, std::size_t limit);
std::uint8_t* zpdf_extract_page(ZpdfDocument* document, int page, std::size_t* size);
void zpdf_free_buffer(std::uint8_t* text, std::size_t size);
}

namespace paperbridge {
namespace {
bool lower(char c) {
    return c >= 'a' && c <= 'z';
}

struct ZpdfBuffer {
    std::uint8_t* data = nullptr;
    std::size_t size = 0;
    ZpdfBuffer(std::uint8_t* ptr, std::size_t len) noexcept : data(ptr), size(len) {}
    ZpdfBuffer(const ZpdfBuffer&) = delete;
    ZpdfBuffer& operator=(const ZpdfBuffer&) = delete;
    ~ZpdfBuffer() {
        if (data)
            zpdf_free_buffer(data, size);
    }
};

// Joins words split at a line end, as pdftotext does. Fonts without a text mapping give control
// characters, and a form feed among them would count as a page. They can also give a byte that is
// not UTF-8, which must not cost the whole document.
void cleanInto(std::string_view text, std::string& out) {
    out.clear();
    if (out.capacity() < text.size())
        out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (static_cast<unsigned char>(c) >= 0x80) {
            utf8proc_int32_t code = 0;
            const auto size =
                utf8proc_iterate(reinterpret_cast<const utf8proc_uint8_t*>(text.data() + i),
                                 static_cast<utf8proc_ssize_t>(text.size() - i), &code);
            if (size > 0) {
                out.append(text.data() + i, static_cast<std::size_t>(size));
                i += static_cast<std::size_t>(size) - 1;
            } else {
                out += ' ';
            }
            continue;
        }
        if (c == '-' && i > 0 && i + 2 < text.size() && text[i + 1] == '\n' && lower(text[i - 1]) &&
            lower(text[i + 2]))
            ++i;
        else
            out += static_cast<unsigned char>(c) < 32 && c != '\n' ? ' ' : c;
    }
}

bool readStdin(std::string& bytes) {
    constexpr std::size_t kMaxBytes = 64 * 1024 * 1024;
    std::array<char, 65536> chunk;
    for (;;) {
        const auto got = std::fread(chunk.data(), 1, chunk.size(), stdin);
        if (got > 0) {
            if (bytes.size() + got > kMaxBytes)
                return false;
            bytes.append(chunk.data(), got);
        }
        if (got < chunk.size())
            return !std::ferror(stdin);
    }
}
} // namespace

int writePdfText() {
    std::string bytes;
    if (!readStdin(bytes))
        return 1;
    const std::unique_ptr<ZpdfDocument, decltype(&zpdf_close)> document(
        zpdf_open_memory(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()),
        zpdf_close);
    if (!document)
        return 1;
    if (zpdf_is_locked(document.get()))
        return kPdfEncrypted;
    zpdf_set_page_decompress_limit(document.get(), 64 * 1024 * 1024);
    const int pages = zpdf_page_count(document.get());
    std::string scratch;
    for (int page = 0; page < pages; ++page) {
        std::size_t size = 0;
        if (auto* text = zpdf_extract_page(document.get(), page, &size)) {
            ZpdfBuffer owned(text, size);
            cleanInto({reinterpret_cast<const char*>(owned.data), owned.size}, scratch);
            if (!scratch.empty() &&
                std::fwrite(scratch.data(), 1, scratch.size(), stdout) != scratch.size())
                return 1;
        }
        // Quotes use form feeds for page numbers, so an empty page needs one too.
        if (std::fputc('\f', stdout) == EOF)
            return 1;
    }
    return std::fflush(stdout) == 0 ? 0 : 1;
}
} // namespace paperbridge
