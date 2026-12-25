#include "lol/update/self_update.hpp"

#include "lol/update/crypto.hpp"
#include "lol/update/gunzip.hpp"
#include "lol/update/replace.hpp"
#include "lol/update/semver.hpp"

#include <charconv>
#include <format>
#include <system_error>

namespace lol::update {

namespace {

constexpr std::size_t kApiLimit = 4U << 20U;      // release JSON
constexpr std::size_t kSumsLimit = 64U << 10U;    // SHA256SUMS and its signature
constexpr std::size_t kBinaryLimit = 256U << 20U; // compressed and uncompressed binary
constexpr std::size_t kNotesLines = 8;
constexpr std::string_view kAgain = "lol update"; // the fix where a second try may do

std::expected<SemVer, Error> current_semver(std::string_view version) {
    auto parsed = parse_semver(version);
    if (!parsed) {
        return std::unexpected(
            Error{.code = Code::bad_release,
                  .message = std::format("this build's version \"{}\" is not semver", version),
                  .fix = {}});
    }
    return std::move(*parsed);
}

std::expected<std::string, Error>
download(Http& http, const Release& release, std::string_view name, std::size_t limit) {
    const auto* asset = release.asset(name);
    if (asset == nullptr) {
        return std::unexpected(
            Error{.code = Code::no_asset,
                  .message = std::format("release {} has no asset {}", release.tag, name),
                  .fix = std::format("download it from {}", kReleasesPage)});
    }
    auto body = http.get(asset->url, limit);
    if (!body && body.error().fix.empty()) { // cut off, or the CDN had a bad moment
        body.error().fix = kAgain;
    }
    return body;
}

// Writable check before any download, so a root-owned install fails fast with the sudo hint.
std::expected<void, Error> check_replaceable(const std::filesystem::path& exe) {
    if (const auto manager = package_manager_of(exe)) {
        return std::unexpected(
            Error{.code = Code::package_managed,
                  .message = std::format("{} is managed by {}", exe.string(), *manager),
                  .fix = std::format("update lol with {}", *manager)});
    }
    return check_writable(exe);
}

} // namespace

std::expected<Release, Error> latest_release(Http& http, std::string_view api, bool pre) {
    if (pre) {
        auto body = http.get(std::format("{}/releases?per_page=30", api), kApiLimit);
        if (!body) {
            return std::unexpected(body.error());
        }
        return parse_newest_release(*body);
    }
    auto body = http.get(std::format("{}/releases/latest", api), kApiLimit);
    if (!body) {
        return std::unexpected(body.error());
    }
    return parse_release(*body);
}

std::expected<Outcome, Error> self_update(const Options& options, Http& http) {
    auto current = current_semver(options.current_version);
    if (!current) {
        return std::unexpected(current.error());
    }
    auto release = latest_release(http, options.api, options.pre);
    if (!release) {
        return std::unexpected(release.error());
    }
    if (std::is_lteq(compare(release->version, *current))) {
        return UpToDate{.version = current->str()};
    }
    if (auto ok = check_replaceable(options.exe); !ok) {
        return std::unexpected(ok.error());
    }

    // Signature first: a checksum from the same release only proves the bytes arrived intact.
    auto sums = download(http, *release, kSumsAsset, kSumsLimit);
    if (!sums) {
        return std::unexpected(sums.error());
    }
    auto signature = download(http, *release, kSignatureAsset, kSumsLimit);
    if (!signature) {
        return std::unexpected(signature.error());
    }
    if (!ed25519_verify(options.public_key, *sums, *signature)) {
        return std::unexpected(Error{
            .code = Code::bad_signature,
            .message = std::format("SHA256SUMS of {} is not signed by the lol release key; "
                                   "nothing was installed",
                                   release->tag),
            .fix = std::format("read why at {} before you install it another way", kReleasesPage)});
    }

    const auto asset_name = binary_asset_name(options.target);
    auto want = find_checksum(*sums, asset_name);
    if (!want) {
        return std::unexpected(want.error());
    }
    if (!*want) {
        return std::unexpected(Error{
            .code = Code::no_asset,
            .message = std::format("SHA256SUMS of {} does not list {}", release->tag, asset_name),
            .fix = {}});
    }
    const std::string signed_sum = want->value_or(std::string{});
    if (options.say) {
        options.say(std::format("downloading lol {}", release->version.str()));
    }
    auto gz = download(http, *release, asset_name, kBinaryLimit);
    if (!gz) {
        return std::unexpected(gz.error());
    }
    auto got = sha256_hex(*gz);
    if (!got) {
        return std::unexpected(got.error());
    }
    if (*got != signed_sum) {
        return std::unexpected(
            Error{.code = Code::bad_checksum,
                  .message = std::format("{} checksum mismatch; nothing was installed", asset_name),
                  .fix = std::string{kAgain}});
    }
    auto binary = gunzip(*gz, kBinaryLimit);
    if (!binary) {
        return std::unexpected(binary.error());
    }

    auto staged = StagedBinary::write(options.exe.parent_path(), *binary);
    if (!staged) {
        return std::unexpected(staged.error());
    }
    const auto to = release->version.str();
    if (auto ok = smoke_test(staged->path(), to, options.smoke_timeout); !ok) {
        return std::unexpected(ok.error());
    }
    if (auto ok = staged->commit(options.exe); !ok) {
        return std::unexpected(ok.error());
    }
    return Updated{.from = current->str(),
                   .to = to,
                   .notes = notes_head(release->notes,
                                       kNotesLines,
                                       std::format("{}/tag/{}", kReleasesPage, release->tag))};
}

std::string describe(const Outcome& outcome) {
    if (const auto* same = std::get_if<UpToDate>(&outcome)) {
        return std::format("lol {} is up to date\n", same->version);
    }
    const auto& updated = std::get<Updated>(outcome);
    return std::format("lol {} → {}\n{}", updated.from, updated.to, updated.notes);
}

std::expected<std::optional<std::string>, Error>
passive_check(const PassiveOptions& options, Kv& kv, Http& http) {
    auto current = current_semver(options.current_version);
    if (!current) {
        return std::unexpected(current.error());
    }
    const auto now_s =
        std::chrono::duration_cast<std::chrono::seconds>(options.now.time_since_epoch()).count();

    auto checked_at = kv.get(kCheckedAtKey);
    if (!checked_at) {
        return std::unexpected(checked_at.error());
    }
    std::optional<std::string> latest;
    long long last = 0;
    const bool fresh = [&] {
        if (!*checked_at) {
            return false;
        }
        const auto& text = **checked_at;
        const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), last);
        if (ec != std::errc{} || end != text.data() + text.size()) {
            return false; // unreadable stamp: check again and overwrite it
        }
        const auto age = std::chrono::seconds{now_s - last};
        return age >= std::chrono::seconds{0} && age < options.interval;
    }();

    if (fresh) {
        auto cached = kv.get(kLatestKey);
        if (!cached) {
            return std::unexpected(cached.error());
        }
        latest = std::move(*cached);
    } else {
        auto release = latest_release(http, options.api, false);
        if (!release) {
            return std::unexpected(release.error());
        }
        latest = release->version.str();
        if (auto ok = kv.set(kLatestKey, *latest); !ok) {
            return std::unexpected(ok.error());
        }
        if (auto ok = kv.set(kCheckedAtKey, std::to_string(now_s)); !ok) {
            return std::unexpected(ok.error());
        }
    }
    if (!latest) {
        return std::nullopt;
    }
    const auto parsed = parse_semver(*latest);
    if (!parsed || std::is_lteq(compare(*parsed, *current))) {
        return std::nullopt;
    }
    return parsed->str();
}

bool passive_check_disabled(const char* env_value) {
    return env_value != nullptr && *env_value != '\0' && std::string_view{env_value} != "0";
}

std::string banner_line(std::string_view newer_version) {
    return std::format("lol {} available · lol update", newer_version);
}

} // namespace lol::update
