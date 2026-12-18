# HTTP API v1

This contract describes the implemented local API. All routes are served from the loopback base URL http://127.0.0.1:<ephemeral-port>/api/v1.

## Transport and security

- HTTP/1.1, UTF-8 JSON, one request per TCP connection.
- Connection close; no keep-alive, upgrades or CONNECT.
- Every route requires Authorization: Bearer <instance-token>.
- Exact production WebView2 origin or explicitly enabled Vite development origin only.
- The listener binds exclusively to 127.0.0.1.
- No arbitrary filesystem reads or mutations, token query parameters or unauthenticated service descriptor endpoint. The read-only directory-volume endpoint accepts an absolute directory path and returns only its opaque volume GUID.

## Common response envelope

Success:

    {
      "success": true,
      "data": {}
    }

Failure:

    {
      "success": false,
      "error": {
        "code": "INVALID_PLAYLIST_INDEX",
        "message": "The requested playlist does not exist."
      }
    }

Messages do not disclose filesystem paths or tokens. Error codes are stable machine-readable identifiers. Filesystem-operation errors additionally include the numeric `win32Error` returned by the Windows API, allowing the caller to distinguish the underlying OS failure without exposing the file path.

## GET /system/health

Returns protocol/component version, service uptime and implemented capability flags.

    {
      "success": true,
      "data": {
        "protocolVersion": 1,
        "componentVersion": "0.1.6",
        "uptimeMs": 12000,
        "capabilities": {
          "readFileSize": true,
          "readCreationTime": true,
          "writeCreationTime": true,
          "readLastAccessTime": true,
          "writeLastAccessTime": true,
          "readLastWriteTime": true,
          "writeLastWriteTime": true,
          "readChangeTime": true,
          "writeChangeTime": false,
          "metadbRefresh": false,
          "readPhysicalVolumeIdentity": true,
          "readConfiguredDirectoryVolumeIdentity": true,
          "readMp3Id3Chapters": true
        }
      }
    }

The write flags describe the API's implemented capability. An individual filesystem write can still fail because of permissions, sharing mode, media removal or filesystem limitations.

## GET /playlists/{playlistIndex}/items/{itemIndex}/volume

Returns the Windows volume GUID for an existing playlist item:

    {
      "success": true,
      "data": {
        "playlistIndex": 0,
        "itemIndex": 4,
        "volumeIdentity": "a1b2c3d4-e5f6-7890-abcd-ef0123456789"
      }
    }

The route accepts only playlist and item indices. The Bridge resolves the item through foobar2000's main-thread SDK callback queue, then calls the Windows volume-path and volume-name APIs internally. Only the lower-case volume GUID is returned; neither the physical path nor its mount point is serialized.

The GUID identifies the filesystem volume, not a drive letter or mount-point name. Different drive letters or mount points for the same volume produce the same identity. Providers that cannot supply a stable volume GUID are rejected with 422 VOLUME_IDENTITY_UNAVAILABLE. Callers must treat that response as unsafe to move; they must not fall back to comparing drive letters.

This playlist endpoint is read-only and never accepts a caller-supplied path. CrayonShell uses it to resolve each source file's volume identity. The configured destination directory is checked separately by the read-only filesystem volume endpoint below.

## GET /filesystem/volume?path=<url-encoded-absolute-directory>

Returns the opaque Windows volume GUID for the configured recycle directory:

    {
      "success": true,
      "data": {
        "volumeIdentity": "a1b2c3d4-e5f6-7890-abcd-ef0123456789"
      }
    }

The endpoint accepts exactly one URL-encoded absolute drive or UNC directory path. The directory must exist and be accessible. The Bridge validates the path, resolves its volume with the Windows volume APIs, and returns only the lower-case GUID; it never echoes or retains the supplied path. It does not read file contents or perform filesystem mutations.

CrayonShell compares this GUID with the GUID returned for each selected playlist file before calling the same-volume move API. A mismatch or unavailable GUID blocks the entire operation; drive-letter comparison and cross-volume copy/delete fallbacks are not permitted.

## GET /playlists/{playlistIndex}/items/{itemIndex}/chapters

Reads chapter metadata from the selected MP3 playlist row. The request accepts only non-negative playlist and item indices; it does not accept a filesystem path.

The Bridge resolves the row on foobar2000's main thread, converts its SDK location to a native Windows path internally, and reads only the leading ID3v2 tag. The MPEG audio payload is never read or decoded by this operation. The tag size is capped at 16 MiB; oversized tags are reported with `status: "tag-too-large"`.

Only ID3v2.3 and ID3v2.4 are supported. The reader returns CHAP frames in their stored order, with element IDs, start/end times in milliseconds, optional byte offsets, and embedded TIT2/TIT3 title/description values. CTOC frames are returned separately with top-level/ordered flags and child element IDs so the client can preserve the declared table-of-contents order rather than sorting chapters by start time.

