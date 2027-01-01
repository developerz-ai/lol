#pragma once

#include "lol/update/error.hpp"
#include "lol/update/pubkey.hpp"
#include "lol/update/release.hpp"

#include <chrono>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

namespace lol::update {

inline constexpr std::string_view kReleasesApi = "https://api.github.com/repos/developerz-ai/lol";
inline constexpr std::string_view kReleasesPage = "https://github.com/developerz-ai/lol/releases";

// The one network seam: a blocking HTTPS GET that follows redirects (release assets redirect to
// the CDN) and fails past `max_bytes`. The app adapts net::HttpsClient to it; tests use a fake.
class Http {
public:
    Http() = default;
    Http(const Http&) = delete;
    Http& operator=(const Http&) = delete;
    Http(Http&&) = delete;
    Http& operator=(Http&&) = delete;
    virtual ~Http() = default;

    [[nodiscard]] virtual std::expected<std::string, Error> get(const std::string& url,
                                                                std::size_t max_bytes) = 0;
};

struct Options {
    std::string_view current_version; // lol::kVersion
    std::filesystem::path exe;        // current_exe()
    std::filesystem::path running{};  // leads to the file that runs, when `exe` may be another
    bool pre = false;                 // consider pre-releases (`lol update --pre`)
    bool unasked = false;             // nobody typed it: another major version is refused
    std::string_view target = kTarget;
    std::span<const PublicKey> release_keys = kReleaseKeys; // one of them has signed it
    std::string_view api = kReleasesApi;
    std::chrono::milliseconds smoke_timeout{10'000};
    // Told once, before the download that takes the time: `downloading lol 1.4.0`.
    std::function<void(std::string_view)> say{};
};

struct UpToDate {
    std::string version;
};

struct Updated {
    std::string from;
    std::string to;
    std::string notes; // the opening of the release notes (notes_head)
};

using Outcome = std::variant<UpToDate, Updated>;

// `lol update` (docs/idea/11-release-and-site.md): fetch the latest release, and when it is newer,
// verify the Ed25519 signature on SHA256SUMS, then the asset's SHA-256, decompress it next to the
// binary, smoke-test `--version`, and rename it over the binary. Any failure leaves the installed
// binary untouched and no temp file behind.
[[nodiscard]] std::expected<Outcome, Error> self_update(const Options& options, Http& http);

// What `lol update` prints on success.
[[nodiscard]] std::string describe(const Outcome& outcome);

// The newest release version, from the API (`pre` includes pre-releases).
[[nodiscard]] std::expected<Release, Error>
latest_release(Http& http, std::string_view api, bool pre);

// The slice of lol.db `kv` the passive check needs (the app adapts store::Kv to it).
class Kv {
public:
    Kv() = default;
    Kv(const Kv&) = delete;
    Kv& operator=(const Kv&) = delete;
    Kv(Kv&&) = delete;
    Kv& operator=(Kv&&) = delete;
    virtual ~Kv() = default;

    [[nodiscard]] virtual std::expected<std::optional<std::string>, Error>
    get(std::string_view key) = 0;
    [[nodiscard]] virtual std::expected<void, Error> set(std::string_view key,
                                                         std::string_view value) = 0;
    // Sets `key` only when it still holds `expected` (nullopt: nothing), as one step no other lol
    // comes between. Whether it did.
    [[nodiscard]] virtual std::expected<bool, Error>
    replace_if(std::string_view key,
               const std::optional<std::string>& expected,
               std::string_view value) = 0;
};

inline constexpr std::string_view kCheckedAtKey = "update.checked_at";
inline constexpr std::string_view kLatestKey = "update.latest";

struct PassiveOptions {
    std::string_view current_version;
    std::chrono::system_clock::time_point now;
    std::string_view api = kReleasesApi;
    std::chrono::hours interval{24};
};

// The passive check behind the REPL banner: asks the API at most once per `interval` (timestamp
// and answer cached in kv) and returns the newer version when there is one.
[[nodiscard]] std::expected<std::optional<std::string>, Error>
passive_check(const PassiveOptions& options, Kv& kv, Http& http);

// Whether lol may put `newer` in the place of `exe` without being asked (decision 032). Not for a
// pre-release or a build by hand (`-dev`), nor to another major version, nor where `lol update`
// would refuse: a package manager's binary, a directory that cannot be written.
[[nodiscard]] bool installs_itself(std::string_view current_version,
                                   std::string_view newer,
                                   const std::filesystem::path& exe);

// Where lol.db has the last try at an update of the lol at `exe`, as `<version> <when>`: two copies
// of lol under one HOME are updated each by itself.
[[nodiscard]] std::string tried_key(const std::filesystem::path& exe);

// A try that was taken: `claim` stands at `key` for as long as it is this lol's.
struct Try {
    std::string key;
    std::string claim;
};

// Takes the one try per `interval` at putting `version` in the place of `exe` unasked: nullopt when
// it was taken, by whichever lol. Noted before the try, so that one a crash or a kill -9 cut short
// counts too.
[[nodiscard]] std::expected<std::optional<Try>, Error> take_try(const PassiveOptions& options,
                                                                std::string_view version,
                                                                const std::filesystem::path& exe,
                                                                Kv& kv);

// `mine` was no try: lol ended it itself, as it closes. Another lol's claim stays.
[[nodiscard]] std::expected<void, Error> give_back_try(const Try& mine, Kv& kv);

inline constexpr std::string_view kNoCheckEnv = "LOL_NO_UPDATE_CHECK";

// Whether the value of LOL_NO_UPDATE_CHECK (nullptr when unset) turns the passive check off: any
// non-empty value but "0". The caller reads the environment once at startup.
[[nodiscard]] bool passive_check_disabled(const char* env_value);

// The dim banner line: `lol 0.4.0 available · lol update`.
[[nodiscard]] std::string banner_line(std::string_view newer_version);
// The same once it is in place: `lol 0.4.0 installed · the next start has it`.
[[nodiscard]] std::string installed_line(std::string_view version);

// lol's word to the `lol update` it starts itself that nobody typed it (Options::unasked), and the
// seconds after which that one ends by itself: by then the lol that watches it may have been
// killed. No setting: lol sets it for that one process.
inline constexpr std::string_view kUnaskedEnv = "LOL_UPDATE_UNASKED";

} // namespace lol::update
