#include "online.hpp"

#include "json.hpp"
#include "netinit.hpp"
#include "qrcodegen.hpp"
#include "sha256.hpp"

#include <curl/curl.h>

#include <array>
#include <cctype>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <thread>

using json = nlohmann::json;
namespace fs = std::filesystem;

namespace online {

std::string chartHash(const fs::path &chartFile) {
    std::ifstream in(chartFile, std::ios::binary);
    if (!in)
        return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    const auto h = snp_contest::sha256(ss.str());
    return snp_contest::toHex(h.data(), h.size());
}

namespace {

double wallSeconds() {
    using namespace std::chrono;
    return duration<double>(system_clock::now().time_since_epoch()).count();
}
double monoSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
size_t curlWrite(char *ptr, size_t size, size_t nmemb, void *userdata) {
    static_cast<std::string *>(userdata)->append(ptr, size * nmemb);
    return size * nmemb;
}
struct Http {
    long status = 0; // 0 = no connection
    json body = json::object();
    std::string error;
};
std::string lower(std::string s) {
    for (auto &c : s)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string recordKey(const std::string &hash, const std::string &part, int level) {
    return hash + "/" + (part == "Co-op" ? "guitarcoop" : lower(part)) + "/" + std::to_string(level);
}
// Preserve the run on transport, authentication, rate limit and server errors.
// Only an acknowledged save or a definite application rejection is final.
bool transient(const Http &res) {
    if (res.status == 200)
        return !res.body.contains("personalBest") || !res.body.contains("status");
    if (res.status != 400 && res.status != 404 && res.status != 409 && res.status != 422)
        return true;
    return !res.body.contains("error");
}
// What the player reads when a save is refused.
std::string reason(const std::string &error) {
    if (error == "unranked_song")
        return "this song is not on the leaderboard";
    if (error == "session_signed_out" || error == "session_expired" || error == "not_linked")
        return "signed out\nscan again to save";
    if (error == "off_site")
        return "only saves at Sip n Play";
    return "could not save (" + (error.empty() ? std::string("error") : error) + ")";
}

} // namespace

struct SlotData {
    Slot state = Slot::Off;
    uint64_t gen = 0; // bumped whenever the slot is reset, so late replies are dropped
    std::string session, code, name, error;
    std::vector<bool> qr;
    int qrSize = 0;
    double expiresAt = 0, lastActive = 0;
    bool held = false; // a run waiting on this slot's scan
    Run heldRun;
    double heldFinishedAt = 0;
    std::string runId; // the run the results screen shows
    Save save = Save::None;
    std::string saveMessage, songName;
    int rank = 0, boardSize = 0, overallRank = 0;
    int64_t personalBest = 0;
    bool newBest = false;
};

struct Service::Impl {
    std::string dir, pendingDir, apiBase, consoleId, key;
    bool enabled = false;

    std::thread worker;
    std::mutex jobMx;
    std::condition_variable cv;
    std::deque<std::function<void()>> jobs;
    bool stop = false;

    mutable std::mutex mx; // guards slots and ranked
    std::array<SlotData, maxSlots> slots;
    std::set<std::string> rankedHashes;
    SyncView syncView;
    std::map<std::string, int> cafeRecords;
    std::set<std::string> seasonHashes;
    bool rankedKnown = false; // list loaded from the server or the card copy
    std::atomic<bool> songsFailed{false};

    CURL *curl = nullptr;
    std::atomic<double> clockOffset{0};
    std::atomic<uint64_t> counter{0};
    std::mt19937_64 rng{std::random_device{}() ^ uint64_t(wallSeconds() * 1000)};
    double nextPoll = 0, nextRetry = 0, nextSongs = 0, lastSongs = -1e9;
    std::atomic<bool> pollBusy{false}, retryBusy{false}, songsBusy{false};