Successful responses use the common envelope:

    {
      "success": true,
      "data": {
        "playlistIndex": 0,
        "itemIndex": 4,
        "format": "mp3",
        "status": "chapters",
        "id3MajorVersion": 4,
        "tagSizeBytes": 4096,
        "maximumTagSizeBytes": 16777216,
        "truncated": false,
        "chapters": [
          {
            "elementId": "chapter-1",
            "startTimeMs": 0,
            "endTimeMs": 60000,
            "startOffsetBytes": null,
            "endOffsetBytes": null,
            "title": "Introduction",
            "description": ""
          }
        ],
        "tablesOfContents": [
          {
            "elementId": "toc",
            "topLevel": true,
            "ordered": true,
            "title": "Contents",
            "description": "",
            "childElementIds": ["chapter-1"]
          }
        ]
      }
    }

A valid MP3 tag without CHAP frames returns `status: "no-chapter-frames"`; a file without a leading ID3v2 tag returns `"no-id3v2-tag"`. Other explicit statuses include `unsupported-version`, `unsupported-unsynchronisation`, `tag-too-large` and `malformed-tag`. The reader does not guess the frame layout when global tag-level unsynchronisation is set. Frames with unsupported compression or encryption are skipped.

The endpoint is read-only. It does not write ID3 frames, change metadata, refresh the Media Library, or alter playback. The physical file path is never serialized.

## GET /playlists/{playlistIndex}/items/{itemIndex}/timestamps

Accepts non-negative decimal playlist and item indices. The route resolves the row through foobar2000's playlist manager and never accepts a caller-supplied path.

The response returns the file size in bytes as `fileSizeBytes`, plus creationTime, lastAccessTime, lastWriteTime and Windows changeTime as Unix milliseconds. The preferred read uses `GetFileInformationByHandleEx(FileBasicInfo)` and `FileStandardInfo`; where those structures are unavailable, the component falls back to `GetFileInformationByHandle` and preserves the file size and the three standard timestamps. In fallback mode ChangeTime is unavailable rather than being substituted with another date. File size is never derived from Title Formatting. The first three fields are writable. changeTime is read-only.

The HTTP worker asks foobar2000's main-thread callback queue to resolve playlist coordinates. That callback uses `filesystem::g_get_native_path()` to convert foobar2000's canonical location into a native Windows path. Items without a native path (such as streams and virtual locations) are rejected with `422 ITEM_HAS_NO_NATIVE_PATH`; their foobar2000 URI is never passed to `CreateFileW`. Windows file-attribute I/O runs outside the UI thread. The physical path is never returned by the playlist metadata endpoints.

## PATCH /playlists/{playlistIndex}/items/{itemIndex}/timestamps

Accepts Content-Type: application/json. The body must be a JSON object containing one or more of the following fields:

    {
      "creationTime": 1700000000000,
      "lastAccessTime": 1700000001000,
      "lastWriteTime": 1700000002000
    }

Only fields present in the request are changed. Values are unsigned Unix milliseconds and must fit the signed Windows FILETIME range. Duplicate keys, unknown fields, strings, negative values, decimals, exponents, nulls and out-of-range timestamps are rejected. A changeTime field is explicitly rejected with 422 TIMESTAMP_FIELD_NOT_WRITABLE.

The route first resolves the playlist row through the SDK main-thread queue and captures its physical path internally. The write is then queued for a dedicated filesystem worker. The response is 202 Accepted:

    {
      "success": true,
      "data": {
        "jobId": "0123456789abcdef0123456789abcdef",
        "status": "queued",
        "playlistIndex": 0,
        "itemIndex": 0,
        "statusUrl": "/api/v1/jobs/0123456789abcdef0123456789abcdef"
      }
    }

The opaque job identifier is generated using Windows CNG. The response and job status never expose the physical path.

## GET /jobs/{jobId}

Returns queued, running, succeeded, completed_unverified, failed or cancelled.

A completed job reports whether SetFileTime succeeded, whether readback succeeded, the Windows error codes, and the actual timestamps read back from the file. A successful write with failed readback is reported as completed_unverified, not as a verified success.

The job manager has two workers, a queue capacity of sixteen waiting jobs and a bounded history of 128 records. Older terminal records may be evicted when the history reaches its limit.

## DELETE /jobs/{jobId}

Cancellation succeeds only while a job is still queued. Once a worker has changed the state to running, the filesystem operation is not cancellable. Running jobs return 409 JOB_ALREADY_RUNNING; terminal jobs return 409 JOB_ALREADY_COMPLETED.

