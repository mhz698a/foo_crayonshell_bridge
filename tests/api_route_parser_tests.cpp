#include "../src/api_route_parser.h"

#include <iostream>
#include <string>
#include <string_view>

namespace {

int g_failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        ++g_failures;
        std::cerr << "FAILED: " << message << '\n';
    }
}

void test_playlist_timestamp_routes() {
    craybridge::api::PlaylistTimestampRoute route{};
    expect(craybridge::api::parse_playlist_timestamp_route(
               "/api/v1/playlists/0/items/0/timestamps", route),
           "canonical playlist timestamp route must parse");
    expect(route.playlist_index == 0 && route.item_index == 0,
           "playlist route indices must be retained");

    const std::string_view invalid[] = {
        "/api/v1/playlists/0/items/0/timestamps?x=1",
        "/api/v1/playlists/-1/items/0/timestamps",
        "/api/v1/playlists/0/items/0/timestamps/extra"
    };
    for (const auto value : invalid) {
        expect(!craybridge::api::parse_playlist_timestamp_route(value, route),
               "noncanonical playlist timestamp route must fail");
    }
}

void test_playlist_volume_routes() {
    craybridge::api::PlaylistTimestampRoute route{};
    expect(craybridge::api::parse_playlist_volume_route(
               "/api/v1/playlists/3/items/12/volume", route),
           "canonical playlist volume route must parse");
    expect(route.playlist_index == 3 && route.item_index == 12,
           "volume route indices must be retained");

    const std::string_view invalid[] = {
        "/api/v1/playlists/3/items/12/volume?x=1",
        "/api/v1/playlists/-1/items/12/volume",
        "/api/v1/playlists/3/items/-1/volume",
        "/api/v1/playlists/3/items/12/volume/extra",
        "/api/v1/playlists/3/items/12/timestamps",
        "/api/v1/playlists/3/items/999999999999999999999999/volume"
    };
    for (const auto value : invalid) {
        expect(!craybridge::api::parse_playlist_volume_route(value, route),
               "noncanonical volume route must fail");
    }
}

void test_filesystem_volume_route() {
    std::string path;
    expect(craybridge::api::parse_filesystem_volume_route(
               "/api/v1/filesystem/volume?path=E%3A%5C%5CExclude%5C%5Cl_reallydeleted",
               path),
           "configured recycle directory volume route must parse");
    expect(path == "E:\\Exclude\\l_reallydeleted",
           "filesystem volume route must decode the configured Windows path");

    const std::string_view invalid[] = {
        "/api/v1/filesystem/volume",
        "/api/v1/filesystem/volume?path=",
        "/api/v1/filesystem/volume?path=relative",
        "/api/v1/filesystem/volume?path=E%3A",
        "/api/v1/filesystem/volume?path=E%3A%5CFolder&other=1",
        "/api/v1/filesystem/volume?path=E%3A%5C%ZZ",
        "/api/v1/filesystem/volume?path=E%3A%5CFolder%00"
    };
    for (const auto value : invalid) {
        expect(!craybridge::api::parse_filesystem_volume_route(value, path),
               "invalid filesystem volume route must fail");
    }
}

void test_playlist_chapter_routes() {
    craybridge::api::PlaylistTimestampRoute route{};
    expect(craybridge::api::parse_playlist_chapters_route(
               "/api/v1/playlists/5/items/17/chapters", route),
           "canonical playlist chapter route must parse");
    expect(route.playlist_index == 5 && route.item_index == 17,
           "chapter route indices must be retained");

    const std::string_view invalid[] = {
        "/api/v1/playlists/5/items/17/chapters?x=1",
        "/api/v1/playlists/-1/items/17/chapters",
        "/api/v1/playlists/5/items/-1/chapters",
        "/api/v1/playlists/5/items/17/chapters/extra",
        "/api/v1/playlists/5/items/17/timestamps",
        "/api/v1/playlists/5/items/999999999999999999999999/chapters"
    };
    for (const auto value : invalid) {
        expect(!craybridge::api::parse_playlist_chapters_route(value, route),
               "noncanonical playlist chapter route must fail");
    }
}