    void enqueue(std::function<void()> fn) {
        {
            std::lock_guard<std::mutex> l(jobMx);
            jobs.push_back(std::move(fn));
        }
        cv.notify_one();
    }
    void run() {
        curl = curl_easy_init();
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> l(jobMx);
                cv.wait(l, [this] { return stop || !jobs.empty(); });
                // On shutdown the queue still drains: the logouts go out first.
                if (jobs.empty())
                    break;
                job = std::move(jobs.front());
                jobs.pop_front();
            }
            job();
        }
        curl_easy_cleanup(curl);
    }
    std::string nonce() {
        char buf[48];
        std::snprintf(buf, sizeof buf, "%016llx%08llx", static_cast<unsigned long long>(rng()),
                      static_cast<unsigned long long>(counter++));
        return buf;
    }
    std::string newRunId() {
        char buf[96];
        std::snprintf(buf, sizeof buf, "%s-%llx-%llx", consoleId.c_str(),
                      static_cast<unsigned long long>(wallSeconds() * 1000),
                      static_cast<unsigned long long>(rng() & 0xFFFFFFFFFFull));
        return buf;
    }
    double serverNow() const { return wallSeconds() + clockOffset.load(); }

    Http request(const std::string &method, const std::string &path, const std::string &body, long timeout = 10,
                 bool retried = false) {
        Http res;
        if (!curl)
            return res;
        const std::string ts = std::to_string(static_cast<long long>(serverNow()));
        const std::string n = nonce();
        const auto bodyHash = snp_contest::sha256(body);
        const std::string toSign =
            method + "\n" + path + "\n" + ts + "\n" + n + "\n" + snp_contest::toHex(bodyHash.data(), bodyHash.size());
        const auto sig = snp_contest::hmacSha256(key, toSign);
        curl_slist *headers = nullptr;
        headers = curl_slist_append(headers, "Content-Type: application/json");
        headers = curl_slist_append(headers, ("X-Contest-Console: " + consoleId).c_str());
        headers = curl_slist_append(headers, ("X-Contest-Ts: " + ts).c_str());
        headers = curl_slist_append(headers, ("X-Contest-Nonce: " + n).c_str());
        headers = curl_slist_append(headers, ("X-Contest-Sig: " + snp_contest::toHex(sig.data(), sig.size())).c_str());
        std::string response;
        curl_easy_reset(curl);
        curl_easy_setopt(curl, CURLOPT_URL, (apiBase + path).c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWrite);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, std::min(timeout, 5L));
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "switch-hero-online/1");
        if (method == "POST") {
            curl_easy_setopt(curl, CURLOPT_POST, 1L);
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
        }
        const CURLcode rc = curl_easy_perform(curl);
        curl_slist_free_all(headers);
        if (rc != CURLE_OK) {
            res.error = curl_easy_strerror(rc);
            return res;
        }
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &res.status);
        res.body = json::parse(response, nullptr, false);
        if (res.body.is_discarded() || !res.body.is_object())
            res.body = json::object();
        if (res.body.contains("serverTime") && res.body["serverTime"].is_number())
            clockOffset = res.body["serverTime"].get<double>() - wallSeconds();
        if (!retried && res.status == 401 && res.body.value("error", "") == "clock_skew")
            return request(method, path, body, timeout, true);
        res.error = res.body.value("error", res.status >= 400 ? "http " + std::to_string(res.status) : "");
        return res;
    }

    // ── QR sessions ────────────────────────────────────────────────────────
    void requestQr(int slot) { // caller holds mx
        auto &s = slots[size_t(slot)];
        s.state = Slot::Requesting;
        s.session.clear(), s.code.clear(), s.qr.clear(), s.qrSize = 0, s.error.clear();
        const uint64_t gen = ++s.gen;
        enqueue([this, slot, gen] { startSession(slot, gen); });
    }
    void startSession(int slot, uint64_t gen) {
        {
            std::lock_guard<std::mutex> l(mx);
            if (slots[size_t(slot)].gen != gen)
                return; // dismissed before the worker got here: create nothing
        }
        const auto res = request("POST", "/api/switch-hero/console/session", json{{"slot", slot + 1}}.dump());
        std::lock_guard<std::mutex> l(mx);
        auto &s = slots[size_t(slot)];
        if (s.gen != gen)
            return;
        if (res.status != 200) {
            s.state = Slot::Failed;
            s.error = res.status == 0 ? "offline" : reason(res.error);
            return;
        }
        const std::string url = res.body.value("linkUrl", "");
        const auto qr = qrcodegen::QrCode::encodeText(url.c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
        s.session = res.body.value("sessionId", "");
        s.code = res.body.value("code", "");
        s.expiresAt = monoSeconds() + res.body.value("expiresIn", 600.0) - 5;
        s.qrSize = qr.getSize();
        s.qr.assign(size_t(s.qrSize * s.qrSize), false);
        for (int y = 0; y < s.qrSize; ++y)
            for (int x = 0; x < s.qrSize; ++x)
                s.qr[size_t(y * s.qrSize + x)] = qr.getModule(x, y);
        s.state = Slot::WaitingScan;
    }
    void poll(std::vector<std::pair<int, uint64_t>> targets) {
        for (auto [slot, gen] : targets) {
            std::string session;
            bool stale;
            {
                std::lock_guard<std::mutex> l(mx);
                const auto &s = slots[size_t(slot)];
                if (s.gen != gen || s.state != Slot::WaitingScan)
                    continue;
                session = s.session;
                stale = monoSeconds() > s.expiresAt;
            }
            if (stale) {
                std::lock_guard<std::mutex> l(mx);
                if (slots[size_t(slot)].gen == gen)
                    requestQr(slot); // a fresh code once this one runs out
                continue;
            }
            const auto res = request("GET", "/api/switch-hero/console/session/" + session, "");
            if (res.status != 200)
                continue;
            const std::string status = res.body.value("status", "");
            std::lock_guard<std::mutex> l(mx);
            auto &s = slots[size_t(slot)];
            if (s.gen != gen)
                continue;
            if (status == "linked") {
                s.state = Slot::Linked;
                s.name = res.body.value("displayName", "Player");
                s.lastActive = monoSeconds();
                if (s.held) {
                    s.held = false;
                    submitLocked(slot, s.heldRun, s.heldFinishedAt);
                }
            } else if (status == "expired" || status == "signed_out") {
                requestQr(slot);
            }
        }
        pollBusy = false;
    }

    // ── Scores ─────────────────────────────────────────────────────────────
    std::string pendingPath(const std::string &runId) const { return pendingDir + runId + ".json"; }
    bool writePending(const std::string &runId, const std::string &body) {
        const auto path = pendingPath(runId), tmp = path + ".tmp";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            out << body;
            out.flush();
            if (!out.good()) {
                std::remove(tmp.c_str());
                return false;
            }
        }
        if (std::rename(tmp.c_str(), path.c_str()) != 0) {
            std::remove(tmp.c_str());
            return false;
        }
        return true;
    }
    // Caller holds mx. Writes the run to pending/ first, so a crash or a dead
    // connection loses nothing the player chose to save.
    void submitLocked(int slot, const Run &run, double finishedAt) {
        auto &s = slots[size_t(slot)];
        const std::string runId = newRunId();
        json payload = json{{"sessionId", s.session},
                                      {"runId", runId},
                                      {"chartHash", run.chartHash},
                                      {"instrument", run.instrument == "Co-op" ? "guitarcoop" : lower(run.instrument)},
                                      {"difficulty", run.difficulty},
                                      {"score", run.score},
                                      {"stars", run.stars},
                                      {"accuracy", run.accuracy},
                                      {"fullCombo", run.fullCombo},
                                      {"notesHit", run.notesHit},
                                      {"notesTotal", run.notesTotal},
                                      {"maxStreak", run.maxStreak},
                                      {"durationMs", run.durationMs},
                                      {"players", run.players},
                                      {"hitWindow", run.hitWindow},
                                      {"finishedAt", static_cast<long long>(finishedAt)}};
        if (run.perfect >= 0) {
            payload["perfect"] = run.perfect;
            payload["great"] = run.great;
            payload["good"] = run.good;
        }
        const std::string body = payload.dump();
        s.runId = runId;
        s.lastActive = monoSeconds();
        if (!writePending(runId, body)) {
            s.save = Save::Rejected;
            s.saveMessage = "could not write to the SD card";
            return;
        }
        s.save = Save::Sending;
        enqueue([this, runId, body] { complete(runId, request("POST", "/api/switch-hero/console/score", body)); });
    }
    void complete(const std::string &runId, const Http &res) {
        const bool offline = transient(res);
        if (!offline)
            std::remove(pendingPath(runId).c_str()); // accepted, or refused for good
        std::lock_guard<std::mutex> l(mx);
        for (auto &s : slots) {
            if (s.runId != runId)
                continue;
            if (offline) {
                s.save = Save::Queued;
                s.saveMessage = "saved on the Switch\nuploads when back online";
            } else if (res.status == 200) {
                s.save = Save::Saved;
                s.songName = res.body.value("songName", "");
                s.rank = res.body.value("rank", 0);
                s.boardSize = res.body.value("boardSize", 0);
                s.overallRank = res.body.value("overallRank", 0);
                s.personalBest = res.body.value("personalBest", int64_t(0));
                s.newBest = res.body.value("newBest", false);
                s.saveMessage.clear();
            } else {
                s.save = Save::Rejected;
                s.saveMessage = reason(res.error);
                if (res.error == "session_signed_out" || res.error == "session_expired" || res.error == "not_linked") {
                    s.state = Slot::Off, s.name.clear(), s.session.clear();
                    ++s.gen;
                }
            }
        }
    }
    std::pair<int, int> retryPending() {
        std::vector<fs::path> files;
        std::error_code ec;
        for (const auto &e : fs::directory_iterator(pendingDir, ec))
            if (e.path().extension() == ".json")
                files.push_back(e.path());
        int queued = int(files.size()), rejected = 0;
        for (const auto &f : files) {
            std::ifstream in(f, std::ios::binary);
            std::ostringstream ss;
            ss << in.rdbuf();
            in.close();
            const auto res = request("POST", "/api/switch-hero/console/score", ss.str());
            complete(f.stem().string(), res);
            if (transient(res))
                break;
            --queued;
            if (res.status != 200)
                ++rejected;
        }
        return {queued, rejected};
    }
    // Decode into temporaries. Never publish a half-downloaded record list.
    bool loadStandings(const json &data) {
        try {
            if (!data.is_object() || data.at("version") != 1 || data.value("scoring", "") != "best-sum" || !data.at("charts").is_array() ||
                !data.at("records").is_array() || !data.at("serverTime").is_number_integer())
                return false;
            SyncView view;
            view.savedAt = data.at("serverTime").get<int64_t>();
            std::set<std::string> charts, featured;
            std::map<std::string, int> bests;
            for (const auto &key : data.at("charts")) {
                auto hash = key.get<std::string>();
                if (hash.size() != 64 || hash.find_first_not_of("0123456789abcdef") != std::string::npos ||
                    !charts.insert(hash).second)
                    return false;
            }
            for (const auto &run : data.at("records")) {
                auto hash = run.at("chartHash").get<std::string>();
                auto part = run.at("instrument").get<std::string>();
                int level = run.at("difficulty").get<int>(), score = run.at("score").get<int>();
                if (!charts.count(hash) || part.empty() || level < 0 || level > 3 || score < 1 ||
                    !bests.emplace(recordKey(hash, part, level), score).second)
                    return false;
            }
            auto players = [](const json &rows, std::vector<Leader> &out) {
                if (!rows.is_array() || rows.size() > 10)
                    return false;
                for (const auto &row : rows) {
                    Leader p{row.at("displayName").get<std::string>(), row.at("rank").get<int>(),
                             row.at("total").get<int64_t>(), row.at("songsPlayed").get<int>()};
                    if (p.rank < 1 || p.total < 1 || p.songs < 1)
                        return false;
                    out.push_back(std::move(p));
                }
                return true;
            };
            if (!players(data.at("overall"), view.overall))
                return false;
            const auto &season = data.at("season");
            if (!season.is_null()) {
                view.season = season.at("name").get<std::string>();
                if (view.season.empty() || !players(season.at("board"), view.seasonal) ||
                    !season.at("charts").is_array())
                    return false;
                for (const auto &hash : season.at("charts"))
                    if (!charts.count(hash.get<std::string>()) || !featured.insert(hash.get<std::string>()).second)
                        return false;
                if (featured.size() != 24)
                    return false;
            }
            view.charts = int(charts.size());
            view.records = int(bests.size());
            std::lock_guard<std::mutex> l(mx);
            view.busy = syncView.busy;
            syncView = std::move(view);
            cafeRecords = std::move(bests);
            seasonHashes = std::move(featured);
            rankedHashes = std::move(charts);
            rankedKnown = true;
            return true;
        } catch (const json::exception &) {
            return false;
        }
    }
    // Switch SD rename cannot overwrite an existing file. Keep the previous
    // snapshot until the new one has a final name, even across a power cut.
    bool saveSnapshot(const json &data) const {
        const auto path = dir + "standings.json", tmp = path + ".tmp", backup = path + ".previous";
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << data.dump();
        out.close();
        if (!out.good()) {
            std::remove(tmp.c_str());
            return false;
        }
        std::error_code ec;
        const bool hadCache = fs::exists(path, ec);
        if (hadCache) {
            std::remove(backup.c_str());
            if (std::rename(path.c_str(), backup.c_str()) != 0) {
                std::remove(tmp.c_str());
                return false;
            }
        }
        if (std::rename(tmp.c_str(), path.c_str()) != 0) {
            if (hadCache)
                std::rename(backup.c_str(), path.c_str());
            std::remove(tmp.c_str());
            return false;
        }
        std::remove(backup.c_str());
        return true;
    }
    void syncNow() {
        const auto counts = retryPending();
        const auto res = request("GET", "/api/switch-hero/console/sync", "");
        const bool ok = res.status == 200 && loadStandings(res.body);
        const bool stored = ok && saveSnapshot(res.body);
        std::lock_guard<std::mutex> l(mx);
        syncView.busy = false;
        syncView.fresh = ok;
        syncView.cacheError = ok && !stored;
        syncView.queued = counts.first;
        syncView.rejected = counts.second;
        songsFailed = !ok;
        retryBusy = false;
        songsBusy = false;
    }
    void fetchSongs() {
        const auto res = request("GET", "/api/switch-hero/console/songs", "");
        if (res.status == 200 && res.body.contains("songs") && res.body["songs"].is_array()) {
            std::set<std::string> hashes;
            for (const auto &song : res.body["songs"])
                if (song.is_object())
                    hashes.insert(song.value("chartHash", ""));
            std::lock_guard<std::mutex> l(mx);
            rankedHashes = std::move(hashes);
            rankedKnown = true;
            // Keep a copy: with no connection at start-up the QR is still offered.
            std::ofstream out(dir + "ranked.txt", std::ios::trunc);
            for (const auto &h : rankedHashes)
                out << h << '\n';
            songsFailed = false;
        } else
            songsFailed = true; // try again soon, not in ten minutes
        songsBusy = false;
    }
    void logoutLocked(int slot) {
        auto &s = slots[size_t(slot)];
        if (s.state == Slot::Linked && !s.session.empty()) {
            const std::string session = s.session;
            enqueue([this, session] {
                request("POST", "/api/switch-hero/console/session/" + session + "/logout", "{}", 3);
            });
        }
        // A run on screen keeps its result, but nothing more is saved for them.
        s.state = Slot::Off, s.name.clear(), s.session.clear(), s.code.clear(), s.qr.clear(), s.qrSize = 0;
        s.held = false;
        if (s.save == Save::WaitingScan)
            s.save = Save::None;
        ++s.gen;
    }
};

