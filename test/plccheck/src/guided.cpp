// The steps that need a person: the key, a download, the cable. Each says what to do, and sees by
// itself when it was done. Nothing here writes.

#include "checks.hpp"

#include "abcip.hpp"
#include "log.hpp"
#include "plc.hpp"
#include "report.hpp"

#include <algorithm>
#include <functional>
#include <map>

constexpr int LOOK_MS = 250;
constexpr int ANSWER_MS = 2000;
constexpr int CONNECT_MS = 3000;
constexpr int RETRY_MS = 500;
constexpr int CALM_MS = 5000;          // with nothing changing: the download is over
constexpr int SETTLE_S = 300;          // for a download, from its first sign
constexpr int BACK_S = 60;             // to read again once the PLC answers
constexpr int TOLD_MS = 10000;         // for the library to see what the status word shows
constexpr unsigned MODE_BITS = 0x0CF0; // of the status word, as we guess

// A connection of its own that asks for the status word and the change markers, and never waits.
struct Watch
{
    std::string address;
    Plc plc = {};
    bool connected = false;
    bool asked = false;
    bool asked_markers = false; // otherwise the identity
    int64_t asked_ms = 0;
    int64_t next_ms = 0;
    unsigned status_word = 0;
    bool have_word = false;
    int markers_status = -1;
    std::string markers;
    int64_t changed_ms = 0; // the markers, the connection
    int64_t connected_ms = 0;
    int lost = 0;
};

static void watch_start(Watch& watch, const std::string& address);
static void watch_tick(Watch& watch);
static void watch_drop(Watch& watch, int64_t now_ms);
static void watch_stop(Watch& watch);
static bool wait_for(Check& check, Watch& watch, int seconds, const std::function<bool()>& done);
static bool wait_ready(Check& check, Watch& watch);
static bool compare_all(Check& check, Tally& tally);
static const char* mode_name(BulkMode mode);
static void guide_key(Check& check, Watch& watch, const char* step, const char* turn,
                      BulkMode wanted);
static void guide_download(Check& check, Watch& watch);
static void guide_cable(Check& check, Watch& watch);

void guided_run(Check& check)
{
    Watch watch;
    watch_start(watch, check.options.address);
    if (check.options.guide_mode)
    {
        guide_key(check, watch, "key to PROG", "Turn the key to PROG.", BulkMode::PROGRAM);
        guide_key(check, watch, "key to RUN", "Turn the key back to RUN.", BulkMode::RUN);
    }
    if (check.options.guide_download)
    {
        guide_download(check, watch);
    }
    if (check.options.guide_cable)
    {
        guide_cable(check, watch);
    }
    watch_stop(watch);
}

// ---------------------------------------------------------------------------
//  Watching.
// ---------------------------------------------------------------------------

static void watch_start(Watch& watch, const std::string& address)
{
    watch.address = address;
    watch.plc.protocol = PROTO_ABCIP;
    watch.plc.sock = -1;
    snprintf(watch.plc.name, sizeof(watch.plc.name), "PLC");
    snprintf(watch.plc.address, sizeof(watch.plc.address), "%s", address.c_str());
}

static void watch_drop(Watch& watch, int64_t now_ms)
{
    if (watch.connected)
    {
        report_note("%lld: lost the connection: %s", (long long)now_ms, plc_last_error());
        watch.lost++;
        watch.changed_ms = now_ms;
    }
    abcip_drop(&watch.plc);
    watch.plc.connecting = 0;
    watch.connected = false;
    watch.asked = false;
    watch.next_ms = now_ms + RETRY_MS;
}

