#include "../src/flac_cuesheet_update_json.h"

#include <iostream>
#include <string>

namespace {

int g_failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        ++g_failures;
        std::cerr << "FAILED: " << message << '\n';
    }
}

void test_valid_cuesheet_text_and_escaped_newlines() {
    std::string text;
    craybridge::api::FlacCuesheetUpdateJsonError error{};
    const bool parsed = craybridge::api::parse_flac_cuesheet_update_json(
        R"({"cuesheetText":"FILE \"album.flac\" WAVE\nTRACK 01 AUDIO\nINDEX 01 00:00:00\n"})",
        text, error);
    expect(parsed, "valid cuesheetText JSON must parse");
    expect(text.find("TRACK 01 AUDIO\n") != std::string::npos,
           "escaped newlines must decode to CUE line breaks");
    expect(error == craybridge::api::FlacCuesheetUpdateJsonError::None,
           "successful CUESHEET request parse must clear error");
}

void test_empty_object_reports_missing_cuesheet() {
    std::string text;
    craybridge::api::FlacCuesheetUpdateJsonError error{};
    const bool parsed = craybridge::api::parse_flac_cuesheet_update_json(
        "{}", text, error);
    expect(!parsed, "empty CUESHEET request must fail");
    expect(error == craybridge::api::FlacCuesheetUpdateJsonError::MissingCuesheetText,
           "empty object must report missing cuesheetText");
}

void test_extra_fields_are_rejected() {
    std::string text;
    craybridge::api::FlacCuesheetUpdateJsonError error{};
    const bool parsed = craybridge::api::parse_flac_cuesheet_update_json(
        R"({"cuesheetText":"FILE \"a.flac\" WAVE","path":"C:\\Music\\a.flac"})",
        text, error);
    expect(!parsed, "caller-supplied paths must not be accepted");
    expect(error == craybridge::api::FlacCuesheetUpdateJsonError::UnsupportedField,
           "extra JSON properties must be rejected");
}

void test_invalid_utf8_and_nul_are_rejected() {
    std::string text;
    craybridge::api::FlacCuesheetUpdateJsonError error{};
    const std::string invalid_utf8 =
        std::string("{\"cuesheetText\":\"") + char(0xff) + "\"}";
    expect(!craybridge::api::parse_flac_cuesheet_update_json(
               invalid_utf8, text, error),
           "invalid UTF-8 CUESHEET data must be rejected");

    const bool nul = craybridge::api::parse_flac_cuesheet_update_json(
        R"({"cuesheetText":"FILE \"a.flac\" WAVE\u0000"})",
        text, error);
    expect(!nul, "embedded NUL in CUESHEET text must be rejected");
}

void test_unsupported_json_escape_is_rejected() {
    std::string text;
    craybridge::api::FlacCuesheetUpdateJsonError error{};
    const bool parsed = craybridge::api::parse_flac_cuesheet_update_json(
        R"({"cuesheetText":"TRACK 01\q"})", text, error);
    expect(!parsed, "unknown JSON escapes must be rejected");
    expect(error == craybridge::api::FlacCuesheetUpdateJsonError::InvalidJson,
           "unknown escape must report invalid JSON");
}

} // namespace

int run_flac_cuesheet_update_json_tests() {
    test_valid_cuesheet_text_and_escaped_newlines();
    test_empty_object_reports_missing_cuesheet();
    test_extra_fields_are_rejected();
    test_invalid_utf8_and_nul_are_rejected();
    test_unsupported_json_escape_is_rejected();

    if (g_failures != 0) {
        std::cerr << g_failures << " FLAC CUESHEET update JSON test(s) failed.\n";
        return 1;
    }
    std::cout << "All FLAC CUESHEET update JSON tests passed.\n";
    return 0;
}