Service &Service::get() {
    static Service service;
    return service;
}
Service::~Service() { shutdown(); }

void Service::init(const std::string &dirIn, const std::string &sharedConfig) {
    impl = std::make_unique<Impl>();
    auto &m = *impl;
    m.dir = dirIn.empty() || dirIn.back() == '/' ? dirIn : dirIn + "/";
    m.pendingDir = m.dir + "pending/";
    std::error_code ec;
    fs::create_directories(m.pendingDir, ec);
    std::ifstream in(m.dir + "console.json");
    if (!in && !sharedConfig.empty())
        in = std::ifstream(sharedConfig);
    if (!in)
        return;
    const json cfg = json::parse(in, nullptr, false);
    if (cfg.is_discarded() || !cfg.is_object())
        return;
    m.apiBase = cfg.value("api_base", "https://sipnplay.cafe");
    m.consoleId = cfg.value("console_id", "");
    m.key = snp_contest::fromHex(cfg.value("key", ""));
    if (m.consoleId.empty() || m.key.size() < 16)
        return;
    {
        std::ifstream cached(m.dir + "ranked.txt");
        for (std::string line; std::getline(cached, line);)
            if (!line.empty())
                m.rankedHashes.insert(line), m.rankedKnown = true;
    }
    for (const char *name : {"standings.json", "standings.json.previous"}) {
        std::ifstream saved(m.dir + name);
        if (saved && m.loadStandings(json::parse(saved, nullptr, false)))
            break;
    }
    if (!netinit::acquire())
        return;
    curl_global_init(CURL_GLOBAL_DEFAULT); // reference counted; the downloader also calls it
    m.worker = std::thread([p = impl.get()] { p->run(); });
    m.enabled = true;
    sync();
}