static void watch_tick(Watch& watch)
{
    int64_t now_ms = plc_monotonic_ms();
    if (!watch.connected)
    {
        if (!watch.plc.connecting && now_ms < watch.next_ms)
        {
            return;
        }
        bool starts = !watch.plc.connecting;
        int result = starts ? abcip_connect_begin(&watch.plc) : abcip_connect_poll(&watch.plc);
        watch.asked_ms = starts ? now_ms : watch.asked_ms;
        watch.plc.connecting = result == 0 ? 1 : 0;
        if (result < 0 || (result == 0 && now_ms - watch.asked_ms > CONNECT_MS))
        {
            watch_drop(watch, now_ms);
        }
        else if (result == 1)
        {
            watch.connected = true;
            watch.connected_ms = now_ms;
            watch.next_ms = now_ms;
            report_note("%lld: connected", (long long)now_ms);
        }
        return;
    }

    if (!watch.asked)
    {
        if (now_ms < watch.next_ms)
        {
            return;
        }
        watch.asked_markers = !watch.asked_markers;
        std::vector<uint8_t> message =
            watch.asked_markers ? reader_markers_message() : reader_identity_message();
        if (abcip_request_begin(&watch.plc, message.data(), (int)message.size()) < 0)
        {
            watch_drop(watch, now_ms);
            return;
        }
        watch.asked = true;
        watch.asked_ms = now_ms;
        return;
    }

    int status = 0;
    unsigned ext = 0;
    const unsigned char* data = nullptr;
    int size = 0;
    int ready = abcip_request_poll(&watch.plc, &status, &ext, &data, &size);
    if (ready < 0 || (ready == 0 && now_ms - watch.asked_ms > ANSWER_MS))
    {
        watch_drop(watch, now_ms);
        return;
    }
    if (ready == 0)
    {
        return;
    }
    watch.asked = false;
    watch.next_ms = now_ms + LOOK_MS / 2;
    std::string bytes((const char*)data, (size_t)std::max(size, 0));
    if (watch.asked_markers)
    {
        if (status != watch.markers_status || bytes != watch.markers)
        {
            report_note("%lld: change markers: status 0x%02X, %s", (long long)now_ms, status,
                        reader_hex(bytes).c_str());
            watch.markers_status = status;
            watch.markers = bytes;
            watch.changed_ms = now_ms;
        }
        return;
    }
    ReaderIdentity identity;
    std::vector<uint8_t> answer(bytes.begin(), bytes.end());
    if (status == 0 && reader_take_identity(answer, identity) &&
        (!watch.have_word || identity.status != watch.status_word))
    {
        report_note("%lld: status word 0x%04X", (long long)now_ms, identity.status);
        watch.status_word = identity.status;
        watch.have_word = true;
    }
}

static void watch_stop(Watch& watch)
{
    if (watch.connected)
    {
        abcip_disconnect(&watch.plc);
    }
    else
    {
        abcip_drop(&watch.plc);
    }
    watch.connected = false;
}

// False when the time is over, or Ctrl+C.
static bool wait_for(Check& check, Watch& watch, int seconds, const std::function<bool()>& done)
{
    int64_t end_ms = plc_monotonic_ms() + seconds * 1000LL;
    while (!stopping && plc_monotonic_ms() < end_ms)
    {
        watch_tick(watch);
        check_pass(check, 5);
        if (done())
        {
            return true;
        }
    }
    return false;
}

static bool wait_ready(Check& check, Watch& watch)
{
    return wait_for(check, watch, 20,
                    [&]
                    {
                        return watch.connected && watch.have_word && watch.markers_status >= 0 &&
                               bulk_status(check.poller.bulk).state == BulkState::READING;
                    });
}

// Every tag that can still be read, by number and by name.
static bool compare_all(Check& check, Tally& tally)
{
    // The connection may have died without a word meanwhile; asking something shows it.
    ReaderIdentity identity;
    std::string error;
    reader_identity(check.reader, identity, error);
    if (!check_reconnect(check, 20000))
    {
        tally.lost = true;
        return false;
    }
    std::vector<int> requests;
    for (size_t i = 0; i < check.picked.size(); i++)
    {
        requests.push_back((int)i);
    }
    check_compare(check, requests, tally);
    return tally.compared > 0 && tally.different == 0 && tally.unreadable == 0 && !tally.lost &&
           !stopping;
}

static const char* mode_name(BulkMode mode)
{
    constexpr const char* NAMES[] = { "unknown", "RUN", "PROGRAM", "FAULTED" };
    return NAMES[(int)mode];
}

// ---------------------------------------------------------------------------
//  The key.
// ---------------------------------------------------------------------------