When the component shuts down, queued jobs are marked cancelled. A filesystem operation that has already started is allowed to finish before its owned worker thread is joined.


## Embedded FLAC CUESHEET inspection

### GET /playlists/{playlistIndex}/items/{itemIndex}/flac-cuesheet

Reads the native CUESHEET metadata block for the selected local FLAC playlist row. When no block is present, the route returns an explicit empty state:

    {
      "success": true,
      "data": {
        "playlistIndex": 0,
        "itemIndex": 4,
        "format": "flac",
        "status": "no-cuesheet",
        "sampleRate": 44100,
        "channels": 2,
        "bitsPerSample": 16,
        "totalSamples": "5880000",
        "isCdStream": true
      }
    }

When a CUESHEET exists, native metadata is returned without converting its offsets to a generic time unit:

    {
      "success": true,
      "data": {
        "playlistIndex": 0,
        "itemIndex": 4,
        "format": "flac",
        "status": "cuesheet",
        "isCd": false,
        "leadInSamples": "0",
        "sampleRate": 48000,
        "channels": 2,
        "bitsPerSample": 24,
        "isCdStream": false,
        "totalSamples": "4800000",
        "mediaCatalogNumber": "",
        "cuesheetText": null,
        "tracks": [
          {
            "number": 1,
            "offsetSamples": "12345",
            "isrc": "",
            "nonAudio": false,
            "preEmphasis": false,
            "indexes": [
              { "number": 1, "offsetSamples": "123" }
            ]
          },
          {
            "number": 255,
            "offsetSamples": "4800000",
            "isrc": "",
            "nonAudio": false,
            "preEmphasis": false,
            "indexes": []
          }
        ]
      }
    }

The Bridge resolves the physical file from the selected foobar2000 playlist row on the main thread. The endpoint accepts only local .flac items; it does not accept a caller-supplied path. The native reader parses the FLAC metadata block chain and CUESHEET block directly, and extracts the sample rate and total sample count from STREAMINFO. Sample offsets and 64-bit sample counts are decimal strings so JavaScript cannot round them.

For CD-DA CUESHEET blocks, the Bridge additionally exports the CUE representation using the already verified metaflac executable and a fixed read-only operation (--no-utf8-convert --export-cuesheet-to=-). CD-DA track and index offsets must be aligned to 588 samples (44.1 kHz / 75 frames per second). For non-CD-DA blocks, cuesheetText is null; the native sample offsets are returned unchanged and must not be rounded into 75 Hz frames. Lead-out track 170 is required for CD-DA; track 255 is required for non-CD-DA.

The native reader rejects malformed metadata blocks, duplicate CUESHEET blocks, non-zero reserved bits, invalid lead-out tracks, invalid index ordering and offsets beyond the STREAMINFO sample count. A read failure is never converted to an empty chapter list.

This route is read-only. It does not import a CUESHEET, modify metadata blocks, regenerate SEEKTABLE entries or write file timestamps. Transactional FLAC CUESHEET editing is a separate operation and must verify the preserved non-CUESHEET blocks, SEEKTABLE, audio stream and Windows timestamps before reporting success.

### POST /playlists/{playlistIndex}/items/{itemIndex}/flac-cuesheet

Queues a transactional update for a **CD-DA** FLAC CUESHEET. The destination may already contain a CUESHEET or may be a compatible FLAC with no CUESHEET block; in the latter case this operation creates the first embedded block. The body accepts exactly one field; callers cannot supply a physical path, executable or process arguments:

    {
      "cuesheetText": "FILE \"album.flac\" WAVE\nTRACK 01 AUDIO\nINDEX 01 00:00:00\n"
    }

The operation returns HTTP 202:

    {
      "success": true,
      "data": {
        "jobId": "opaque-32-character-id",
        "toolId": "metaflac",
        "operation": "edit-flac-cuesheet",
        "status": "queued",
        "phase": "queued",
        "progressPercent": null,
        "statusUrl": "/api/v1/process-jobs/opaque-32-character-id"
      }
    }

Poll GET /api/v1/process-jobs/{jobId} for the terminal result. A successful result has success: true. A failed result includes errorCode, diagnostic, rollbackAttempted, rollbackSucceeded and recoveryFileRetained. A recovery file is retained when rollback cannot be verified; do not submit another edit until the file state has been inspected.

The endpoint resolves the file from the selected playlist row on foobar2000's main thread, requires metaflac to be configured and verified in the running Bridge instance, and accepts only a local 44.1 kHz, 16-bit mono/stereo CD-DA FLAC stream with a frame-aligned sample count. An existing CUESHEET must itself be CD-DA. A no-CUESHEET file is accepted only when STREAMINFO confirms these constraints. Non-CD-DA CUESHEET editing is rejected with FLAC_NON_CDDA_WRITE_UNSUPPORTED; its native sample offsets remain readable but are not rounded into CUE frames.