void Service::shutdown() {
    if (!impl)
        return;
    if (impl->worker.joinable()) {
        {
            std::lock_guard<std::mutex> l(impl->mx);
            for (int i = 0; i < maxSlots; ++i)
                impl->logoutLocked(i);
        }
        {
            std::lock_guard<std::mutex> l(impl->jobMx);
            impl->stop = true;
        }
        impl->cv.notify_one();
        impl->worker.join();
        curl_global_cleanup();
        netinit::release();
    }
    impl.reset();
}

bool Service::enabled() const { return impl && impl->enabled; }

bool Service::ranked(const std::string &hash) const {
    if (!enabled() || hash.empty())
        return false;
    std::lock_guard<std::mutex> l(impl->mx);
    // Never heard from the server yet: offer it, and let the server decide.
    return !impl->rankedKnown || impl->rankedHashes.count(hash) > 0;
}

void Service::sync() {
    if (!enabled())
        return;
    auto &m = *impl;
    {
        std::lock_guard<std::mutex> l(m.mx);
        if (m.syncView.busy)
            return;
        m.syncView.busy = true;
    }
    m.lastSongs = monoSeconds();
    m.nextRetry = m.lastSongs + 60;
    m.nextSongs = m.lastSongs + 600;
    m.retryBusy = true;
    m.songsBusy = true;
    m.enqueue([p = impl.get()] { p->syncNow(); });
}

