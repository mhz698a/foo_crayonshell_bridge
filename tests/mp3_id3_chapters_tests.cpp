#include "../src/mp3_id3_chapters.h"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;
int g_failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        ++g_failures;
        std::cerr << "FAILED: " << message << '\n';
    }
}

void append_u32_be(Bytes& output, std::uint32_t value) {
    output.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xffU));
    output.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xffU));
    output.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffU));
    output.push_back(static_cast<std::uint8_t>(value & 0xffU));
}

void append_synchsafe(Bytes& output, std::uint32_t value) {
    output.push_back(static_cast<std::uint8_t>((value >> 21U) & 0x7fU));
    output.push_back(static_cast<std::uint8_t>((value >> 14U) & 0x7fU));
    output.push_back(static_cast<std::uint8_t>((value >> 7U) & 0x7fU));
    output.push_back(static_cast<std::uint8_t>(value & 0x7fU));
}

void append_frame(Bytes& output, const char* id,
                  const Bytes& body, std::uint8_t version) {
    for (int i = 0; i < 4; ++i) output.push_back(static_cast<std::uint8_t>(id[i]));
    if (version == 4) append_synchsafe(output, static_cast<std::uint32_t>(body.size()));
    else append_u32_be(output, static_cast<std::uint32_t>(body.size()));
    output.push_back(0);
    output.push_back(0);
    output.insert(output.end(), body.begin(), body.end());
}

Bytes make_text_frame(const std::string& text, std::uint8_t version) {
    if (version == 4) {
        Bytes body{3};
        body.insert(body.end(), text.begin(), text.end());
        return body;
    }

    const int required = ::MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
        static_cast<int>(text.size()), nullptr, 0);
    if (required <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(required), L'\\0');
    if (::MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
            static_cast<int>(text.size()), wide.data(), required) <= 0) {
        return {};
    }

    Bytes body{1, 0xff, 0xfe};
    for (const wchar_t value : wide) {
        const auto unit = static_cast<std::uint16_t>(value);
        body.push_back(static_cast<std::uint8_t>(unit & 0xffU));
        body.push_back(static_cast<std::uint8_t>((unit >> 8U) & 0xffU));
    }
    return body;
}

Bytes make_chapter_frame(const std::string& element_id,
                         std::uint32_t start_ms,
                         std::uint32_t end_ms,
                         const std::string& title,
                         std::uint8_t version) {
    Bytes body(element_id.begin(), element_id.end());
    body.push_back(0);
    append_u32_be(body, start_ms);
    append_u32_be(body, end_ms);
    append_u32_be(body, 0xffffffffU);
    append_u32_be(body, 0xffffffffU);
    append_frame(body, "TIT2", make_text_frame(title, version), version);
    return body;
}

Bytes make_toc_frame(std::uint8_t version) {
    Bytes body{'r', 'o', 'o', 't', 0};
    body.push_back(0x03); // Top-level and ordered.
    body.push_back(2);
    body.insert(body.end(), {'c', 'h', '2', 0});
    body.insert(body.end(), {'c', 'h', '1', 0});
    append_frame(body, "TIT2", make_text_frame("Contents", version), version);
    return body;
}

Bytes make_tag(std::uint8_t version, std::uint8_t flags,
               const Bytes& frames) {
    Bytes tag{'I', 'D', '3', version, 0, flags};
    append_synchsafe(tag, static_cast<std::uint32_t>(frames.size()));
    tag.insert(tag.end(), frames.begin(), frames.end());
    if (version == 4 && (flags & 0x10U) != 0) {
        tag.insert(tag.end(), {'3', 'D', 'I', version, 0, flags});
        append_synchsafe(tag, static_cast<std::uint32_t>(frames.size()));
    }
    return tag;
}

Bytes make_chapter_tag(std::uint8_t version, std::uint8_t tag_flags = 0) {
    Bytes frames;
    append_frame(frames, "CHAP",
        make_chapter_frame("ch1", 0, 60000, "Introducción", version), version);
    append_frame(frames, "CHAP",
        make_chapter_frame("ch2", 60000, 120000, "Capítulo dos", version), version);
    append_frame(frames, "CTOC", make_toc_frame(version), version);
    return make_tag(version, tag_flags, frames);
}

void test_id3v24_chapters_and_ordered_toc() {
    const auto result = craybridge::id3::parse_id3v2_tag(make_chapter_tag(4));
    expect(result.status == craybridge::id3::ChapterReadStatus::Success,
           "ID3v2.4 tag with CHAP frames must parse");
    expect(result.major_version == 4, "ID3v2.4 major version must be retained");
    expect(result.chapters.size() == 2, "both CHAP frames must be retained");
    expect(result.chapters[0].element_id == "ch1",
           "CHAP element IDs must be retained");
    expect(result.chapters[0].title == "Introducción",
           "UTF-8 TIT2 title must decode");
    expect(result.chapters[0].start_time_ms == 0
               && result.chapters[0].end_time_ms == 60000,
           "chapter times must remain exact milliseconds");
    expect(!result.chapters[0].start_offset_bytes.has_value()
               && !result.chapters[0].end_offset_bytes.has_value(),
           "0xFFFFFFFF offsets must be represented as unknown");
    expect(result.tables_of_contents.size() == 1,
           "CTOC table of contents must be retained");
    expect(result.tables_of_contents[0].top_level
               && result.tables_of_contents[0].ordered,
           "CTOC root and ordering flags must be retained");
    expect(result.tables_of_contents[0].child_element_ids.size() == 2
               && result.tables_of_contents[0].child_element_ids[0] == "ch2"
               && result.tables_of_contents[0].child_element_ids[1] == "ch1",
           "CTOC child order must be retained independently of CHAP frame order");
    expect(result.tables_of_contents[0].title == "Contents",
           "CTOC TIT2 title must decode");
}