void test_playlist_flac_cuesheet_routes() {
    craybridge::api::PlaylistTimestampRoute route{};
    expect(craybridge::api::parse_playlist_flac_cuesheet_route(
               "/api/v1/playlists/2/items/41/flac-cuesheet", route),
           "canonical FLAC CUESHEET route must parse");
    expect(route.playlist_index == 2 && route.item_index == 41,
           "FLAC CUESHEET route must retain the playlist coordinates");

    const std::string_view invalid[] = {
        "/api/v1/playlists/2/items/41/flac-cuesheet?x=1",
        "/api/v1/playlists/-1/items/41/flac-cuesheet",
        "/api/v1/playlists/2/items/-1/flac-cuesheet",
        "/api/v1/playlists/2/items/41/flac-cuesheet/extra",
        "/api/v1/playlists/2/items/41/chapters",
        "/api/v1/playlists/18446744073709551616/items/41/flac-cuesheet"
    };
    for (const auto value : invalid) {
        expect(!craybridge::api::parse_playlist_flac_cuesheet_route(value, route),
               "malformed FLAC CUESHEET route must fail");
    }
}

void test_job_routes() {
    std::string_view id;
    expect(craybridge::api::parse_timestamp_job_route(
               "/api/v1/jobs/0123456789abcdef0123456789abcdef", id),
           "32-character lowercase hex job route must parse");
    expect(id == "0123456789abcdef0123456789abcdef",
           "job identifier must be retained");

    const std::string_view invalid[] = {
        "/api/v1/jobs/",
        "/api/v1/jobs/0123456789abcdef",
        "/api/v1/jobs/0123456789ABCDEF0123456789ABCDEF",
        "/api/v1/jobs/0123456789abcdef0123456789abcdef/extra",
        "/api/v1/jobs/0123456789abcdef0123456789abcdeg",
        "/api/v1/jobs/0123456789abcdef0123456789abcdef?x=1"
    };
    for (const auto value : invalid) {
        expect(!craybridge::api::parse_timestamp_job_route(value, id),
               "invalid job identifier route must fail");
    }
}


void test_media_tool_routes() {
    using craybridge::tools::ToolId;
    ToolId tool = ToolId::Metaflac;
    expect(craybridge::api::parse_tool_verification_route(
               "/api/v1/tools/metaflac/verify", tool),
           "canonical metaflac verification route must parse");
    expect(tool == ToolId::Metaflac,
           "tool verification route must retain its allowlisted tool ID");
    expect(craybridge::api::parse_tool_verification_route(
               "/api/v1/tools/mkvextract/verify", tool) &&
               tool == ToolId::MkvExtract,
           "mkvextract verification route must parse");
    expect(craybridge::api::parse_tool_verification_route(
               "/api/v1/tools/mkvpropedit/verify", tool) &&
               tool == ToolId::MkvPropEdit,
           "mkvpropedit verification route must parse");
    expect(craybridge::api::parse_tool_verification_route(
               "/api/v1/tools/mp4box/verify", tool) &&
               tool == ToolId::Mp4Box,
           "mp4box verification route must parse");

    expect(!craybridge::api::parse_tool_verification_route(
               "/api/v1/tools/powershell/verify", tool),
           "unlisted tool route must be rejected");
    expect(!craybridge::api::parse_tool_verification_route(
               "/api/v1/tools/metaflac/verify?x=1", tool),
           "tool verification route must reject query strings");
    expect(!craybridge::api::parse_tool_verification_route(
               "/api/v1/tools/metaflac/verify/extra", tool),
           "tool verification route must reject extra path segments");

    std::string_view id;
    expect(craybridge::api::parse_media_tool_job_route(
               "/api/v1/process-jobs/0123456789abcdef0123456789abcdef", id),
           "canonical media process job route must parse");
    expect(id == "0123456789abcdef0123456789abcdef",
           "media process job route must retain the job ID");

    const std::string_view invalid[] = {
        "/api/v1/process-jobs/",
        "/api/v1/process-jobs/0123456789abcdef",
        "/api/v1/process-jobs/0123456789ABCDEF0123456789ABCDEF",
        "/api/v1/process-jobs/0123456789abcdef0123456789abcdef/extra",
        "/api/v1/process-jobs/0123456789abcdef0123456789abcdef?x=1"
    };
    for (const auto value : invalid) {
        expect(!craybridge::api::parse_media_tool_job_route(value, id),
               "invalid media process job route must fail");
    }
}

} // namespace

int run_api_route_parser_tests() {
    test_playlist_timestamp_routes();
    test_playlist_volume_routes();
    test_filesystem_volume_route();
    test_playlist_chapter_routes();
    test_playlist_flac_cuesheet_routes();
    test_job_routes();
    test_media_tool_routes();

    if (g_failures != 0) {
        std::cerr << g_failures << " API route test(s) failed.\n";
        return 1;
    }

    std::cout << "All API route tests passed.\n";
    return 0;
}