SyncView Service::standings() const {
    if (!enabled())
        return {};
    std::lock_guard<std::mutex> l(impl->mx);
    return impl->syncView;
}

int Service::cafeBest(const std::string &hash, const std::string &part, int level) const {
    if (!enabled())
        return 0;
    std::lock_guard<std::mutex> l(impl->mx);
    auto found = impl->cafeRecords.find(recordKey(hash, part, level));
    return found == impl->cafeRecords.end() ? 0 : found->second;
}

bool Service::seasonSong(const std::string &hash) const {
    if (!enabled())
        return false;
    std::lock_guard<std::mutex> l(impl->mx);
    return impl->seasonHashes.count(hash) != 0;
}

SlotView Service::view(int slot) const {
    SlotView v;
    if (!enabled() || slot < 0 || slot >= maxSlots)
        return v;
    std::lock_guard<std::mutex> l(impl->mx);
    const auto &s = impl->slots[size_t(slot)];
    v.state = s.state, v.name = s.name, v.error = s.error, v.qr = s.qr, v.qrSize = s.qrSize, v.code = s.code;
    v.save = s.save, v.saveMessage = s.saveMessage, v.songName = s.songName;
    v.rank = s.rank, v.boardSize = s.boardSize, v.overallRank = s.overallRank;
    v.personalBest = s.personalBest, v.newBest = s.newBest;
    return v;
}

