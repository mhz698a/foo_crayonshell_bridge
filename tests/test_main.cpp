#include <Windows.h>

#include <iostream>
#include <iterator>
#include <string_view>

int run_file_creation_time_tests();
int run_http_request_parser_tests();
int run_http_server_tests();
int run_api_route_parser_tests();
int run_timestamp_update_json_tests();
int run_timestamp_job_manager_tests();
int run_service_descriptor_tests();
int run_volume_identity_tests();
int run_mp3_id3_chapters_tests();
int run_tool_verification_json_tests();
int run_media_tool_process_tests();
int run_flac_cuesheet_metadata_tests();
int run_flac_cuesheet_update_json_tests();
int run_media_tool_job_manager_tests();

int wmain(int argc, wchar_t* argv[]) {

    if (argc >= 2 &&
        std::wstring_view(argv[1]) == L"--preserve-modtime") {
        if (argc == 6 &&
            std::wstring_view(argv[2]) == L"--dont-use-padding" &&
            std::wstring_view(argv[3]) == L"--remove" &&
            std::wstring_view(argv[4]) == L"--block-type=CUESHEET" &&
            std::wstring_view(argv[5]).ends_with(L".flac")) {
            return 0;
        }
        if (argc == 6 &&
            std::wstring_view(argv[2]) == L"--dont-use-padding" &&
            std::wstring_view(argv[3]) == L"--no-cued-seekpoints" &&
            std::wstring_view(argv[4]).starts_with(L"--import-cuesheet-from=") &&
            std::wstring_view(argv[5]).ends_with(L".flac")) {
            return 0;
        }
        return 91;
    }

    if (argc == 4 &&
        std::wstring_view(argv[1]) == L"--no-utf8-convert" &&
        std::wstring_view(argv[2]) == L"--export-cuesheet-to=-") {
        std::cout
            << "FILE \"fixture.flac\" WAVE\n"
            << "  TRACK 01 AUDIO\n"
            << "    TITLE \"Fixture Track\"\n"
            << "    INDEX 01 00:00:00\n";

        wchar_t outputText[16]{};
        const DWORD outputLength = ::GetEnvironmentVariableW(
            L"CRAYONSHELL_TEST_FLAC_CUESHEET_OUTPUT_BYTES",
            outputText,
            static_cast<DWORD>(std::size(outputText)));
        if (outputLength > 0 && outputLength < std::size(outputText)) {
            DWORD outputBytes = 0;
            bool valid = true;
            for (DWORD i = 0; i < outputLength; ++i) {
                if (outputText[i] < L'0' || outputText[i] > L'9') {
                    valid = false;
                    break;
                }
                outputBytes = outputBytes * 10 +
                    static_cast<DWORD>(outputText[i] - L'0');
                if (outputBytes > 65536) {
                    valid = false;
                    break;
                }
            }
            if (valid) {
                for (DWORD i = 0; i < outputBytes; ++i) {
                    std::cout.put('x');
                }
            }
        }
        return 0;
    }

    if (argc == 2 && std::wstring_view(argv[1]) == L"--version") {
        wchar_t delayText[16]{};
        const DWORD length = ::GetEnvironmentVariableW(
            L"CRAYONSHELL_TEST_VERSION_DELAY_MS",
            delayText,
            static_cast<DWORD>(std::size(delayText)));
        if (length > 0 && length < std::size(delayText)) {
            DWORD delayMs = 0;
            bool valid = true;
            for (DWORD i = 0; i < length; ++i) {
                if (delayText[i] < L'0' || delayText[i] > L'9') {
                    valid = false;
                    break;
                }
                delayMs = delayMs * 10 + static_cast<DWORD>(delayText[i] - L'0');
                if (delayMs > 15000) {
                    valid = false;
                    break;
                }
            }
            if (valid && delayMs > 0) ::Sleep(delayMs);
        }

        std::cout << "metaflac 1.2.3";
        wchar_t outputText[16]{};
        const DWORD outputLength = ::GetEnvironmentVariableW(
            L"CRAYONSHELL_TEST_VERSION_OUTPUT_BYTES",
            outputText,
            static_cast<DWORD>(std::size(outputText)));
        if (outputLength > 0 && outputLength < std::size(outputText)) {
            DWORD outputBytes = 0;
            bool valid = true;
            for (DWORD i = 0; i < outputLength; ++i) {
                if (outputText[i] < L'0' || outputText[i] > L'9') {
                    valid = false;
                    break;
                }
                outputBytes = outputBytes * 10 +
                    static_cast<DWORD>(outputText[i] - L'0');
                if (outputBytes > 131072) {
                    valid = false;
                    break;
                }
            }
            if (valid) {
                for (DWORD i = 0; i < outputBytes; ++i) {
                    std::cout.put('x');
                }
            }
        }
        std::cout << '\n';
        return 0;
    }
    const int timestampResult = run_file_creation_time_tests();
    const int parserResult = run_http_request_parser_tests();
    const int serverResult = run_http_server_tests();
    const int routeResult = run_api_route_parser_tests();
    const int jsonResult = run_timestamp_update_json_tests();
    const int jobResult = run_timestamp_job_manager_tests();
    const int descriptorResult = run_service_descriptor_tests();
    const int volumeIdentityResult = run_volume_identity_tests();
    const int mp3ChapterResult = run_mp3_id3_chapters_tests();
    const int toolJsonResult = run_tool_verification_json_tests();
    const int mediaProcessResult = run_media_tool_process_tests();
    const int flacCuesheetMetadataResult = run_flac_cuesheet_metadata_tests();
    const int flacCuesheetJsonResult = run_flac_cuesheet_update_json_tests();
    const int mediaJobsResult = run_media_tool_job_manager_tests();

    if (timestampResult != 0 || parserResult != 0 || serverResult != 0 ||
        routeResult != 0 || jsonResult != 0 || jobResult != 0 ||
        descriptorResult != 0 || volumeIdentityResult != 0 ||
        mp3ChapterResult != 0 || toolJsonResult != 0 ||
        mediaProcessResult != 0 || mediaJobsResult != 0 ||
        flacCuesheetMetadataResult != 0 || flacCuesheetJsonResult != 0) {
        std::cerr << "One or more test suites failed.\n";
        return 1;
    }

    std::cout << "All foobar bridge test suites passed.\n";
    return 0;
}
