#include "lol/provider/public_doc.hpp"

#include "lol/provider/fuel.hpp"
#include "lol/provider/json_util.hpp"

#include <boost/json.hpp>

#include <charconv>
#include <format>
#include <utility>

namespace lol::provider {

namespace {

constexpr std::chrono::minutes kClaim{2};

std::string stamp_key(const PublicDoc& doc) {
    return std::format("{}:fetched", doc.key);
}

std::int64_t seconds(SystemTime t) {
    return std::chrono::duration_cast<std::chrono::seconds>(t.time_since_epoch()).count();
}

struct Stamp {
    SystemTime fetched{};
    std::string etag{};
};

std::optional<Stamp> read_stamp(KvCache& cache, const PublicDoc& doc) {
    const auto raw = cache.get(stamp_key(doc));
    if (!raw) {
        return std::nullopt;
    }
    boost::system::error_code ec{};
    const auto v = boost::json::parse(*raw, ec);
    const auto* o = ec ? nullptr : v.if_object();
    const auto at = o != nullptr ? json::int_at(*o, "at") : std::nullopt;
    if (!at) {
        return std::nullopt;
    }
    return Stamp{.fetched = SystemTime{std::chrono::seconds{*at}},
                 .etag = std::string{json::string_at(*o, "etag")}};
}

void write_stamp(KvCache& cache, const PublicDoc& doc, const Stamp& stamp) {
    cache.put(stamp_key(doc),
              boost::json::serialize(
                  boost::json::object{{"at", seconds(stamp.fetched)}, {"etag", stamp.etag}}));
}

} // namespace

std::optional<DocCopy> cached_doc(KvCache& cache, const PublicDoc& doc) {
    auto stamp = read_stamp(cache, doc);
    if (!stamp) {
        return std::nullopt;
    }
    auto digest = cache.get(doc.key);
    if (!digest) {
        return std::nullopt;
    }
    return DocCopy{.digest = std::move(*digest), .fetched = stamp->fetched};
}

boost::asio::awaitable<std::expected<DocCopy, Error>>
fetch_doc(Transport& transport, KvCache& cache, const Clock& clock, PublicDoc doc) {
    const auto failed = [&](int status, std::string message) {
        return std::unexpected(Error{.kind = ErrorKind::http,
                                     .status = status,
                                     .message = std::move(message),
                                     .provider = std::string{doc.name}});
    };
    const auto before = read_stamp(cache, doc);
    auto request = http_get(std::string{doc.url}, {{"accept", "*/*"}});
    if (before && !before->etag.empty() && cache.get(doc.key)) {
        request.headers.push_back({"if-none-match", before->etag});
    }
    auto r = co_await transport.request(std::move(request));
    if (!r) {
        co_return std::unexpected(Error{.kind = r.error().code == net::Code::cancelled
                                                    ? ErrorKind::cancelled
                                                    : ErrorKind::transport,
                                        .message = r.error().message,
                                        .provider = std::string{doc.name}});
    }
    const auto now = clock.now();
    if (r->status == 304 && before) {
        if (auto digest = cache.get(doc.key)) {
            write_stamp(cache, doc, {.fetched = now, .etag = before->etag});
            co_return DocCopy{.digest = std::move(*digest), .fetched = now};
        }
    }
    if (r->status != 200) {
        co_return failed(static_cast<int>(r->status), std::string{doc.name});
    }
    auto digest = doc.digest(r->body);
    if (!digest) {
        co_return failed(200, std::move(digest.error()));
    }
    // The digest first: dying in between leaves the old ETag, so the next ask fetches it again.
    cache.put(doc.key, *digest);
    write_stamp(
        cache,
        doc,
        {.fetched = now, .etag = std::string{net::find_header(r->headers, "etag").value_or("")}});
    co_return DocCopy{.digest = std::move(*digest), .fetched = now};
}

bool claim_refresh(KvCache& cache, SystemTime now, std::string_view what) {
    const auto key = std::format("refreshing:{}", what);
    const auto held = cache.get(key);
    if (held) {
        std::int64_t at = 0;
        (void)std::from_chars(held->data(), held->data() + held->size(), at);
        const auto age = now - SystemTime{std::chrono::seconds{at}};
        if (age >= std::chrono::seconds{0} && age < kClaim) { // a clock set back does not hold it
            return false;
        }
    }
    return cache.replace_if(key, held, std::format("{}", seconds(now)));
}

} // namespace lol::provider