static void guide_key(Check& check, Watch& watch, const char* step, const char* turn,
                      BulkMode wanted)
{
    if (stopping || !wait_ready(check, watch))
    {
        report_row(stopping ? Result::SKIPPED : Result::FAIL, step,
                   stopping ? "stopped" : "the PLC is not being read");
        return;
    }
    const BulkStatus& status = bulk_status(check.poller.bulk);
    if (status.mode == wanted)
    {
        report_row(Result::SKIPPED, step, "the library says %s already, from status word 0x%04X",
                   mode_name(wanted), watch.status_word);
        return;
    }
    unsigned before = watch.status_word;
    int64_t word_ms = 0;
    report_say("%s", turn);
    wait_for(check, watch, check.options.wait_s,
             [&]
             {
                 int64_t now_ms = plc_monotonic_ms();
                 if (word_ms == 0 && ((watch.status_word ^ before) & MODE_BITS) != 0)
                 {
                     word_ms = now_ms;
                 }
                 return status.mode == wanted || (word_ms != 0 && now_ms - word_ms > TOLD_MS);
             });
    if (status.mode == wanted)
    {
        wait_for(check, watch, 1, [&] { return watch.status_word != before; });
        Tally tally;
        bool same = compare_all(check, tally);
        report_row(same ? Result::PASS : Result::FAIL, step,
                   "the status word went from 0x%04X to 0x%04X, and the library says %s; %s",
                   before, watch.status_word, mode_name(wanted), check_tally_text(tally).c_str());
    }
    else if (stopping)
    {
        report_row(Result::SKIPPED, step, "stopped");
    }
    else if (watch.status_word != before)
    {
        report_row(Result::FAIL, step,
                   "the status word went from 0x%04X to 0x%04X, but the library says %s", before,
                   watch.status_word, mode_name(status.mode));
    }
    else
    {
        report_row(
            Result::SKIPPED, step,
            "nothing happened in %d s: the status word stayed 0x%04X. If the key was turned, "
            "then that word does not tell",
            check.options.wait_s, before);
    }
}

// ---------------------------------------------------------------------------
//  The download.
// ---------------------------------------------------------------------------

static void guide_download(Check& check, Watch& watch)
{
    constexpr const char* STEP = "download";
    if (stopping || !wait_ready(check, watch))
    {
        report_row(stopping ? Result::SKIPPED : Result::FAIL, STEP,
                   stopping ? "stopped" : "the PLC is not being read");
        return;
    }
    const BulkStatus& status = bulk_status(check.poller.bulk);
    std::map<std::string, std::string> types;
    for (const ReaderTag& tag : check.reader.tags)
    {
        types[tag.name] = reader_type_text(check.reader, tag);
    }
    auto shape = [&]
    {
        std::string all;
        for (const auto& [id, definition] : check.reader.definitions)
        {
            all += definition.name + std::to_string(definition.handle) + ":";
            for (const ReaderMember& member : definition.members)
            {
                all += member.name + std::to_string(member.type) + "@" +
                       std::to_string(member.offset) + ",";
            }
        }
        return all;
    };
    std::string shapes = shape();
    std::string markers = watch.markers;
    int lookups = status.lookups;
    int lost = watch.lost;
    int64_t sign_ms = 0;
    report_say("Download the changed program now. Put the key back to RUN when Studio asks.");
    bool began = wait_for(check, watch, check.options.wait_s,
                          [&]
                          {
                              return watch.markers != markers || watch.markers_status == 5 ||
                                     watch.lost > lost || status.state != BulkState::READING;
                          });
    if (!began)
    {
        report_row(Result::SKIPPED, STEP, "%s",
                   stopping ? "stopped" : "no sign of one: the change markers stayed the same");
        return;
    }
    sign_ms = plc_monotonic_ms();
    report_say("It has begun. Waiting until it is over.");
    bool over = wait_for(check, watch, SETTLE_S,
                         [&]
                         {
                             int64_t now_ms = plc_monotonic_ms();
                             return watch.connected && watch.markers_status == 0 &&
                                    now_ms - watch.changed_ms > CALM_MS &&
                                    status.state == BulkState::READING;
                         });
    double took_s = (double)(plc_monotonic_ms() - sign_ms) / 1000.0;
    if (!over)
    {
        report_row(stopping ? Result::SKIPPED : Result::FAIL, STEP,
                   stopping ? "stopped" : "the library was not reading again after %d s: %s",
                   SETTLE_S, status.error.c_str());
        return;
    }

    std::string error;
    if (!check_reconnect(check, 20000) || !reader_list(check.reader, error))
    {
        report_row(Result::FAIL, STEP, "can't list the tags after it: %s", error.c_str());
        return;
    }
    int changes = shapes != shape() ? 1 : 0;
    report_note("%s", changes > 0 ? "a UDT changed" : "no UDT changed");
    for (const ReaderTag& tag : check.reader.tags)
    {
        std::string type = reader_type_text(check.reader, tag);
        auto old = types.find(tag.name);
        if (old == types.end() || old->second != type)
        {
            report_note("%s: %s", tag.name.c_str(), old == types.end() ? "new" : "another type");
            changes++;
        }
        types.erase(tag.name);
    }
    for (const auto& [name, type] : types)
    {
        report_note("%s: gone", name.c_str());
        changes++;
    }
    bool noticed = status.lookups > lookups;
    bool marked = watch.markers != markers;
    int gone_wrong = 0; // tags that are there, and that the library says are not
    for (size_t i = 0; i < check.picked.size(); i++)
    {
        const BulkRequest& request = bulk_requests(check.poller.bulk)[i];
        bool there = reader_find(check.reader, check.picked[i]) != nullptr;
        gone_wrong += there && request.problem == BulkProblem::NOT_FOUND ? 1 : 0;
    }
    Tally tally;
    bool same = compare_all(check, tally);
    bool ok = same && gone_wrong == 0 && (noticed || !marked) && (marked || changes == 0);
    std::string text = check_tally_text(tally);
    report_row(
        stopping ? Result::SKIPPED
        : ok     ? Result::PASS
                 : Result::FAIL,
        STEP, "over after %.1f s; the markers %s, the library %s; %d changes to tags and UDTs; %s",
        took_s, marked ? "changed" : "stayed the same",
        noticed ? "looked everything up again" : "did not look again", changes, text.c_str());
}