The Bridge imports only into a same-directory temporary FLAC. When an older CUESHEET exists, a fixed metaflac operation removes that block from the temporary copy using --preserve-modtime --dont-use-padding --remove --block-type=CUESHEET, then imports the replacement using --preserve-modtime --dont-use-padding --no-cued-seekpoints --import-cuesheet-from=.... The import also disables padding reuse so existing padding blocks and byte counts remain intact. When no CUESHEET exists, the remove operation is skipped and the same padding-preserving import is used. Before replacement it re-exports and compares the proposed CUESHEET, verifies the audio stream hash, STREAMINFO, all non-CUESHEET metadata blocks (including SEEKTABLE, tags and pictures), padding and the three writable Windows timestamps (creation, last access and last write). The original is replaced with a Windows replace operation only after these checks. A post-replacement verification failure triggers rollback; the backup is retained when rollback cannot be confirmed. Windows ChangeTime is not writable through SetFileTime and is not part of the three-date restoration contract.

The native FLAC CUESHEET block does not contain CUE text fields such as TITLE, PERFORMER or SONGWRITER. The editor must not present those as FLAC-native fields or silently move them into a different metadata block.

## External tool registry and verification

### GET /tools

Returns the allowlisted external tools and their current in-memory verification state. The response never includes executable paths.

    {
      "success": true,
      "data": {
        "tools": [
          {
            "id": "metaflac",
            "verified": true,
            "version": "1.4.3",
            "architecture": "x64"
          },
          {
            "id": "mkvextract",
            "verified": false,
            "version": null,
            "architecture": null
          }
        ]
      }
    }

The registry contains exactly four tool IDs: `metaflac`, `mkvextract`, `mkvpropedit` and `mp4box`. Verification is scoped to the selected ID; arbitrary executable names are rejected.

### POST /tools/{toolId}/verify

Accepts only one JSON property:

    {
      "executablePath": "C:\\Tools\\metaflac.exe"
    }

The Bridge requires an absolute Windows path to an existing `.exe`, inspects its PE architecture, launches the selected executable with the fixed version argument owned by the Bridge, and requires a recognizable tool identity and version in its output. The frontend cannot provide arguments, a command line, a working directory or an environment block.

The request returns `202 Accepted` and an opaque process job ID. The path is retained only in Bridge process memory when verification succeeds; it is not returned in the response, process job or tool registry. A new verification attempt invalidates the previous registration for that tool until the new attempt succeeds.

### GET /process-jobs/{jobId}

Returns `queued`, `running`, `succeeded`, `failed`, `cancelled` or `superseded`, along with the tool ID, phase, process exit code, detected version, PE architecture and a bounded diagnostic string when available. Progress is `null` for a version probe because no meaningful percentage can be measured.

Version probes have an eight-second deadline and capture at most 64 KiB internally for tool-identity/version parsing. The child process output is never returned through HTTP; callers receive only controlled diagnostic messages, exit/error codes and the parsed version. The Bridge continuously drains the pipe after the output cap is reached to prevent a child process from blocking on a full pipe.

### DELETE /process-jobs/{jobId}

Cancels only a queued verification job. Once a process is running, it is allowed to finish or reach its timeout; the API does not terminate it through an arbitrary frontend cancellation request. Unknown and terminal jobs return a conflict/not-found response.

The media-tool manager uses two owned workers, a waiting queue capacity of sixteen jobs and a bounded history of 128 records. On Bridge shutdown, queued jobs are marked cancelled and running probes are waited on before worker threads are joined. No detached threads are used.

The current 0.1.6 process-manager operation is the read-only version probe. Format-specific execution requests will be added as fixed operation adapters by the relevant CrayonShell chapter stage; the API does not expose arbitrary shell execution.

## Timestamp terminology

- creationTime: Windows creation time.
- lastAccessTime: Windows last-access time.
- lastWriteTime: Windows last-write time (mtime).
- changeTime: Windows ChangeTime, corresponding to NTFS metadata-change time; it is not creation time and is read-only.
- fileSizeBytes: current stream length, as a non-negative integer byte count.

Values on the wire are Unix milliseconds. FILETIME precision is retained internally until serialization. Missing or out-of-range values are never fabricated as zero.

## metadb consistency

A filesystem timestamp write and a foobar2000 metadb update are independent outcomes. The component never edits foobar2000 database files. metadbRefresh remains false and each job reports metadbRefresh.status as not_attempted.

A timestamp-only write has not yet been demonstrated to require a metadb notification in the installed host. No unsupported notification or full tag reload is issued speculatively. This capability will remain disabled until runtime testing establishes a need and a supported SDK mechanism.
