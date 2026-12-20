// Sip n Play online leaderboard: opt-in per guitar slot.
//
// A run reaches the server only for a slot whose player scanned the QR and
// linked their sipnplay.cafe account. Linked slots stay signed in (every later
// ranked song saves automatically) until the player logs out, the game closes,
// or nobody on that slot finishes a song for a while. Contract with the server:
// docs/online-leaderboard-api.md. All network work runs on one worker thread.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace online {

constexpr int maxSlots = 4;

struct Run {
    std::string chartHash, instrument;
    int difficulty = 3, score = 0, stars = 0, accuracy = 0;
    bool fullCombo = false;
    int notesHit = 0, notesTotal = 0, maxStreak = 0;
    int64_t durationMs = 0;
    int players = 1, hitWindow = 1;
    int perfect = -1, great = -1, good = -1;
};

enum class Slot { Off, Requesting, WaitingScan, Linked, Failed };
enum class Save { None, WaitingScan, Sending, Saved, Queued, Rejected };

struct Leader {
    std::string name;
    int rank = 0;
    int64_t total = 0;
    int songs = 0;
};

struct SyncView {
    bool busy = false, fresh = false, cacheError = false;
    int charts = 0, records = 0, queued = 0, rejected = 0;
    int64_t savedAt = 0;
    std::string season;
    std::vector<Leader> overall, seasonal;
};

struct SlotView {
    Slot state = Slot::Off;
    std::string name;         // linked player's public name
    std::string error;        // why the QR could not be shown
    std::vector<bool> qr;     // row-major modules, qrSize * qrSize
    int qrSize = 0;
    std::string code;         // the six letters, for typing in at sipnplay.cafe/hs
    Save save = Save::None;   // the run offered on the results screen
    std::string saveMessage;
    std::string songName;
    int rank = 0, boardSize = 0, overallRank = 0;
    int64_t personalBest = 0;
    bool newBest = false;
};

// SHA-256 (hex) of the chart file the game plays: the board key on the server.
std::string chartHash(const std::filesystem::path &chartFile);

class Service {
  public:
    static Service &get();
    // `dir` holds pending/ and ranked.txt, and console.json ({api_base,
    // console_id, key}); without one there, `sharedConfig` (the cafe's
    // snp-contest key) is read. No usable key leaves the service off: no QR,
    // no network.
    void init(const std::string &dir, const std::string &sharedConfig = "");
    void shutdown(); // logs every linked slot out (best effort) and stops the worker
    bool enabled() const;

    // The server's ranked chart list, refreshed now and then.
    bool ranked(const std::string &chartHash) const;

    // Launch and manual refresh share the same worker. Only signed-in
    // pending runs are retried. Local bests are never attributed to a guest.
    void sync();
    SyncView standings() const;
    int cafeBest(const std::string &hash, const std::string &part, int difficulty) const;
    bool seasonSong(const std::string &hash) const;
    SlotView view(int slot) const;
    bool linked(int slot) const;
    // Results screen: a linked slot saves the run now; any other slot shows a
    // QR and saves it only if the player scans before dismiss().
    void offer(int slot, const Run &run);
    // Leaving the results screen: an unscanned run is dropped, never sent.
    void dismiss(int slot);
    void logout(int slot);
    // Signs out slots idle longer than `seconds` (a walked-away player).
    void expireIdle(double seconds);
    void tick();

    ~Service();

  private:
    Service() = default;
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace online