// ---------------------------------------------------------------------------
//  The cable.
// ---------------------------------------------------------------------------

static void guide_cable(Check& check, Watch& watch)
{
    constexpr const char* STEP = "cable";
    if (stopping || !wait_ready(check, watch))
    {
        report_row(stopping ? Result::SKIPPED : Result::FAIL, STEP,
                   stopping ? "stopped" : "the PLC is not being read");
        return;
    }
    const Poller& poller = check.poller;
    const BulkStatus& status = bulk_status(poller.bulk);
    auto good_leaves = [&]
    {
        int good = 0;
        for (const BulkLeaf& leaf : bulk_leaves(poller.bulk))
        {
            good += leaf.value.good ? 1 : 0;
        }
        return good;
    };
    report_say("Pull the network cable.");
    if (!wait_for(check, watch, check.options.wait_s,
                  [&] { return status.state != BulkState::READING; }))
    {
        report_row(Result::SKIPPED, STEP, "%s",
                   stopping ? "stopped" : "the connection never went away");
        return;
    }
    bool cleared = wait_for(check, watch, 10, [&] { return good_leaves() == 0; });
    int left = good_leaves();
    report_say("Noticed. Put the cable back in.");
    if (!wait_for(check, watch, check.options.wait_s, [&] { return watch.connected; }))
    {
        report_row(stopping ? Result::SKIPPED : Result::FAIL, STEP,
                   stopping ? "stopped" : "the PLC did not answer again in %d s",
                   check.options.wait_s);
        return;
    }
    std::vector<int> before = poller.updates;
    bool back = wait_for(check, watch, BACK_S,
                         [&]
                         {
                             bool all = status.state == BulkState::READING;
                             for (size_t i = 0; i < check.picked.size() && all; i++)
                             {
                                 all = poller.updates[i] > before[i] ||
                                       bulk_requests(poller.bulk)[i].leaf_count == 0;
                             }
                             return all;
                         });
    double took_s = (double)(plc_monotonic_ms() - watch.connected_ms) / 1000.0;
    Tally tally;
    bool same = back && compare_all(check, tally);
    report_row(stopping                  ? Result::SKIPPED
               : back && same && cleared ? Result::PASS
                                         : Result::FAIL,
               STEP, "%s%s; %s",
               cleared ? "no value stayed good without it" : "values stayed good",
               cleared ? "" : (" without it: " + std::to_string(left)).c_str(),
               back ? ("read again " + std::to_string((int)(took_s * 1000)) +
                       " ms after the PLC answered; " + check_tally_text(tally))
                          .c_str()
                    : "the library did not read again within a minute");
}