void test_id3v24_footer_is_excluded_from_declared_tag_size() {
    auto tag = make_chapter_tag(4, 0x10);
    const auto result = craybridge::id3::parse_id3v2_tag(tag);
    expect(result.status == craybridge::id3::ChapterReadStatus::Success,
           "ID3v2.4 tag footer must be accepted outside declared tag size");
    expect(result.chapters.size() == 2,
           "chapters preceding a footer must remain readable");

    tag.back() ^= 0x01U;
    const auto malformed = craybridge::id3::parse_id3v2_tag(tag);
    expect(malformed.status == craybridge::id3::ChapterReadStatus::MalformedTag,
           "footer size bytes must match the tag header");
}

void test_id3v23_chapters() {
    const auto result = craybridge::id3::parse_id3v2_tag(make_chapter_tag(3));
    expect(result.status == craybridge::id3::ChapterReadStatus::Success,
           "ID3v2.3 tag with CHAP frames must parse");
    expect(result.major_version == 3, "ID3v2.3 major version must be retained");
    expect(result.chapters.size() == 2, "ID3v2.3 CHAP frames must be retained");
    expect(result.chapters[1].title == "Capítulo dos",
           "Latin-1 TIT2 title must be decoded to UTF-8");
}

void test_unknown_frames_are_skipped() {
    Bytes frames;
    append_frame(frames, "TXXX", make_text_frame("unrelated", 4), 4);
    append_frame(frames, "CHAP",
        make_chapter_frame("chapter", 1000, 9000, "Chapter", 4), 4);
    const auto result = craybridge::id3::parse_id3v2_tag(make_tag(4, 0, frames));
    expect(result.status == craybridge::id3::ChapterReadStatus::Success,
           "unknown ID3 frames must be skipped safely");
    expect(result.chapters.size() == 1,
           "known CHAP frame after an unknown frame must still be parsed");
}

void test_tag_without_chapters_is_distinguished() {
    Bytes frames;
    append_frame(frames, "TIT2", make_text_frame("Track title", 4), 4);
    const auto result = craybridge::id3::parse_id3v2_tag(make_tag(4, 0, frames));
    expect(result.status == craybridge::id3::ChapterReadStatus::NoChapterFrames,
           "valid ID3 tags without CHAP must not be reported as malformed");
}

void test_missing_tag_and_unsupported_versions() {
    const Bytes no_tag{'M', 'P', '3', 0, 1, 2, 3, 4, 5, 6};
    expect(craybridge::id3::parse_id3v2_tag(no_tag).status
               == craybridge::id3::ChapterReadStatus::NoId3v2Tag,
           "MP3 without a leading ID3v2 header must be reported as no tag");

    auto unsupported = make_tag(2, 0, {});
    expect(craybridge::id3::parse_id3v2_tag(unsupported).status
               == craybridge::id3::ChapterReadStatus::UnsupportedVersion,
           "ID3v2.2 must be reported as unsupported for CHAP/CTOC");
}

void test_reserved_tag_header_flags_are_rejected() {
    const auto result = craybridge::id3::parse_id3v2_tag(make_tag(4, 0x01, {}));
    expect(result.status == craybridge::id3::ChapterReadStatus::MalformedTag,
           "reserved ID3v2.4 header flag bits must be rejected");
}

void test_global_unsynchronisation_is_not_guessed() {
    const auto result = craybridge::id3::parse_id3v2_tag(make_tag(4, 0x80, {}));
    expect(result.status
               == craybridge::id3::ChapterReadStatus::UnsupportedUnsynchronisation,
           "global unsynchronisation must return an explicit unsupported status");
}

void test_malformed_chapter_and_frame_sizes_are_rejected() {
    Bytes frames;
    append_frame(frames, "CHAP", Bytes{'x', 0, 0, 0}, 4);
    auto malformed_chapter = craybridge::id3::parse_id3v2_tag(make_tag(4, 0, frames));
    expect(malformed_chapter.status
               == craybridge::id3::ChapterReadStatus::MalformedTag,
           "truncated CHAP payload must be rejected");

    Bytes invalid_frame;
    invalid_frame.insert(invalid_frame.end(), {'C', 'H', 'A', 'P'});
    append_synchsafe(invalid_frame, 1000);
    invalid_frame.push_back(0);
    invalid_frame.push_back(0);
    invalid_frame.push_back('x');
    auto malformed_size = craybridge::id3::parse_id3v2_tag(make_tag(4, 0, invalid_frame));
    expect(malformed_size.status
               == craybridge::id3::ChapterReadStatus::MalformedTag,
           "frame size beyond the ID3 tag boundary must be rejected");
}

} // namespace

int run_mp3_id3_chapters_tests() {
    test_id3v24_chapters_and_ordered_toc();
    test_id3v24_footer_is_excluded_from_declared_tag_size();
    test_id3v23_chapters();
    test_unknown_frames_are_skipped();
    test_tag_without_chapters_is_distinguished();
    test_missing_tag_and_unsupported_versions();
    test_global_unsynchronisation_is_not_guessed();
    test_reserved_tag_header_flags_are_rejected();
    test_malformed_chapter_and_frame_sizes_are_rejected();

    if (g_failures != 0) {
        std::cerr << g_failures << " MP3 ID3 chapter test(s) failed.\n";
        return 1;
    }
    std::cout << "All MP3 ID3 chapter tests passed.\n";
    return 0;
}