bool Service::linked(int slot) const { return view(slot).state == Slot::Linked; }

void Service::offer(int slot, const Run &run) {
    if (!enabled() || slot < 0 || slot >= maxSlots)
        return;
    std::lock_guard<std::mutex> l(impl->mx);
    auto &s = impl->slots[size_t(slot)];
    s.save = Save::None, s.saveMessage.clear(), s.songName.clear(), s.runId.clear();
    s.rank = s.boardSize = s.overallRank = 0, s.personalBest = 0, s.newBest = false;
    const double finishedAt = impl->serverNow();
    if (s.state == Slot::Linked) {
        impl->submitLocked(slot, run, finishedAt);
        return;
    }
    s.held = true, s.heldRun = run, s.heldFinishedAt = finishedAt;
    s.save = Save::WaitingScan;
    if (s.state != Slot::Requesting && s.state != Slot::WaitingScan)
        impl->requestQr(slot);
}

void Service::dismiss(int slot) {
    if (!enabled() || slot < 0 || slot >= maxSlots)
        return;
    std::lock_guard<std::mutex> l(impl->mx);
    auto &s = impl->slots[size_t(slot)];
    s.held = false;
    s.save = Save::None, s.runId.clear();
    if (s.state != Slot::Linked) {
        // Not scanned: the run is dropped, and the code is closed on the
        // server so a late scan cannot link to a slot nobody is watching.
        if (!s.session.empty()) {
            const std::string session = s.session;
            impl->enqueue([p = impl.get(), session] {
                p->request("POST", "/api/switch-hero/console/session/" + session + "/logout", "{}", 3);
            });
        }
        s.state = Slot::Off, s.session.clear(), s.code.clear(), s.qr.clear(), s.qrSize = 0, s.error.clear();
        ++s.gen;
    }
}

