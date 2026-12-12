#include "flac_cuesheet_update_json.h"

#include <Windows.h>

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

namespace craybridge::api {
namespace {

constexpr std::size_t kMaximumCuesheetTextBytes = 16 * 1024;

class Reader final {
public:
    explicit Reader(std::string_view input) : input_(input) {}

    bool parse(std::string& output, FlacCuesheetUpdateJsonError& error) {
        skip_space();
        if (!consume('{')) return fail(error, FlacCuesheetUpdateJsonError::InvalidJson);

        skip_space();
        if (consume('}')) {
            return fail(error, FlacCuesheetUpdateJsonError::MissingCuesheetText);
        }
        if (!consume('"')) return fail(error, FlacCuesheetUpdateJsonError::InvalidJson);

        std::string key;
        if (!read_string_after_open(key)) {
            return fail(error, FlacCuesheetUpdateJsonError::InvalidJson);
        }
        if (key != "cuesheetText") {
            return fail(error, FlacCuesheetUpdateJsonError::UnsupportedField);
        }

        skip_space();
        if (!consume(':')) return fail(error, FlacCuesheetUpdateJsonError::InvalidJson);
        skip_space();
        if (!consume('"')) return fail(error, FlacCuesheetUpdateJsonError::InvalidJson);
        if (!read_string_after_open(output)) {
            return fail(error, FlacCuesheetUpdateJsonError::InvalidJson);
        }

        skip_space();
        if (!consume('}')) {
            return fail(error, FlacCuesheetUpdateJsonError::UnsupportedField);
        }
        skip_space();
        if (position_ != input_.size()) {
            return fail(error, FlacCuesheetUpdateJsonError::InvalidJson);
        }

        if (output.empty() || output.size() > kMaximumCuesheetTextBytes ||
            output.find('\0') != std::string::npos ||
            output.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
            output.clear();
            return fail(error, FlacCuesheetUpdateJsonError::InvalidCuesheetText);
        }
        if (::MultiByteToWideChar(
                CP_UTF8, MB_ERR_INVALID_CHARS, output.data(),
                static_cast<int>(output.size()), nullptr, 0) <= 0) {
            output.clear();
            return fail(error, FlacCuesheetUpdateJsonError::InvalidCuesheetText);
        }

        error = FlacCuesheetUpdateJsonError::None;
        return true;
    }

private:
    static bool fail(
        FlacCuesheetUpdateJsonError& error,
        FlacCuesheetUpdateJsonError value) noexcept {
        error = value;
        return false;
    }

    void skip_space() noexcept {
        while (position_ < input_.size() &&
               (input_[position_] == ' ' || input_[position_] == '\t' ||
                input_[position_] == '\r' || input_[position_] == '\n')) {
            ++position_;
        }
    }

    bool consume(char expected) noexcept {
        if (position_ >= input_.size() || input_[position_] != expected) {
            return false;
        }
        ++position_;
        return true;
    }

    bool read_hex_quad(std::uint16_t& output) noexcept {
        if (position_ + 4 > input_.size()) return false;
        std::uint16_t value = 0;
        for (int i = 0; i < 4; ++i) {
            const char ch = input_[position_++];
            std::uint16_t digit = 0;
            if (ch >= '0' && ch <= '9') digit = static_cast<std::uint16_t>(ch - '0');
            else if (ch >= 'a' && ch <= 'f') digit = static_cast<std::uint16_t>(ch - 'a' + 10);
            else if (ch >= 'A' && ch <= 'F') digit = static_cast<std::uint16_t>(ch - 'A' + 10);
            else return false;
            value = static_cast<std::uint16_t>((value << 4) | digit);
        }
        output = value;
        return true;
    }

    static void append_utf8(std::string& output, std::uint32_t codepoint) {
        if (codepoint <= 0x7f) {
            output.push_back(static_cast<char>(codepoint));
        } else if (codepoint <= 0x7ff) {
            output.push_back(static_cast<char>(0xc0 | (codepoint >> 6)));
            output.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
        } else if (codepoint <= 0xffff) {
            output.push_back(static_cast<char>(0xe0 | (codepoint >> 12)));
            output.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
            output.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
        } else {
            output.push_back(static_cast<char>(0xf0 | (codepoint >> 18)));
            output.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3f)));
            output.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
            output.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
        }
    }

    bool read_string_after_open(std::string& output) {
        output.clear();
        while (position_ < input_.size()) {
            const unsigned char ch = static_cast<unsigned char>(input_[position_++]);
            if (ch == '"') return true;
            if (ch < 0x20) return false;
            if (ch != '\\') {
                output.push_back(static_cast<char>(ch));
                continue;
            }

            if (position_ >= input_.size()) return false;
            const char escaped = input_[position_++];
            switch (escaped) {
            case '"': output.push_back('"'); break;
            case '\\': output.push_back('\\'); break;
            case '/': output.push_back('/'); break;
            case 'b': output.push_back('\b'); break;
            case 'f': output.push_back('\f'); break;
            case 'n': output.push_back('\n'); break;
            case 'r': output.push_back('\r'); break;
            case 't': output.push_back('\t'); break;
            case 'u': {
                std::uint16_t first = 0;
                if (!read_hex_quad(first)) return false;
                std::uint32_t codepoint = first;
                if (first >= 0xd800 && first <= 0xdbff) {
                    if (position_ + 2 > input_.size() ||
                        input_[position_] != '\\' ||
                        input_[position_ + 1] != 'u') {
                        return false;
                    }
                    position_ += 2;
                    std::uint16_t second = 0;
                    if (!read_hex_quad(second) ||
                        second < 0xdc00 || second > 0xdfff) {
                        return false;
                    }
                    codepoint = 0x10000 +
                        ((static_cast<std::uint32_t>(first) - 0xd800) << 10) +
                        (static_cast<std::uint32_t>(second) - 0xdc00);
                } else if (first >= 0xdc00 && first <= 0xdfff) {
                    return false;
                }
                append_utf8(output, codepoint);
                break;
            }
            default:
                return false;
            }
        }
        return false;
    }

    std::string_view input_;
    std::size_t position_ = 0;
};

} // namespace

bool parse_flac_cuesheet_update_json(
    std::string_view json,
    std::string& cuesheet_text,
    FlacCuesheetUpdateJsonError& error) noexcept {
    cuesheet_text.clear();
    error = FlacCuesheetUpdateJsonError::InvalidJson;
    try {
        Reader reader(json);
        return reader.parse(cuesheet_text, error);
    } catch (...) {
        cuesheet_text.clear();
        error = FlacCuesheetUpdateJsonError::InvalidJson;
        return false;
    }
}

} // namespace craybridge::api
