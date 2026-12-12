#include "tool_verification_json.h"

#include <Windows.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace craybridge::api {
namespace {

class Reader final {
public:
    explicit Reader(std::string_view input) : input_(input) {}

    bool parse(std::wstring& output, ToolVerificationJsonError& error) {
        skip_space();
        if (!consume('{')) return fail(error, ToolVerificationJsonError::InvalidJson);

        skip_space();
        if (consume('}')) {
            return fail(error, ToolVerificationJsonError::MissingExecutablePath);
        }
        if (!consume('"')) return fail(error, ToolVerificationJsonError::InvalidJson);
        std::string key;
        if (!read_string_after_open(key)) {
            return fail(error, ToolVerificationJsonError::InvalidJson);
        }
        if (key != "executablePath") {
            return fail(error, ToolVerificationJsonError::UnsupportedField);
        }

        skip_space();
        if (!consume(':')) return fail(error, ToolVerificationJsonError::InvalidJson);
        skip_space();
        if (!consume('"')) return fail(error, ToolVerificationJsonError::InvalidJson);

        std::string utf8_path;
        if (!read_string_after_open(utf8_path)) {
            return fail(error, ToolVerificationJsonError::InvalidJson);
        }

        skip_space();
        if (!consume('}')) {
            return fail(error, ToolVerificationJsonError::UnsupportedField);
        }
        skip_space();
        if (position_ != input_.size()) {
            return fail(error, ToolVerificationJsonError::InvalidJson);
        }
        if (utf8_path.empty() || utf8_path.size() > 32760 * 4) {
            return fail(error, ToolVerificationJsonError::InvalidExecutablePath);
        }

        const int required = ::MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, utf8_path.data(),
            static_cast<int>(utf8_path.size()), nullptr, 0);
        if (required <= 0 || required > 32760) {
            return fail(error, ToolVerificationJsonError::InvalidExecutablePath);
        }

        try {
            output.resize(static_cast<std::size_t>(required));
        } catch (...) {
            return fail(error, ToolVerificationJsonError::InvalidExecutablePath);
        }

        const int converted = ::MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, utf8_path.data(),
            static_cast<int>(utf8_path.size()), output.data(), required);
        if (converted != required || output.empty()) {
            output.clear();
            return fail(error, ToolVerificationJsonError::InvalidExecutablePath);
        }
        for (const wchar_t ch : output) {
            if (ch == L'\\0' || ch < 0x20 || ch == 0x7f) {
                output.clear();
                return fail(error, ToolVerificationJsonError::InvalidExecutablePath);
            }
        }

        error = ToolVerificationJsonError::None;
        return true;
    }

private:
    static bool fail(
        ToolVerificationJsonError& error,
        ToolVerificationJsonError value) noexcept {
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

bool parse_tool_verification_json(
    std::string_view json,
    std::wstring& executable_path,
    ToolVerificationJsonError& error) noexcept {
    executable_path.clear();
    error = ToolVerificationJsonError::InvalidJson;
    try {
        Reader reader(json);
        return reader.parse(executable_path, error);
    } catch (...) {
        executable_path.clear();
        error = ToolVerificationJsonError::InvalidJson;
        return false;
    }
}

} // namespace craybridge::api