void Service::logout(int slot) {
    if (!enabled() || slot < 0 || slot >= maxSlots)
        return;
    std::lock_guard<std::mutex> l(impl->mx);
    impl->logoutLocked(slot);
}

void Service::expireIdle(double seconds) {
    if (!enabled())
        return;
    const double t = monoSeconds();
    std::lock_guard<std::mutex> l(impl->mx);
    for (int i = 0; i < maxSlots; ++i) {
        const auto &s = impl->slots[size_t(i)];
        if (s.state == Slot::Linked && t - s.lastActive > seconds)
            impl->logoutLocked(i);
    }
}

void Service::tick() {
    if (!enabled())
        return;
    auto &m = *impl;
    const double t = monoSeconds();
    if (t >= m.nextPoll && !m.pollBusy) {
        m.nextPoll = t + 2;
        std::vector<std::pair<int, uint64_t>> targets;
        {
            std::lock_guard<std::mutex> l(m.mx);
            for (int i = 0; i < maxSlots; ++i)
                if (m.slots[size_t(i)].state == Slot::WaitingScan)
                    targets.emplace_back(i, m.slots[size_t(i)].gen);
        }
        if (!targets.empty()) {
            m.pollBusy = true;
            m.enqueue([p = impl.get(), targets] { p->poll(targets); });
        }
    }
    if (t >= m.nextRetry && !m.retryBusy) {
        m.nextRetry = t + 60;
        m.retryBusy = true;
        m.enqueue([p = impl.get()] {
            const auto counts = p->retryPending();
            std::lock_guard<std::mutex> l(p->mx);
            p->syncView.queued = counts.first;
            p->syncView.rejected += counts.second;
            p->retryBusy = false;
        });
    }
    if (!m.songsBusy && (t >= m.nextSongs || (m.songsFailed && t >= m.lastSongs + 30))) {
        m.nextSongs = t + 600, m.lastSongs = t;
        m.songsBusy = true;
        m.enqueue([p = impl.get()] { p->fetchSongs(); });
    }
}

} // namespace online
