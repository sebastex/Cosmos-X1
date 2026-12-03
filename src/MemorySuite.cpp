// Stage 1 memory suite (spec Section 10): the checks that make Stage 1 a foundation for
// Stage 2. Every test runs the same protocol on a learning matrix and on an identical
// matrix that never learns, and passes only if learning makes recall measurably more
// specific. Bars are fixed in advance.

#include <map>
#include <chrono>
#include <cmath>
#include <fstream>
#include <sstream>
#include <numeric>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "ncm/Experiments.hpp"
#include "ncm/Lab.hpp"
#include "ncm/WordLists.hpp"

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

namespace ncm {
namespace {

// The most memory the program has held so far (peak resident set), in MB.
double peakMemoryMB() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc)) return double(pmc.PeakWorkingSetSize) / 1e6;
    return 0.0;
#else
    struct rusage ru{};
    getrusage(RUSAGE_SELF, &ru);
    return double(ru.ru_maxrss) / 1e3; // kB on Linux
#endif
}

using lab::Session;
using lab::Specificity;

// Test durations in 1D ticks, all multiplied by the test time scale (setTestTimeScale): a
// bigger matrix takes longer to settle, so tests of scale invariance stretch them with size.
uint64_t kStore = 120; // per stored item
uint64_t kGap = 60;    // silence between items
uint64_t kCue = 60;    // per cue
double gScale = 1.0;
uint64_t T(uint64_t ticks) { return uint64_t(double(ticks) * gScale + 0.5); }
constexpr float kCueFraction = 0.4f;
constexpr double kBar = 0.05;    // required specificity gain over the untrained twin

using Patterns = std::vector<std::vector<double>>;

Patterns storeAll(Session& s, const std::vector<std::string>& items, uint64_t storeTicks) {
    Patterns stored;
    for (const auto& item : items) {
        stored.push_back(s.present(item, storeTicks, 1.0f, true, storeTicks / 2));
        s.silence(kGap, true);
    }
    return stored;
}

Patterns recallAll(Session& s, const std::vector<std::string>& items, float fraction = kCueFraction) {
    Patterns recalled;
    for (const auto& item : items) {
        recalled.push_back(s.present(item, kCue, fraction, false, kCue / 2));
        s.silence(kGap, false);
    }
    return recalled;
}

struct Comparison {
    Specificity learned, untrained;
    double gain() const { return learned.margin - untrained.margin; }
    bool pass() const { return learned.identifies && gain() >= kBar; }
};

void printComparison(const char* label, const Comparison& c) {
    std::printf("  %-34s learned margin %+.3f (identifies all: %s) vs untrained %+.3f -> gain %+.3f (need >= %+.3f): %s\n",
                label, c.learned.margin, c.learned.identifies ? "yes" : "NO", c.untrained.margin, c.gain(), kBar,
                c.pass() ? "PASS" : "FAIL");
}

// Store the items, then cue each with a partial fingerprint, on both twins.
Comparison storeAndRecall(const Config& cfg, const std::vector<std::string>& items, uint64_t storeTicks = kStore) {
    Comparison c;
    for (int learning = 1; learning >= 0; --learning) {
        Session s(cfg, learning == 1);
        const Patterns stored = storeAll(s, items, storeTicks);
        const Patterns recalled = recallAll(s, items);
        (learning ? c.learned : c.untrained) = lab::specificity(lab::similarityMatrix(recalled, stored));
    }
    return c;
}

} // namespace

void setTestTimeScale(double scale) {
    gScale = scale > 0.0 ? scale : 1.0;
    kStore = T(120);
    kGap = T(60);
    kCue = T(60);
}

// CP3: with many memories stored, a fragment brings back its own memory, not a neighbour's.
int runCapacityTest(const Config& cfg) {
    const std::vector<std::string> items = {"a", "k", "z", "m", "q", "e", "t", "w"};
    std::printf("CP3 capacity: %zu memories stored, each recalled from a %.0f%% cue\n", items.size(), 100.0 * kCueFraction);
    const Comparison c = storeAndRecall(cfg, items);
    printComparison("8 memories:", c);
    return c.pass() ? 0 : 3;
}

// CP4: how much exposure a new memory needs. Passes if the memory is already usable after
// a short exposure (30 ticks, about 11 learning steps).
int runEfficiencyTest(const Config& cfg) {
    const std::vector<std::string> items = {"a", "k", "z"};
    std::printf("CP4 efficiency: memory strength after short and long exposure\n");
    bool shortPass = false;
    // (120 ticks is the recall test's own exposure, so it is not repeated here.)
    for (uint64_t ticks : {T(15), T(30), T(60)}) {
        const Comparison c = storeAndRecall(cfg, items, ticks);
        char label[64];
        std::snprintf(label, sizeof(label), "exposure %llu ticks:", (unsigned long long)ticks);
        printComparison(label, c);
        if (ticks == T(30)) shortPass = c.pass();
    }
    std::printf("  memory usable after 30 ticks: %s\n", shortPass ? "PASS" : "FAIL");
    return shortPass ? 0 : 3;
}

// CP5: memories formed from streamed text (one character per tick, as language arrives).
int runStreamedTest(const Config& cfg) {
    const std::vector<std::string> items = {"apple ", "river ", "stone "};
    std::printf("CP5 streamed text: words streamed letter by letter, recalled from %.0f%% cues\n", 100.0 * kCueFraction);
    Comparison c;
    std::vector<std::vector<double>> sims[2];
    double selfFlow[3] = {}, crossFlow[3] = {};
    for (int learning = 1; learning >= 0; --learning) {
        Session s(cfg, learning == 1);
        const Patterns stored = storeAll(s, items, kStore);
        if (learning == 1)
            for (size_t k = 0; k < 3; ++k) {
                selfFlow[k] = s.flow(stored[k], stored[k]);
                for (size_t j = 0; j < 3; ++j)
                    if (j != k) crossFlow[k] = std::max(crossFlow[k], s.flow(stored[k], stored[j]));
            }
        const Patterns recalled = recallAll(s, items);
        sims[learning] = lab::similarityMatrix(recalled, stored);
        (learning ? c.learned : c.untrained) = lab::specificity(sims[learning]);
    }
    printComparison("streamed words:", c);
    // Diagnostics: which stored word each cue resembles, and the learned links within and
    // between words (stored pattern -> stored pattern).
    for (int l = 1; l >= 0; --l) {
        std::printf("  diagnostic, %s: cue vs stored (apple river storm)\n", l ? "learned" : "untrained");
        for (size_t k = 0; k < 3; ++k)
            std::printf("    %-6s %.3f %.3f %.3f\n", items[k].c_str(), sims[l][k][0], sims[l][k][1], sims[l][k][2]);
    }
    std::printf("  diagnostic, stored links within each word: %.4f %.4f %.4f; strongest into another word: %.4f %.4f %.4f\n",
                selfFlow[0], selfFlow[1], selfFlow[2], crossFlow[0], crossFlow[1], crossFlow[2]);
    return c.pass() ? 0 : 3;
}

// CP6: continual learning. Old memories are stored and recalled, then new ones are learned,
// then everything is recalled. Old memories must survive the new learning, and both old
// and new must be specific.
int runContinualTest(const Config& cfg) {
    const std::vector<std::string> oldItems = {"a", "k", "z"};
    const std::vector<std::string> newItems = {"m", "q", "e"};
    std::vector<std::string> all = oldItems;
    all.insert(all.end(), newItems.begin(), newItems.end());
    std::printf("CP6 continual learning: learn 3, recall, learn 3 more, recall all 6\n");

    Comparison before, afterOld, afterNew, afterOldOnly;
    std::vector<std::vector<double>> simAfter[2], simBefore[2]; // [untrained, learned]
    double selfBefore[3] = {}, selfAfter[3] = {}, crossAfter[3] = {}; // learned twin: stored links
    for (int learning = 1; learning >= 0; --learning) {
        Session s(cfg, learning == 1);
        Patterns stored = storeAll(s, oldItems, kStore);
        if (learning == 1)
            for (size_t k = 0; k < 3; ++k) selfBefore[k] = s.flow(stored[k], stored[k]);
        const Patterns recalledBefore = recallAll(s, oldItems);
        const Patterns storedNew = storeAll(s, newItems, kStore);
        stored.insert(stored.end(), storedNew.begin(), storedNew.end());
        if (learning == 1)
            for (size_t k = 0; k < 3; ++k) {
                selfAfter[k] = s.flow(stored[k], stored[k]);
                for (size_t j = 3; j < 6; ++j) crossAfter[k] = std::max(crossAfter[k], s.flow(stored[k], stored[j]));
            }
        const Patterns recalledAll = recallAll(s, all);

        Patterns oldStored(stored.begin(), stored.begin() + 3);
        (learning ? before.learned : before.untrained) =
            lab::specificity(lab::similarityMatrix(recalledBefore, oldStored));
        const auto sim = lab::similarityMatrix(recalledAll, stored);
        simAfter[learning] = sim;
        simBefore[learning] = lab::similarityMatrix(recalledBefore, oldStored);
        (learning ? afterOld.learned : afterOld.untrained) = lab::specificity(sim, {0, 1, 2});
        (learning ? afterNew.learned : afterNew.untrained) = lab::specificity(sim, {3, 4, 5});
        // Diagnostic: old cues against the old memories only (the same competitors as before),
        // which separates erasure of old memories from interference by the new ones.
        std::vector<std::vector<double>> oldOnly;
        for (size_t k = 0; k < 3; ++k) oldOnly.emplace_back(sim[k].begin(), sim[k].begin() + 3);
        (learning ? afterOldOnly.learned : afterOldOnly.untrained) = lab::specificity(oldOnly);
    }
    printComparison("old memories, before new learning:", before);
    printComparison("old memories, after new learning:", afterOld);
    printComparison("new memories:", afterNew);
    std::printf("  diagnostic, stored links of each old memory (own pattern -> itself), before -> after new learning:");
    for (size_t k = 0; k < 3; ++k) std::printf("  %.4f -> %.4f", selfBefore[k], selfAfter[k]);
    std::printf("\n  diagnostic, strongest link from each old memory into a new one:");
    for (size_t k = 0; k < 3; ++k) std::printf("  %.4f", crossAfter[k]);
    std::printf("\n");
    // Diagnostic: which stored memory each old cue resembles, before and after new learning.
    const char* names[6] = {"a", "k", "z", "m", "q", "e"};
    for (int l = 1; l >= 0; --l) {
        std::printf("  diagnostic, %s: old cue vs stored  (before: a k z | after: a k z m q e)\n",
                    l ? "learned" : "untrained");
        for (size_t k = 0; k < 3; ++k) {
            std::printf("    cue %s  before", names[k]);
            for (size_t j = 0; j < 3; ++j) std::printf(" %.3f", simBefore[l][k][j]);
            std::printf("  | after");
            for (size_t j = 0; j < 6; ++j) std::printf(" %.3f", simAfter[l][k][j]);
            std::printf("\n");
        }
    }
    printComparison("  diagnostic, old vs old only:", afterOldOnly);
    std::printf("  diagnostic: erasure %+.3f (old vs old only), interference from new memories %+.3f\n",
                before.learned.margin - afterOldOnly.learned.margin,
                afterOldOnly.learned.margin - afterOld.learned.margin);
    const double forgetting = before.learned.margin - afterOld.learned.margin;
    const bool keeps = forgetting <= 0.05;
    std::printf("  forgetting of old memories: %+.3f (need <= +0.050): %s\n", forgetting, keeps ? "PASS" : "FAIL");
    return (before.pass() && afterOld.pass() && afterNew.pass() && keeps) ? 0 : 3;
}

// CP7 (early order check; order proper is Stage 2): after learning "a then k" and
// "z then m", cueing the first item of a pair should evoke the second more than cueing the
// second evokes the first, beyond what an untrained twin shows. The evoked item is read in
// the 30 ticks right after the cue: sequence memory plays forward once the cue ends (while
// the cue is shown its own item dominates). The reading during the cue is still printed.
int runOrderTest(const Config& cfg) {
    // Three independent sessions of two pairs each (fresh matrices, different letters),
    // averaged: with one session of two pairs, chance asymmetries between the items (visible
    // in the untrained twin, about +-0.05) exceeded the bar. Each session is the same task.
    const std::vector<std::vector<std::pair<std::string, std::string>>> sets = {
        {{"a", "k"}, {"z", "m"}}, {{"q", "e"}, {"t", "w"}}, {{"b", "p"}, {"r", "s"}}};
    std::printf("CP7 early order check: 3 sessions, each learns two pairs (first then second), cue each item\n");

    double orderSignal[2] = {0.0, 0.0}; // [untrained, learned]: mean (forward - backward)
    double storedForward = 0.0, storedBackward = 0.0;   // diagnostic: learned links, learned twin
    double afterForward[2] = {0.0, 0.0}, afterSignal[2] = {0.0, 0.0}; // right after the cue
    double afterSpecific[2] = {0.0, 0.0}; // own partner minus the other pair's second item
    double forward[2] = {0.0, 0.0};
    const double share = 1.0 / double(sets.size());
    for (const auto& pairs : sets)
    for (int learning = 1; learning >= 0; --learning) {
        Session s(cfg, learning == 1);
        for (int rep = 0; rep < 3; ++rep)
            for (const auto& [first, second] : pairs) {
                s.present(first, T(40), 1.0f, true, UINT64_MAX);
                s.present(second, T(40), 1.0f, true, UINT64_MAX);
                s.silence(T(40), true);
            }
        // Clean reference pattern for every item: encoding mode (as the other checks store
        // their references) with learning paused. In recall mode the learned forward link
        // leaked the second item into the first item's reference (audit 2026-09-27).
        auto reference = [&](const std::string& item) {
            s.setLearning(false);
            auto p = s.present(item, T(40), 1.0f, true, T(20));
            s.silence(kGap, true);
            s.setLearning(learning == 1);
            return p;
        };
        std::vector<std::vector<double>> refFirst, refSecond;
        for (const auto& [first, second] : pairs) {
            refFirst.push_back(reference(first));
            refSecond.push_back(reference(second));
        }
        double sumForward = 0.0, sumSignal = 0.0;
        for (size_t pi = 0; pi < pairs.size(); ++pi) {
            const auto& [first, second] = pairs[pi];
            const auto& pFirst = refFirst[pi];
            const auto& pSecond = refSecond[pi];
            const auto& pOtherSecond = refSecond[(pi + 1) % pairs.size()];
            if (learning == 1) {
                storedForward += share * s.flow(pFirst, pSecond) / double(pairs.size());
                storedBackward += share * s.flow(pSecond, pFirst) / double(pairs.size());
            }
            const auto cueFirst = s.present(first, T(30), kCueFraction, false, T(15));
            const auto afterFirst = s.silence(T(30), false, 0);
            s.silence(kGap - T(30), false);
            const auto cueSecond = s.present(second, T(30), kCueFraction, false, T(15));
            const auto afterSecond = s.silence(T(30), false, 0);
            s.silence(kGap - T(30), false);
            const double aFwd = lab::cosine(afterFirst, pSecond);
            afterForward[learning] += share * aFwd / double(pairs.size());
            afterSignal[learning] += share * (aFwd - lab::cosine(afterSecond, pFirst)) / double(pairs.size());
            // The evoked item must be the cue's own partner, not any item that followed something.
            afterSpecific[learning] += share * (aFwd - lab::cosine(afterFirst, pOtherSecond)) / double(pairs.size());
            const double fwd = lab::cosine(cueFirst, pSecond);
            const double bwd = lab::cosine(cueSecond, pFirst);
            sumForward += fwd;
            sumSignal += fwd - bwd;
        }
        forward[learning] += share * sumForward / double(pairs.size());
        orderSignal[learning] += share * sumSignal / double(pairs.size());
    }
    const double fwdGain = afterForward[1] - afterForward[0];
    const double orderGain = afterSignal[1] - afterSignal[0];
    const double specificGain = afterSpecific[1] - afterSpecific[0];
    const bool pass = fwdGain >= 0.02 && orderGain >= 0.02 && specificGain >= 0.02;
    std::printf("  cue of first item evokes second: learned %.3f vs untrained %.3f (gain %+.3f, need >= +0.020)\n",
                afterForward[1], afterForward[0], fwdGain);
    std::printf("  forward minus backward:          learned %+.3f vs untrained %+.3f (gain %+.3f, need >= +0.020)\n",
                afterSignal[1], afterSignal[0], orderGain);
    std::printf("  own partner minus other pair's second: learned %+.3f vs untrained %+.3f (gain %+.3f, need >= +0.020)\n",
                afterSpecific[1], afterSpecific[0], specificGain);
    std::printf("  diagnostic, during the cue: first evokes second %.3f vs untrained %.3f (gain %+.3f); "
                "forward minus backward %+.3f vs %+.3f (gain %+.3f)\n",
                forward[1], forward[0], forward[1] - forward[0], orderSignal[1], orderSignal[0],
                orderSignal[1] - orderSignal[0]);
    std::printf("  diagnostic, stored links: first->second %.4f, second->first %.4f (ratio %.2f)\n",
                storedForward, storedBackward, storedBackward > 0.0 ? storedForward / storedBackward : 0.0);
    std::printf("  early order signal: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 3;
}

int runMemorySuite(const Config& cfg, bool earlyExit) {
    struct Entry {
        const char* name;
        int code;
    };
    std::vector<Entry> results;
    RecallOptions ro;
    std::printf("=== CP2 recall ===\n");
    double recallGain = 0.0;
    results.push_back({"CP2 recall (3 memories)", runRecallTest(cfg, ro, &recallGain)});
    if (earlyExit && recallGain < -0.02) {
        std::printf("\nsuite stopped early: learning makes recall worse than an untrained matrix (gain %+.3f)\n",
                    recallGain);
        return 3;
    }
    std::printf("\n=== CP3 ===\n");
    results.push_back({"CP3 capacity (8 memories)", runCapacityTest(cfg)});
    std::printf("\n=== CP4 ===\n");
    results.push_back({"CP4 efficiency", runEfficiencyTest(cfg)});
    // Word memory (2026-10-01): the honest pair test (8 word pairs, true recall of the partner).
    // The earlier streamed-word (CP5) and completion (CP5b) checks could be passed by the echo of
    // the cue alone (an untrained matrix scored as well), so they are diagnostics now.
    std::printf("\n=== CP5w ===\n");
    results.push_back({"CP5w word pairs (8)", runPairLoadTest(cfg, 8)});
    std::printf("\n=== CP6 ===\n");
    results.push_back({"CP6 continual learning", runContinualTest(cfg)});
    std::printf("\n=== CP6b ===\n");
    results.push_back({"CP6b retention (8+16)", runRetentionTest(cfg)});
    std::printf("\n=== CP7 ===\n");
    results.push_back({"CP7 early order", runOrderTest(cfg)});

    bool all = true;
    std::printf("\n=== Stage 1 memory suite summary ===\n");
    for (const auto& e : results) {
        std::printf("  %-28s %s\n", e.name, e.code == 0 ? "PASS" : "FAIL");
        all = all && e.code == 0;
    }
    return all ? 0 : 3;
}

} // namespace ncm

namespace ncm {

// Diagnostic: store one item, then hold its full input in recall mode and follow the 3D state
// tick by tick (similarity to the stored pattern, active voxels, total activity), on the
// learning matrix and its untrained twin. Shows whether recall starts right and drifts, or
// whether learned connections change the pattern from the start.
int runDriftTest(const Config& cfg, const std::string& item, uint64_t learnAfter) {
    std::printf("Recall drift: \"%s\" stored %llu ticks, then full input in recall mode\n", item.c_str(),
                (unsigned long long)kStore);
    std::vector<std::vector<std::string>> rows(2);
    for (int learning = 1; learning >= 0; --learning) {
        Session s(cfg, learning == 1);
        std::vector<double> stored;
        if (learnAfter > 0) { // diagnostic: no learning while the arrival wave passes
            s.setLearning(false);
            s.present(item, learnAfter, 1.0f, true, UINT64_MAX);
            s.setLearning(learning == 1);
            stored = s.present(item, kStore - learnAfter, 1.0f, true, kStore / 2 - std::min(learnAfter, kStore / 2));
        } else {
            stored = s.present(item, kStore, 1.0f, true, kStore / 2);
        }
        s.silence(kGap, true);
        for (uint64_t t = 0; t < kCue; ++t) {
            std::vector<double> now;
            s.present(item, 1, 1.0f, false, 0);
            s.accumulate(now);
            // Where the recalled activity differs from the stored pattern: activity on channels
            // that were silent in the stored pattern ("outside"), and the similarity on the
            // stored pattern's own channels (the shape of the pattern where it should be).
            double total = 0.0, outside = 0.0, dot = 0.0, nn = 0.0, ns = 0.0;
            for (size_t i = 0; i < now.size(); ++i) {
                total += now[i];
                if (stored[i] <= 0.0) {
                    outside += now[i];
                } else {
                    dot += now[i] * stored[i];
                    nn += now[i] * now[i];
                    ns += stored[i] * stored[i];
                }
            }
            if (t % 5 == 4) {
                char line[128];
                std::snprintf(line, sizeof(line), "sim %.3f outside %4.1f%% shape %.3f total %6.1f",
                              lab::cosine(now, stored), total > 0.0 ? 100.0 * outside / total : 0.0,
                              (nn > 0.0 && ns > 0.0) ? dot / std::sqrt(nn * ns) : 0.0, total);
                rows[learning].push_back(line);
            }
        }
    }
    // Amplitude of 3D activity while the item is held (untrained twin): the strongest channel
    // per voxel, per field. A voxel counts as firing from the active level (0.5).
    {
        Session s(cfg, false);
        s.present(item, kStore, 1.0f, false, UINT64_MAX);
        const auto& v = s.matrix().voxelState();
        const size_t perField = v.size() / kFields;
        std::printf("  amplitude while held (untrained): strongest channel per voxel\n");
        for (uint32_t f = 0; f < kFields; ++f) {
            float top = 0.0f;
            size_t above[4] = {};
            const float levels[4] = {0.01f, 0.05f, 0.1f, 0.5f};
            for (size_t i = f * perField; i < (f + 1) * perField; i += C3) {
                float strongest = 0.0f;
                for (uint32_t c = 0; c < C3; ++c) strongest = std::max(strongest, v[i + c]);
                top = std::max(top, strongest);
                for (int k = 0; k < 4; ++k) above[k] += strongest >= levels[k];
            }
            std::printf("    field %u: max %.3f; voxels >= 0.01: %zu, >= 0.05: %zu, >= 0.1: %zu, >= 0.5: %zu (of %zu)\n",
                        f, top, above[0], above[1], above[2], above[3], perField / C3);
        }
    }
    std::printf("  tick  %-38s %s\n", "learned", "untrained");
    for (size_t k = 0; k < rows[0].size(); ++k)
        std::printf("  %4zu  %-38s %s\n", 5 * (k + 1), rows[1][k].c_str(), rows[0][k].c_str());
    return 0;
}

// Diagnostic: context coding. Streams each word (no learning) and averages the 3D state at
// the ticks where the shared letter 'e' (or the space) is the current input. If "e in apple"
// and "e in river" give nearly the same pattern, the matrix has no context for shared letters
// and Hebbian association from them cannot stay word-specific. Printed per field, with the
// same word's two halves as a reliability reference.
int runContextTest(const Config& cfg) {
    const std::vector<std::string> words = {"apple ", "river ", "stone "};
    const char shared[2] = {'e', ' '};
    std::printf("Context coding: 3D state when a shared letter is current, compared across words\n");
    for (char letter : shared) {
        std::vector<std::vector<double>> first(3), second(3);
        for (size_t w = 0; w < words.size(); ++w) {
            Session s(cfg, false);
            const std::string& text = words[w];
            for (uint64_t t = 0; t < 240; ++t) {
                const char c = text[t % text.size()];
                const auto& fp = s.codebook().fingerprint(char32_t(uint8_t(c)));
                s.tick(&fp, &fp, false);
                if (t >= 60 && c == letter) s.accumulate(t < 150 ? first[w] : second[w]);
            }
        }
        const size_t perField = first[0].size() / kFields;
        std::printf("  letter '%c':\n", letter == ' ' ? '_' : letter);
        for (uint32_t f = 0; f < kFields; ++f) {
            const size_t b = f * perField, e = (f + 1) * perField;
            double self = 0.0, cross = 0.0;
            int nc = 0;
            for (size_t w = 0; w < 3; ++w) {
                self += lab::cosine(first[w], second[w], b, e) / 3.0;
                for (size_t v = 0; v < 3; ++v)
                    if (v != w) {
                        cross += lab::cosine(first[w], second[v], b, e);
                        ++nc;
                    }
            }
            std::printf("    field %u: same word %.3f, different words %.3f\n", f, self, cross / nc);
        }
    }
    return 0;
}

// Memory profile (harsher, more informative than the pass/fail checks): what recall actually
// produces. A: recall of 8 memories from 20/40/60/80% cues (accuracy = share of cues whose best
// match is their own memory). B: conflicting cues (40% of one memory + 40% of another): clean
// choice or blend. C: are intrusions between memories related to how similar their inputs
// were (generalization) or unrelated (noise)? D: forgetting curve of 8 memories while 4, 8 and
// 16 more are learned. Learning matrix vs untrained twin throughout.
namespace {

struct RecallStats {
    double accuracy = 0.0, own = 0.0, other = 0.0;
};

RecallStats recallStats(Session& s, const std::string& items, const Patterns& stored, float fraction) {
    RecallStats r;
    const size_t n = items.size();
    for (size_t k = 0; k < n; ++k) {
        const auto rec = s.present(std::string(1, items[k]), kCue, fraction, false, kCue / 2);
        s.silence(kGap, false);
        double own = lab::cosine(rec, stored[k]), best = -1.0;
        for (size_t j = 0; j < stored.size(); ++j)
            if (j != k) best = std::max(best, lab::cosine(rec, stored[j]));
        r.accuracy += (own > best) ? 1.0 : 0.0;
        r.own += own;
        r.other += best;
    }
    r.accuracy /= double(n);
    r.own /= double(n);
    r.other /= double(n);
    return r;
}

std::vector<double> presentMixed(Session& s, char a, char b, float fraction, uint64_t seed) {
    std::vector<double> acc;
    for (uint64_t t = 0; t < kCue; ++t) {
        auto cue = lab::thin(s.codebook().fingerprint(char32_t(uint8_t(a))), fraction, seed, a);
        const auto other = lab::thin(s.codebook().fingerprint(char32_t(uint8_t(b))), fraction, seed, b);
        cue.insert(cue.end(), other.begin(), other.end());
        std::sort(cue.begin(), cue.end());
        cue.erase(std::unique(cue.begin(), cue.end()), cue.end());
        s.tick(&cue, nullptr, false);
        if (t >= kCue / 2) s.accumulate(acc);
    }
    s.silence(kGap, false);
    return acc;
}

} // namespace

int runProfileTest(const Config& cfg) {
    const std::string items = "akzmqetw";
    std::printf("Memory profile: %zu memories, learning matrix vs untrained twin\n", items.size());
    Patterns storedBoth[2];
    std::vector<std::vector<double>> sim40[2];
    for (int learning = 1; learning >= 0; --learning) {
        Session s(cfg, learning == 1);
        std::vector<std::string> list;
        for (char c : items) list.emplace_back(1, c);
        const Patterns stored = storeAll(s, list, kStore);
        storedBoth[learning] = stored;
        std::printf("  %s\n", learning ? "LEARNED" : "UNTRAINED");
        std::printf("    A. cue strength -> accuracy (right memory is best match), own similarity, best other\n");
        for (float f : {0.2f, 0.4f, 0.6f, 0.8f}) {
            const RecallStats r = recallStats(s, items, stored, f);
            std::printf("       %3.0f%% cue: accuracy %3.0f%%  own %.3f  best other %.3f\n", 100.0 * f, 100.0 * r.accuracy,
                        r.own, r.other);
        }
        // 40% cue similarity table for C.
        sim40[learning].assign(items.size(), std::vector<double>(items.size(), 0.0));
        for (size_t k = 0; k < items.size(); ++k) {
            const auto rec = s.present(std::string(1, items[k]), kCue, 0.4f, false, kCue / 2);
            s.silence(kGap, false);
            for (size_t j = 0; j < items.size(); ++j) sim40[learning][k][j] = lab::cosine(rec, stored[j]);
        }
        std::printf("    B. conflicting cues (40%% of X + 40%% of Y): similarity to X, to Y, best other\n");
        const char pairs[4][2] = {{'a', 'k'}, {'z', 'm'}, {'q', 'e'}, {'t', 'w'}};
        for (const auto& pr : pairs) {
            const auto rec = presentMixed(s, pr[0], pr[1], 0.4f, cfg.itemSeed());
            const size_t ix = items.find(pr[0]), iy = items.find(pr[1]);
            double best = -1.0;
            for (size_t j = 0; j < items.size(); ++j)
                if (j != ix && j != iy) best = std::max(best, lab::cosine(rec, stored[j]));
            std::printf("       %c+%c: %.3f %.3f  other %.3f\n", pr[0], pr[1], lab::cosine(rec, stored[ix]),
                        lab::cosine(rec, stored[iy]), best);
        }
    }
    // C: intrusions vs input similarity (untrained stored patterns = what the inputs look like).
    {
        std::vector<double> xs, ys;
        for (size_t k = 0; k < items.size(); ++k)
            for (size_t j = 0; j < items.size(); ++j)
                if (j != k) {
                    xs.push_back(lab::cosine(storedBoth[0][k], storedBoth[0][j]));
                    ys.push_back(sim40[1][k][j] - sim40[0][k][j]); // intrusion added by learning
                }
        const double mx = std::accumulate(xs.begin(), xs.end(), 0.0) / double(xs.size());
        const double my = std::accumulate(ys.begin(), ys.end(), 0.0) / double(ys.size());
        double num = 0.0, dx = 0.0, dy = 0.0;
        for (size_t i = 0; i < xs.size(); ++i) {
            num += (xs[i] - mx) * (ys[i] - my);
            dx += (xs[i] - mx) * (xs[i] - mx);
            dy += (ys[i] - my) * (ys[i] - my);
        }
        std::printf("  C. intrusion added by learning vs input similarity of the two memories: correlation %+.2f "
                    "(mean added intrusion %+.3f)\n", (dx > 0 && dy > 0) ? num / std::sqrt(dx * dy) : 0.0, my);
    }
    // D: forgetting curve.
    {
        const std::string batches[3] = {"bdfg", "hjlp", "nosuvxyc"};
        for (int learning = 1; learning >= 0; --learning) {
            Session s(cfg, learning == 1);
            std::vector<std::string> list;
            for (char c : items) list.emplace_back(1, c);
            const Patterns stored = storeAll(s, list, kStore);
            std::printf("  D. forgetting curve (%s): 8 old memories, 40%% cues\n", learning ? "learned" : "untrained");
            RecallStats r = recallStats(s, items, stored, 0.4f);
            std::printf("       after   0 new: accuracy %3.0f%%  own %.3f  best other %.3f\n", 100.0 * r.accuracy, r.own,
                        r.other);
            size_t added = 0;
            for (const auto& b : batches) {
                std::vector<std::string> more;
                for (char c : b) more.emplace_back(1, c);
                storeAll(s, more, kStore);
                added += b.size();
                r = recallStats(s, items, stored, 0.4f);
                std::printf("       after %3zu new: accuracy %3.0f%%  own %.3f  best other %.3f\n", added,
                            100.0 * r.accuracy, r.own, r.other);
            }
        }
    }
    return 0;
}

// CP6b retention under load (harsher than CP6): 8 memories are stored, then 16 more. Old
// memories must still all be recalled correctly from 40% cues, lose at most 0.05 of their
// margin (own minus best other, among the 8), and keep a gain of at least 0.05 over the
// untrained twin. With 8 items the last one's freshness weighs 1/8, not 1/3 as in CP6.
int runRetentionTest(const Config& cfg) {
    const std::string oldItems = "akzmqetw", newItems = "bdfghjlpnosuvxyc";
    std::printf("CP6b retention under load: 8 memories, then 16 more, recalled from 40%% cues\n");
    RecallStats before[2], after[2];
    for (int learning = 1; learning >= 0; --learning) {
        Session s(cfg, learning == 1);
        std::vector<std::string> list, more;
        for (char c : oldItems) list.emplace_back(1, c);
        for (char c : newItems) more.emplace_back(1, c);
        const Patterns stored = storeAll(s, list, kStore);
        before[learning] = recallStats(s, oldItems, stored, 0.4f);
        storeAll(s, more, kStore);
        after[learning] = recallStats(s, oldItems, stored, 0.4f);
    }
    const double marginBefore = before[1].own - before[1].other, marginAfter = after[1].own - after[1].other;
    const double drop = marginBefore - marginAfter;
    const double gainAfter = marginAfter - (after[0].own - after[0].other);
    std::printf("  learned:   before accuracy %3.0f%% margin %+.3f | after 16 new accuracy %3.0f%% margin %+.3f\n",
                100.0 * before[1].accuracy, marginBefore, 100.0 * after[1].accuracy, marginAfter);
    std::printf("  untrained: after accuracy %3.0f%% margin %+.3f\n", 100.0 * after[0].accuracy,
                after[0].own - after[0].other);
    const bool allRight = after[1].accuracy >= 0.999;
    const bool keeps = drop <= 0.05;
    const bool beats = gainAfter >= 0.05;
    std::printf("  all old memories recalled correctly: %s; margin lost %+.3f (need <= +0.050): %s; "
                "gain over untrained %+.3f (need >= +0.050): %s\n",
                allRight ? "yes" : "NO", drop, keeps ? "yes" : "NO", gainAfter, beats ? "yes" : "NO");
    return (allRight && keeps && beats) ? 0 : 3;
}

// Diagnostic: where activity sits. A letter is held (no learning); for each field, active voxels
// (strongest channel >= 0.1) are counted per depth layer x (x = 0 is the sensory face of the
// Input field), with the share of the field's volume that is active.
int runOccupancyTest(const Config& cfg, const std::string& item) {
    Session s(cfg, false);
    s.present(item, kStore, 1.0f, false, UINT64_MAX);
    const auto& v = s.matrix().voxelState();
    const uint32_t N = cfg.field_dim;
    const size_t perField = size_t(N) * N * N;
    std::printf("Occupancy: \"%s\" held %llu ticks, field side %u; active voxels per depth layer x\n", item.c_str(),
                (unsigned long long)kStore, N);
    for (uint32_t f = 0; f < kFields; ++f) {
        std::vector<size_t> perLayer(N, 0);
        size_t total = 0;
        for (size_t i = 0; i < perField; ++i) {
            const float* cell = v.data() + (f * perField + i) * C3;
            float strongest = 0.0f;
            for (uint32_t c = 0; c < C3; ++c) strongest = std::max(strongest, cell[c]);
            if (strongest >= 0.1f) {
                ++perLayer[i % N];
                ++total;
            }
        }
        size_t layers = 0;
        for (size_t n : perLayer) layers += n > 0;
        std::printf("  field %u: %4zu active (%.2f%% of volume), %2zu of %u layers used |", f, total,
                    100.0 * double(total) / double(perField), layers, N);
        for (size_t n : perLayer) std::printf(" %zu", n);
        std::printf("\n");
    }
    return 0;
}

// Diagnostic for streamed words: the learning signal while each word streams in, and recall
// over time (own similarity and best other, in 10-tick windows of the cue) for the learning
// matrix and its untrained twin, plus per-field own similarity over the recorded window.
int runStreamDiagTest(const Config& cfg) {
    const std::vector<std::string> items = {"apple ", "river ", "stone "};
    std::printf("Streamed-word diagnostic\n");
    std::vector<std::string> rows[2];
    for (int learning = 1; learning >= 0; --learning) {
        Session s(cfg, learning == 1);
        Patterns stored;
        for (const auto& item : items) {
            s.resetModulatorMean();
            stored.push_back(s.present(item, kStore, 1.0f, true, kStore / 2));
            if (learning == 1)
                std::printf("  storing \"%s\": mean learning signal %.3f\n", item.c_str(), s.meanModulator());
            s.silence(kGap, true);
        }
        const size_t perField = stored[0].size() / kFields;
        for (size_t k = 0; k < items.size(); ++k) {
            char line[256];
            int n = std::snprintf(line, sizeof(line), "    %-6s", items[k].c_str());
            std::vector<double> window, total;
            for (uint64_t t = 0; t < kCue; ++t) {
                auto chunk = s.present(items[k].substr(t % items[k].size(), 1), 1, kCueFraction, false, 0);
                if (window.size() != chunk.size()) window.assign(chunk.size(), 0.0);
                for (size_t i = 0; i < chunk.size(); ++i) window[i] += chunk[i];
                if (t >= kCue / 2) {
                    if (total.size() != chunk.size()) total.assign(chunk.size(), 0.0);
                    for (size_t i = 0; i < chunk.size(); ++i) total[i] += chunk[i];
                }
                if (t % 10 == 9) {
                    double own = lab::cosine(window, stored[k]), other = -1.0;
                    for (size_t j = 0; j < items.size(); ++j)
                        if (j != k) other = std::max(other, lab::cosine(window, stored[j]));
                    n += std::snprintf(line + n, sizeof(line) - size_t(n), " %.2f/%.2f", own, other);
                    std::fill(window.begin(), window.end(), 0.0);
                }
            }
            n += std::snprintf(line + n, sizeof(line) - size_t(n), " | fields");
            for (uint32_t f = 0; f < kFields; ++f)
                n += std::snprintf(line + n, sizeof(line) - size_t(n), " %.2f",
                                   lab::cosine(total, stored[k], f * perField, (f + 1) * perField));
            rows[learning].push_back(line);
            s.silence(kGap, false);
        }
    }
    for (int l = 1; l >= 0; --l) {
        std::printf("  %s: own/best-other per 10-tick window of the cue | own per field (recorded window)\n",
                    l ? "LEARNED" : "UNTRAINED");
        for (const auto& r : rows[l]) std::printf("%s\n", r.c_str());
    }
    return 0;
}

// Settling time (untrained): a letter is held for 150 ticks. The steady pattern is the mean 3D
// state over ticks 110-150. Settle = first tick from which the state's similarity to the
// steady pattern stays >= 0.9; per field too. Fade = ticks after the input stops until total
// activity falls below 5% of its steady level. Also reports how deep activity reaches.
int runSettleTest(const Config& cfg, const std::string& item) {
    Session s(cfg, false);
    const uint64_t on = 150, off = 150;
    std::vector<std::vector<double>> states;
    for (uint64_t t = 0; t < on; ++t) {
        std::vector<double> now;
        s.present(item, 1, 1.0f, false, 0);
        s.accumulate(now);
        states.push_back(now);
    }
    std::vector<double> steady(states[0].size(), 0.0);
    for (uint64_t t = 110; t < on; ++t)
        for (size_t i = 0; i < steady.size(); ++i) steady[i] += states[t][i];
    const size_t perField = steady.size() / kFields;
    auto settleTick = [&](size_t b, size_t e) {
        int64_t last = -1;
        for (uint64_t t = 0; t < on; ++t)
            if (lab::cosine(states[t], steady, b, e) < 0.9) last = int64_t(t);
        return last + 1;
    };
    double steadyTotal = 0.0;
    for (double x : steady) steadyTotal += x;
    steadyTotal /= 40.0;
    int64_t fade = -1;
    for (uint64_t t = 0; t < off; ++t) {
        std::vector<double> now;
        s.silence(1, false, 0);
        s.accumulate(now);
        double total = 0.0;
        for (double x : now) total += x;
        if (total < 0.05 * steadyTotal) {
            fade = int64_t(t) + 1;
            break;
        }
    }
    std::printf("Settling: \"%s\" held %llu ticks (untrained), field side %u\n", item.c_str(), (unsigned long long)on,
                cfg.field_dim);
    std::printf("  settle tick (similarity to steady >= 0.9 from then on): all %lld |", (long long)settleTick(0, steady.size()));
    for (uint32_t f = 0; f < kFields; ++f)
        std::printf(" field %u %lld", f, (long long)settleTick(f * perField, (f + 1) * perField));
    std::printf("\n  fade ticks after input stops (activity < 5%% of steady): %lld\n", (long long)fade);
    std::printf("  similarity to steady, every 5 ticks (all fields):");
    for (uint64_t t = 4; t < on; t += 5) std::printf(" %.2f", lab::cosine(states[t], steady));
    std::printf("\n  consecutive-tick similarity, last 20 ticks:");
    for (uint64_t t = on - 20; t < on; ++t) std::printf(" %.2f", lab::cosine(states[t], states[t - 1]));
    std::printf("\n");
    return 0;
}

// CP5b word completion (streamed language input): words are learned streamed letter by letter;
// then only the first `prefix` letters are heard once, followed by silence. The activity in
// the window after the prefix is compared with each word's stored (streamed) pattern: learning
// must make it resemble the cue's own word more than the other words, beyond an untrained twin.
int runCompletionTest(const Config& cfg, uint64_t prefix) {
    // Words with different endings: completing a word's tail must not look like another word
    // only because they end the same way ("apple"/"stone" share "e").
    const std::vector<std::string> items = {"apple ", "river ", "storm "};
    std::printf("CP5b word completion: learn 3 streamed words, hear the first %llu letters, read what follows\n",
                (unsigned long long)prefix);
    Specificity spec[2];
    std::vector<std::vector<double>> sims[2];
    for (int learning = 1; learning >= 0; --learning) {
        Session s(cfg, learning == 1);
        const Patterns stored = storeAll(s, items, kStore);
        Patterns after;
        for (const auto& item : items) {
            s.present(item.substr(0, prefix), prefix, 1.0f, false, UINT64_MAX);
            // Record the window after the prefix; every 5 ticks, how much activity remains and the
            // bin's own-word similarity minus the best other word (does the state move toward its
            // own word as the prefix's echo fades, or only fade?).
            std::vector<double> acc, bin;
            std::string trace, margins;
            const size_t own = size_t(&item - items.data());
            for (uint64_t t = 0; t < T(40); ++t) {
                std::vector<double> now;
                s.silence(1, false, 0);
                s.accumulate(now);
                if (acc.size() != now.size()) acc.assign(now.size(), 0.0);
                if (bin.size() != now.size()) bin.assign(now.size(), 0.0);
                double total = 0.0;
                for (size_t i = 0; i < now.size(); ++i) {
                    acc[i] += now[i];
                    bin[i] += now[i];
                    total += now[i];
                }
                if (t % 5 == 4) {
                    char buf[24];
                    std::snprintf(buf, sizeof(buf), " %.1f", total);
                    trace += buf;
                    double best = -1.0;
                    for (size_t k = 0; k < stored.size(); ++k)
                        if (k != own) best = std::max(best, lab::cosine(bin, stored[k], 0, bin.size()));
                    std::snprintf(buf, sizeof(buf), " %+.2f", lab::cosine(bin, stored[own], 0, bin.size()) - best);
                    margins += buf;
                    bin.assign(bin.size(), 0.0);
                }
            }
            std::printf("    %s \"%s\": activity after the prefix, every 5 ticks:%s\n", learning ? "learned  " : "untrained",
                        item.substr(0, prefix).c_str(), trace.c_str());
            std::printf("      own-word margin per 5 ticks:%s\n", margins.c_str());
            after.push_back(acc);
            s.silence(kGap, false);
        }
        sims[learning] = lab::similarityMatrix(after, stored);
        spec[learning] = lab::specificity(sims[learning]);
    }
    for (int l = 1; l >= 0; --l) {
        std::printf("  %s: after-prefix activity vs stored words (apple river storm)\n", l ? "learned" : "untrained");
        for (size_t k = 0; k < items.size(); ++k)
            std::printf("    %-6s %.3f %.3f %.3f\n", items[k].substr(0, prefix).c_str(), sims[l][k][0], sims[l][k][1],
                        sims[l][k][2]);
    }
    const double gain = spec[1].margin - spec[0].margin;
    const bool pass = spec[1].identifies && gain >= 0.05;
    std::printf("  word completion: learned margin %+.3f (identifies all: %s) vs untrained %+.3f -> gain %+.3f "
                "(need >= +0.050): %s\n", spec[1].margin, spec[1].identifies ? "yes" : "NO", spec[0].margin, gain,
                pass ? "PASS" : "FAIL");
    return pass ? 0 : 3;
}

// Memory health (diagnostic): which subsystem misbehaves when memories blur. 8 memories are
// stored as in CP3, on a learning matrix and an untrained twin, then each is cued (40%).
//   STORE    per field: overlap between stored patterns (mean pairwise similarity) and density.
//   WEIGHTS  per field: fill of the plastic budget, share of channels full / used, and the share
//            of outgoing learned strength held by the top 1% of source channels (hubs).
//   RECALL   per field, at points in the cue: learned share of the input of firing voxels,
//            activity relative to the stored pattern's level, own-memory margin, field gain.
//   ENDS IN  which memory each cue's activity resembles most at the end of the cue.
//   AFTER    total activity per field in the silence after the cue (runaway or fading).
int runHealthTest(const Config& cfg) {
    const std::vector<std::string> items = {"a", "k", "z", "m", "q", "e", "t", "w"};
    const char* names[kFields] = {"Input", "Memory", "Reasoning", "Output"};
    const uint64_t points[] = {T(5), T(15), T(30), kCue - 1};
    std::printf("Memory health: %zu memories stored, each cued at %.0f%%\n", items.size(), 100.0 * kCueFraction);
    for (int learning = 1; learning >= 0; --learning) {
        Session s(cfg, learning == 1);
        const Patterns stored = storeAll(s, items, kStore);
        const size_t perField = stored[0].size() / kFields;
        const double storedTicks = double(kStore - kStore / 2);
        std::printf("  %s\n", learning ? "LEARNED" : "UNTRAINED");

        std::printf("    STORE    field      overlap  density\n");
        for (uint32_t f = 0; f < kFields; ++f) {
            const size_t b = f * perField, e = (f + 1) * perField;
            double overlap = 0.0, density = 0.0;
            int n = 0;
            for (size_t i = 0; i < stored.size(); ++i) {
                size_t on = 0;
                for (size_t k = b; k < e; ++k) on += stored[i][k] > 0.0;
                density += double(on) / double(perField) / double(stored.size());
                for (size_t j = i + 1; j < stored.size(); ++j) {
                    overlap += lab::cosine(stored[i], stored[j], b, e);
                    ++n;
                }
            }
            std::printf("             %-10s %.3f   %.3f\n", names[f], overlap / n, density);
        }

        if (learning) {
            // weightHealth() only reads the weights; the matrix is accessed through the session.
            const auto health = const_cast<NeuralCellularMatrix&>(s.matrix()).weightHealth();
            std::printf("    WEIGHTS  field      fill   full   used   top1%%-sources\n");
            for (uint32_t f = 0; f < kFields; ++f)
                std::printf("             %-10s %.3f  %.3f  %.3f  %.3f\n", names[f], health[f].meanFill, health[f].shareFull,
                            health[f].shareUsed, health[f].topSourceShare);
        }

        // Per point in the cue and field: learned share, activity ratio, margin, gain (summed over cues).
        const size_t P = sizeof(points) / sizeof(points[0]);
        std::vector<std::array<double, 4>> acc(P * kFields, std::array<double, 4>{0, 0, 0, 0});
        std::vector<size_t> endsIn(items.size());
        std::vector<std::array<double, kFields>> after(8, std::array<double, kFields>{});
        for (size_t k = 0; k < items.size(); ++k) {
            std::vector<double> window, bin;
            size_t pi = 0;
            for (uint64_t t = 0; t < kCue; ++t) {
                s.present(items[k], 1, kCueFraction, false, UINT64_MAX);
                s.accumulate(bin);
                if (t >= kCue / 2) s.accumulate(window);
                if (pi < P && t == points[pi]) {
                    const auto drive = s.matrix().driveBreakdown();
                    const auto& gains = s.matrix().fieldGains();
                    for (uint32_t f = 0; f < kFields; ++f) {
                        const size_t b = f * perField, e = (f + 1) * perField;
                        double level = 0.0, storedLevel = 0.0;
                        for (size_t i = b; i < e; ++i) {
                            level += bin[i];
                            storedLevel += stored[k][i];
                        }
                        const uint64_t binTicks = pi == 0 ? points[0] + 1 : points[pi] - points[pi - 1];
                        double best = -1.0;
                        for (size_t j = 0; j < stored.size(); ++j)
                            if (j != k) best = std::max(best, lab::cosine(bin, stored[j], b, e));
                        auto& a = acc[pi * kFields + f];
                        a[0] += drive[f].totalActive > 0.0 ? drive[f].plasticActive / drive[f].totalActive : 0.0;
                        a[1] += storedLevel > 0.0 ? (level / double(binTicks)) / (storedLevel / storedTicks) : 0.0;
                        a[2] += lab::cosine(bin, stored[k], b, e) - best;
                        a[3] += gains[f];
                    }
                    bin.assign(bin.size(), 0.0);
                    ++pi;
                }
            }
            double best = -1.0;
            for (size_t j = 0; j < stored.size(); ++j) {
                const double sim = lab::cosine(window, stored[j]);
                if (sim > best) {
                    best = sim;
                    endsIn[k] = j;
                }
            }
            for (int b = 0; b < 8; ++b) {
                std::vector<double> now;
                s.silence(T(5), false, T(5) - 1);
                s.accumulate(now);
                for (uint32_t f = 0; f < kFields; ++f)
                    for (size_t i = f * perField; i < (f + 1) * perField; ++i) after[b][f] += now[i] / double(items.size());
            }
            s.silence(kGap > T(40) ? kGap - T(40) : 0, false);
        }
        std::printf("    RECALL   tick  field      learned-share  activity/stored  own-margin  gain\n");
        for (size_t pi = 0; pi < P; ++pi)
            for (uint32_t f = 0; f < kFields; ++f) {
                const auto& a = acc[pi * kFields + f];
                const double n = double(items.size());
                std::printf("             %4llu  %-10s %.3f          %.2f             %+.3f      %.2f\n",
                            (unsigned long long)points[pi], names[f], a[0] / n, a[1] / n, a[2] / n, a[3] / n);
            }
        std::printf("    ENDS IN  ");
        for (size_t k = 0; k < items.size(); ++k)
            std::printf("%s->%s%s ", items[k].c_str(), items[endsIn[k]].c_str(), endsIn[k] == k ? "" : "(!)");
        std::printf("\n    AFTER    activity per field every 5 ticks of silence after the cue:\n");
        for (uint32_t f = 0; f < kFields; ++f) {
            std::printf("             %-10s", names[f]);
            for (int b = 0; b < 8; ++b) std::printf(" %7.1f", after[b][f]);
            std::printf("\n");
        }
    }
    return 0;
}

// Hum (diagnostic): where the activity that lingers after recall comes from. 8 memories are
// stored as in CP3, then each is cued (40%) and followed through 60 ticks of silence. Every 5
// ticks, per field: firing voxels, active sheet cells and line cells, and the net input of the
// firing voxels by source (learned within field / learned 4D / fixed local (self + neighbours)
// / fixed long-range / fixed 4D link / input depth / fixed spread projection / upward from the
// voxel's own sheet), averaged per firing voxel; plus mode, gains and transmitter resource.
int runHumTest(const Config& cfg) {
    const std::vector<std::string> items = {"a", "k", "z", "m", "q", "e", "t", "w"};
    const char* names[kFields] = {"Input", "Memory", "Reasoning", "Output"};
    const int bins = int(T(60) / T(5));
    std::printf("Hum: activity after recall, by source (sums over %zu cues)\n", items.size());
    for (int learning = 1; learning >= 0; --learning) {
        Session s(cfg, learning == 1);
        storeAll(s, items, kStore);
        const auto& m = s.matrix();
        const size_t V = m.voxelState().size() / C3, Vf = V / kFields;
        const size_t sheetPerField = m.sheetState().size() / kFields, linePerField = m.lineState().size() / kFields;
        // [bin][field]: firing, sheet cells, line cells, sources...
        std::vector<std::array<std::array<double, 3 + kSources>, kFields>> acc(bins);
        std::vector<double> mod(bins, 0.0);
        std::vector<std::array<double, kFields>> gain(bins);
        for (const auto& item : items) {
            s.present(item, kCue, kCueFraction, false, UINT64_MAX);
            for (int b = 0; b < bins; ++b) {
                s.silence(T(5), false);
                const auto src = m.driveSources();
                const auto& g = m.fieldGains();
                for (uint32_t f = 0; f < kFields; ++f) {
                    auto& a = acc[b][f];
                    a[0] += src[f].firing;
                    size_t sheets = 0, lines = 0;
                    for (size_t i = f * sheetPerField; i < (f + 1) * sheetPerField; ++i) sheets += m.sheetState()[i] > 0.0f;
                    for (size_t i = f * linePerField; i < (f + 1) * linePerField; ++i) lines += m.lineState()[i] > 0.0f;
                    a[1] += double(sheets);
                    a[2] += double(lines);
                    for (uint32_t k = 0; k < kSources; ++k) a[3 + k] += src[f].net[k];
                    gain[b][f] += g[f] / double(items.size());
                }
                mod[b] += s.lastMode() / double(items.size());
            }
            s.silence(kGap, false);
        }
        (void)Vf;
        std::printf("  %s\n", learning ? "LEARNED" : "UNTRAINED");
        std::printf("    tick field      firing  sheet-ch  line-ch | per firing voxel: learnW  learn4D  local  longR  fix4D  depth  spread  upward | gain\n");
        for (int b = 0; b < bins; ++b) {
            for (uint32_t f = 0; f < kFields; ++f) {
                const auto& a = acc[b][f];
                const double n = double(items.size()), fv = std::max(1.0, a[0]);
                std::printf("    %4d %-10s %6.1f  %8.1f  %7.1f |                  ", int((b + 1) * T(5)), names[f], a[0] / n,
                            a[1] / n, a[2] / n);
                for (uint32_t k = 0; k < kSources; ++k) std::printf(" %6.3f", a[3 + k] / fv);
                std::printf(" | %.2f\n", gain[b][f]);
            }
            std::printf("         mode (1 = memories suppressed) %.2f\n", mod[b]);
        }
    }
    return 0;
}

// Chain (diagnostic): can a learned word carry itself forward? After the CP5b words are learned,
// each word is heard again (no learning) and the 3D state is summed per letter position. The
// learned flow (Matrix::plasticFlow) between those states shows, per word:
//   next  = position i -> i+1 of the same word (the chain completion needs),
//   back  = i+1 -> i, self = i -> i, other = best flow from i into any position of another word.
// Also: the learning signal during storage, how alike the letter states of different words are,
// and each field's share of the chain flow.
int runChainTest(const Config& cfg) {
    const std::vector<std::string> items = {"apple ", "river ", "storm "};
    Session s(cfg, true);
    s.resetModulatorMean();
    storeAll(s, items, kStore);
    std::printf("Chain: learning signal during storage %.3f, total learned strength %.1f\n", s.meanModulator(),
                s.matrix().totalPlasticStrength());
    std::vector<std::vector<std::vector<double>>> P(items.size());
    for (size_t w = 0; w < items.size(); ++w) {
        const std::string& word = items[w];
        P[w].assign(word.size(), {});
        for (uint64_t t = 0; t < kStore; ++t) {
            s.present(std::string(1, word[t % word.size()]), 1, 1.0f, false, UINT64_MAX);
            if (t >= word.size()) s.accumulate(P[w][t % word.size()]);
        }
        s.silence(kGap, false);
    }
    auto& m = const_cast<NeuralCellularMatrix&>(s.matrix());
    double sumNext = 0.0, sumOther = 0.0, simOwn = 0.0, simOther = 0.0;
    int n = 0, no = 0;
    for (size_t w = 0; w < items.size(); ++w) {
        const std::string& word = items[w];
        std::printf("  %-7s  pos  next    back    self    other(best) | similarity next-letter / other-word\n",
                    ("\"" + word.substr(0, word.size() - 1) + "\"").c_str());
        for (size_t i = 0; i < word.size(); ++i) {
            const size_t j = (i + 1) % word.size();
            const double next = m.plasticFlow(P[w][i], P[w][j]);
            const double back = m.plasticFlow(P[w][j], P[w][i]);
            const double self = m.plasticFlow(P[w][i], P[w][i]);
            double other = 0.0, sim = 0.0;
            int ns = 0;
            for (size_t v = 0; v < items.size(); ++v)
                if (v != w)
                    for (size_t k = 0; k < items[v].size(); ++k) {
                        other = std::max(other, m.plasticFlow(P[w][i], P[v][k]));
                        sim += lab::cosine(P[w][i], P[v][k]);
                        ++ns;
                    }
            const double simNext = lab::cosine(P[w][i], P[w][j]);
            std::printf("           %c->%c %.4f  %.4f  %.4f  %.4f      | %.3f / %.3f\n", word[i] == ' ' ? '_' : word[i],
                        word[j] == ' ' ? '_' : word[j], next, back, self, other, simNext, sim / ns);
            sumNext += next;
            sumOther += other;
            simOwn += simNext;
            simOther += sim / ns;
            ++n;
            ++no;
        }
    }
    std::printf("  mean: next %.4f vs best other %.4f (ratio %.2f); letter-state similarity next %.3f vs other words %.3f\n",
                sumNext / n, sumOther / n, sumOther > 0 ? sumNext / sumOther : 0.0, simOwn / n, simOther / no);
    // Per field: flow of the chain restricted to each target field.
    const size_t perField = P[0][0].size() / kFields;
    std::printf("  other-word letter-state similarity by field:");
    for (uint32_t f = 0; f < kFields; ++f) {
        double sim = 0.0;
        int ns = 0;
        for (size_t w = 0; w < items.size(); ++w)
            for (size_t v = w + 1; v < items.size(); ++v)
                for (size_t i = 0; i < items[w].size(); ++i)
                    for (size_t k = 0; k < items[v].size(); ++k) {
                        sim += lab::cosine(P[w][i], P[v][k], f * perField, (f + 1) * perField);
                        ++ns;
                    }
        std::printf(" %s %.3f", f == 0 ? "Input" : f == 1 ? "Memory" : f == 2 ? "Reasoning" : "Output", sim / ns);
    }
    std::printf("\n  single letters (held, untrained twin) similarity by field, words' letters pooled:");
    {
        Session u(cfg, false);
        std::string letters = "aplerivstom ";
        std::vector<std::vector<double>> L;
        for (char c : letters) {
            L.push_back(u.present(std::string(1, c), kStore, 1.0f, false, kStore / 2));
            u.silence(kGap, false);
        }
        for (uint32_t f = 0; f < kFields; ++f) {
            double sim = 0.0;
            int ns = 0;
            for (size_t i = 0; i < L.size(); ++i)
                for (size_t k = i + 1; k < L.size(); ++k) {
                    sim += lab::cosine(L[i], L[k], f * perField, (f + 1) * perField);
                    ++ns;
                }
            std::printf(" %s %.3f", f == 0 ? "Input" : f == 1 ? "Memory" : f == 2 ? "Reasoning" : "Output", sim / ns);
        }
        // Fingerprint overlap of the letters themselves (the sensory code).
        double fo = 0.0;
        int nf = 0;
        for (size_t i = 0; i < letters.size(); ++i)
            for (size_t k = i + 1; k < letters.size(); ++k) {
                const auto& A = u.codebook().fingerprint(char32_t(uint8_t(letters[i])));
                const auto& B = u.codebook().fingerprint(char32_t(uint8_t(letters[k])));
                size_t shared = 0;
                for (uint32_t x : A) shared += std::count(B.begin(), B.end(), x);
                fo += double(shared) / double(std::max<size_t>(1, A.size()));
                ++nf;
            }
        std::printf("\n  fingerprint overlap between letters (share of lines shared): %.3f", fo / nf);
    }
    std::printf("\n");
    std::printf("  chain flow by target field:");
    const char* names[kFields] = {"Input", "Memory", "Reasoning", "Output"};
    for (uint32_t f = 0; f < kFields; ++f) {
        double fl = 0.0;
        for (size_t w = 0; w < items.size(); ++w)
            for (size_t i = 0; i < items[w].size(); ++i) {
                std::vector<double> to = P[w][(i + 1) % items[w].size()];
                for (size_t k = 0; k < to.size(); ++k)
                    if (k / perField != f) to[k] = 0.0;
                fl += m.plasticFlow(P[w][i], to);
            }
        std::printf(" %s %.4f", names[f], fl / n);
    }
    std::printf("\n");
    return 0;
}

// Overlap (diagnostic): share of sensory lines each pair of letters' fingerprints have in common,
// and how alike the letters' settled 3D patterns are per field (untrained).
int runOverlapTest(const Config& cfg) {
    const std::string letters = "akzmqe";
    Session u(cfg, false);
    std::printf("Fingerprint overlap (share of lines shared) and untrained pattern similarity (Input/Memory/Output)\n       ");
    for (char c : letters) std::printf("        %c         ", c);
    std::printf("\n");
    std::vector<std::vector<double>> P;
    for (char c : letters) {
        P.push_back(u.present(std::string(1, c), kStore, 1.0f, false, kStore / 2));
        u.silence(kGap, false);
    }
    const size_t perField = P[0].size() / kFields;
    for (size_t i = 0; i < letters.size(); ++i) {
        std::printf("  %c  ", letters[i]);
        for (size_t k = 0; k < letters.size(); ++k) {
            const auto& A = u.codebook().fingerprint(char32_t(uint8_t(letters[i])));
            const auto& B = u.codebook().fingerprint(char32_t(uint8_t(letters[k])));
            size_t shared = 0;
            for (uint32_t x : A) shared += std::count(B.begin(), B.end(), x);
            std::printf(" %.2f/%.2f/%.2f/%.2f", double(shared) / double(std::max<size_t>(1, A.size())),
                        lab::cosine(P[i], P[k], 0, perField), lab::cosine(P[i], P[k], perField, 2 * perField),
                        lab::cosine(P[i], P[k], 3 * perField, 4 * perField));
        }
        std::printf("\n");
    }
    return 0;
}

// Interference (diagnostic): the CP6 sequence (store a k z, recall them, store m q e), then each
// old item is cued (40%) and followed every 5 ticks: similarity of the recent state to its own
// memory and to each new memory (all fields), plus per field at the end of the cue. Also the
// learned inhibition and the learned self-links of each stored memory.
int runInterferenceTest(const Config& cfg) {
    const std::vector<std::string> oldItems = {"a", "k", "z"}, newItems = {"m", "q", "e"};
    Session s(cfg, true);
    Patterns stored = storeAll(s, oldItems, kStore);
    recallAll(s, oldItems);
    const Patterns storedNew = storeAll(s, newItems, kStore);
    stored.insert(stored.end(), storedNew.begin(), storedNew.end());
    const size_t perField = stored[0].size() / kFields;
    std::printf("Interference: learned self-links a k z m q e:");
    for (const auto& p : stored) std::printf(" %.3f", s.flow(p, p));
    std::printf("\n  stored pattern size (sum of activity) a k z m q e:");
    for (const auto& p : stored) {
        double t = 0.0;
        for (double x : p) t += x;
        std::printf(" %.0f", t);
    }
    std::printf("\n");
    for (size_t k = 0; k < oldItems.size(); ++k) {
        std::printf("  cue %s: every 5 ticks, own / m / q / e\n   ", oldItems[k].c_str());
        std::vector<double> bin, window;
        for (uint64_t t = 0; t < kCue; ++t) {
            s.present(oldItems[k], 1, kCueFraction, false, UINT64_MAX);
            s.accumulate(bin);
            if (t >= kCue / 2) s.accumulate(window);
            if (t % T(5) == T(5) - 1) {
                std::printf(" [%.2f %.2f %.2f %.2f]", lab::cosine(bin, stored[k]), lab::cosine(bin, stored[3]),
                            lab::cosine(bin, stored[4]), lab::cosine(bin, stored[5]));
                bin.assign(bin.size(), 0.0);
            }
        }
        std::printf("\n    per field at the end (own/best new):");
        for (uint32_t f = 0; f < kFields; ++f) {
            double best = 0.0;
            for (size_t j = 3; j < 6; ++j) best = std::max(best, lab::cosine(window, stored[j], f * perField, (f + 1) * perField));
            std::printf(" %.2f/%.2f", lab::cosine(window, stored[k], f * perField, (f + 1) * perField), best);
        }
        std::printf("\n");
        s.silence(kGap, false);
    }
    return 0;
}

// Discrimination (diagnostic): how much of a small input difference is still visible at each
// level. The letter 'a' and copies of it with k sensory lines replaced are each held (untrained,
// identical wiring); the settled activity is compared with the original's at the line (1D), sheet
// (2D) and voxel (3D) level of every field. "seen" = 1 - similarity: 0 = looks identical,
// 1 = looks unrelated. The input difference is the share of sensory lines that changed.
int runDiscriminationTest(const Config& cfg) {
    const char* names[kFields] = {"Input", "Memory", "Reasoning", "Output"};
    struct Levels {
        std::vector<double> line, sheet, voxel;
    };
    auto add = [](std::vector<double>& acc, const AVec<float>& st) {
        if (acc.size() != st.size()) acc.assign(st.size(), 0.0);
        for (size_t i = 0; i < st.size(); ++i) acc[i] += st[i];
    };
    auto settle = [&](const std::vector<uint32_t>& fp) {
        Session s(cfg, false);
        Levels l;
        for (uint64_t t = 0; t < kStore; ++t) {
            s.tick(&fp, &fp, false);
            if (t >= kStore / 2) {
                add(l.line, s.matrix().lineState());
                add(l.sheet, s.matrix().sheetState());
                add(l.voxel, s.matrix().voxelState());
            }
        }
        return l;
    };
    Session probe(cfg, false);
    const std::vector<uint32_t> base = probe.codebook().fingerprint(U'a');
    const uint32_t surface = cfg.surfaceLines();
    const Levels ref = settle(base);
    std::printf("Discrimination: 'a' has %zu sensory lines of %u; difference seen per level (0 = identical, 1 = unrelated)\n",
                base.size(), surface);
    std::printf("  changed  input   | level   Input  Memory Reason Output\n");
    std::vector<size_t> ks = {1, 2, 4, base.size() / 4, base.size() / 2, base.size()};
    for (size_t k : ks) {
        if (k == 0 || k > base.size()) continue;
        // Replace the first k lines by unused surface lines (deterministic).
        std::vector<uint32_t> fp = base;
        uint32_t candidate = 0;
        for (size_t i = 0; i < k; ++i) {
            while (std::find(base.begin(), base.end(), candidate) != base.end() ||
                   std::find(fp.begin(), fp.end(), candidate) != fp.end())
                candidate = (candidate + 7) % surface;
            fp[i] = candidate;
        }
        const Levels v = settle(fp);
        const struct {
            const char* name;
            const std::vector<double>* a;
            const std::vector<double>* b;
        } rows[3] = {{"lines ", &ref.line, &v.line}, {"sheets", &ref.sheet, &v.sheet}, {"voxels", &ref.voxel, &v.voxel}};
        for (int r = 0; r < 3; ++r) {
            if (r == 0) std::printf("  %4zu     %.3f   | ", k, double(k) / double(base.size()));
            else std::printf("                   | ");
            std::printf("%s ", rows[r].name);
            const size_t per = rows[r].a->size() / kFields;
            for (uint32_t f = 0; f < kFields; ++f)
                std::printf(" %.3f ", 1.0 - lab::cosine(*rows[r].a, *rows[r].b, f * per, (f + 1) * per));
            std::printf("\n");
        }
    }
    (void)names;
    return 0;
}

namespace {

// Hears the first `prefix` letters of each word once, then records what follows in silence.
Patterns completeAll(Session& s, const std::vector<std::string>& items, uint64_t prefix) {
    Patterns after;
    for (const auto& item : items) {
        s.present(item.substr(0, prefix), prefix, 1.0f, false, UINT64_MAX);
        after.push_back(s.silence(T(40), false, 0));
        s.silence(kGap, false);
    }
    return after;
}

} // namespace

// Word capacity (word version of CP3): 8 words are learned streamed letter by letter; each is
// then recalled from its first 3 letters (heard once), read in the silence that follows.
int runWordCapacityTest(const Config& cfg) {
    const std::vector<std::string> items = {"apple ", "river ", "storm ", "candy ", "light ", "mouse ", "bench ", "think "};
    std::printf("Word capacity: %zu streamed words, each completed from its first 3 letters\n", items.size());
    Comparison c;
    for (int learning = 1; learning >= 0; --learning) {
        Session s(cfg, learning == 1);
        const Patterns stored = storeAll(s, items, kStore);
        // Diagnostic: how alike the stored word shapes are (per field), and how full the link budget is.
        const size_t perField = stored[0].size() / kFields;
        std::printf("  %s: word shapes alike (Input Memory Reasoning Output):", learning ? "learned  " : "untrained");
        for (uint32_t f = 0; f < kFields; ++f) {
            double sim = 0.0;
            int n = 0;
            for (size_t i = 0; i < stored.size(); ++i)
                for (size_t j = i + 1; j < stored.size(); ++j, ++n)
                    sim += lab::cosine(stored[i], stored[j], f * perField, (f + 1) * perField);
            std::printf(" %.3f", sim / n);
        }
        if (learning) {
            const auto h = const_cast<NeuralCellularMatrix&>(s.matrix()).weightHealth();
            std::printf(" | link budget used (mean fill):");
            for (uint32_t f = 0; f < kFields; ++f) std::printf(" %.3f", h[f].meanFill);
            std::printf(" full:");
            for (uint32_t f = 0; f < kFields; ++f) std::printf(" %.3f", h[f].shareFull);
        }
        std::printf("\n");
        (learning ? c.learned : c.untrained) = lab::specificity(lab::similarityMatrix(completeAll(s, items, 3), stored));
    }
    printComparison("8 words:", c);
    return c.pass() ? 0 : 3;
}

// Word continual learning (word version of CP6): learn 3 words, complete them, learn 3 more,
// complete all 6. Same pass rule as CP6: old and new words completed beyond the untrained
// twin, and the old words' margin drops by at most 0.05.
int runWordContinualTest(const Config& cfg, bool swapped) {
    std::vector<std::string> oldItems = {"apple ", "river ", "storm "}, newItems = {"candy ", "light ", "mouse "};
    if (swapped) std::swap(oldItems, newItems); // diagnostic: is a weak second batch due to order or to the words?
    std::vector<std::string> all = oldItems;
    all.insert(all.end(), newItems.begin(), newItems.end());
    std::printf("Word continual learning: learn 3 words, complete them, learn 3 more, complete all 6\n");
    Comparison before, afterOld, afterNew;
    for (int learning = 1; learning >= 0; --learning) {
        Session s(cfg, learning == 1);
        Patterns stored = storeAll(s, oldItems, kStore);
        const auto simBefore = lab::similarityMatrix(completeAll(s, oldItems, 3), stored);
        const Patterns storedNew = storeAll(s, newItems, kStore);
        stored.insert(stored.end(), storedNew.begin(), storedNew.end());
        const auto sim = lab::similarityMatrix(completeAll(s, all, 3), stored);
        (learning ? before.learned : before.untrained) = lab::specificity(simBefore);
        (learning ? afterOld.learned : afterOld.untrained) = lab::specificity(sim, {0, 1, 2});
        (learning ? afterNew.learned : afterNew.untrained) = lab::specificity(sim, {3, 4, 5});
    }
    printComparison("old words, before new learning:", before);
    printComparison("old words, after new learning:", afterOld);
    printComparison("new words:", afterNew);
    const double forgetting = before.learned.margin - afterOld.learned.margin;
    const bool keeps = forgetting <= 0.05;
    std::printf("  forgetting of old words: %+.3f (need <= +0.050): %s\n", forgetting, keeps ? "PASS" : "FAIL");
    return (before.pass() && afterOld.pass() && afterNew.pass() && keeps) ? 0 : 3;
}

// Word shapes (diagnostic): why streamed words look alike. 8 words are streamed (untrained);
// for every pair: shared letters and similarity of the 3D shapes. Then the same with the
// common background removed (the mean shape of all words subtracted), and how much of each
// word's activity lies in cells that are active for most words.
// The word pairs of the pair test (pairs are words 2k and 2k + 1).
const std::vector<std::string>& pairWords() {
    static const std::vector<std::string> words = {
        "apple", "river", "storm", "candy", "light", "mouse", "bench", "think", "green", "house", "plant", "water",
        "smile", "dream", "cloud", "tiger", "fruit", "queen", "jolly", "knife", "lemon", "night", "ocean", "piano",
        "robot", "sugar", "table", "uncle", "voice", "whale", "zebra", "brick", "chair", "dance", "eagle", "flame",
        "ghost", "honey", "ivory", "jewel", "koala", "maple", "nurse", "olive", "pearl", "quilt", "raven", "snake",
        "torch", "urban", "vivid", "wheat", "yacht", "amber", "blaze", "crown", "drift", "elbow", "frost", "grape",
        "hinge", "index", "joker", "karma", "badge", "cabin", "daisy", "fence", "glove", "horse", "lunar", "medal",
        "novel", "orbit", "paint", "radio", "salad", "tower", "unity", "vapor", "waltz", "youth", "acorn", "beach",
        "comet", "dodge", "ember", "fable", "giant", "hedge", "igloo", "jelly", "kneel", "ladle", "mango", "noble",
        "oasis", "pilot", "quest", "rider", "shelf", "tulip", "usher", "valve", "wagon", "bacon", "cider", "denim",
        "easel", "fudge", "gecko", "hound", "irony", "juice", "kayak", "llama", "mocha", "nacho", "otter", "panda",
        "quota", "rhino", "sauce", "thumb", "ultra", "viola", "wrist", "yeast", "zesty", "blend", "crisp", "dwarf",
        "flint", "grain", "haste", "latch", "mirth", "notch", "plume", "quirk", "roost", "slate", "trout", "whisk",
        "bloom", "chalk", "dough", "flock", "gravy", "hymns", "knack", "lilac", "mossy", "nudge", "oxide", "prism",
        "quack", "reef", "scarf", "twine", "vault", "woven", "alarm", "berry", "coral", "diner", "eject", "fairy",
        "gland", "hatch", "inlet", "jumbo", "kiosk", "lodge", "mural", "nylon", "onion", "perch", "rally", "sheep",
        "spine", "tango", "udder", "venom", "witty", "brave", "clerk", "dusty", "ferry", "glory", "honor", "inbox",
        "jazzy", "kitty", "mercy", "noisy", "opera", "pouch", "rusty", "sunny",
        // 100 more words (added 2026-10-07 for the 300-word test; the first 200 are unchanged).
        "amuse", "bliss", "cargo", "dread", "elder", "glint", "haven", "ideal", "joint", "kebab", "lever", "manor",
        "nerve", "pixel", "quake", "shrub", "tempo", "unzip", "vigor", "xenon", "yodel", "zonal", "abyss", "brisk",
        "cobra", "decoy", "epoch", "flair", "gusto", "hippo", "inlay", "jumpy", "knelt", "lusty", "nifty", "ozone",
        "plaza", "quiet", "rebel", "stoic", "thorn", "umbra", "vinyl", "woken", "yummy", "zippy", "bugle", "dingo",
        "fjord", "hazel", "icing", "jiffy", "kudos", "mimic", "polka", "quart", "rumba", "sable", "tiara", "upset",
        "vixen", "wafer", "axiom", "bongo", "crumb", "dwell", "eerie", "fiber", "gnome", "husky", "inert", "jaunt",
        "lemur", "macaw", "nomad", "pecan", "relic", "angel", "baker", "civic", "drama", "event", "feast", "giver",
        "hotel", "input", "judge", "karat", "lasso", "medic", "north", "outer", "petal", "quote", "radar", "scout",
        "trend", "unite", "vocal", "witch"};
    return words;
}

// Overlap: how alike different words look inside the matrix, heard alone as in the pair test's
// yardstick (listening mode, no learning). Stored associations add up in the same links, so a cue
// recalls its own partner plus every other stored partner weighted by how alike the cues are; the
// crosstalk reaches the own signal at about 1 / (cue overlap x partner overlap) pairs. Measured per
// field, with and without the space every word ends with, and with the part all words share removed.
int runWordOverlapTest(const Config& cfg) {
    const auto& all = pairWords();
    const size_t n = std::min<size_t>(80, all.size());
    const char* names[kFields] = {"Input", "Memory", "Reasoning", "Output"};
    for (int withSpace = 1; withSpace >= 0; --withSpace) {
        Session s(cfg, false);
        Patterns shape;
        for (size_t k = 0; k < n; ++k) {
            const std::string w = all[k] + (withSpace ? " " : "");
            shape.push_back(s.present(w, 4 * w.size(), 1.0f, true, w.size()));
            s.silence(kGap, false);
        }
        const size_t dim = shape[0].size(), perField = dim / kFields;
        // Shared cells: voxel channels active for many different words (hubs), where they are and
        // how excitable they are (firing threshold), against the other cells that were active.
        if (withSpace) {
            // Footprint: share of all cells a word uses while it is heard (its shape over time),
            // and at one moment (one step), against the momentary activity target.
            double foot = 0.0, footVox = 0.0;
            for (const auto& x : shape) {
                size_t on = 0, onVox = 0;
                for (size_t i2 = 0; i2 < dim; ++i2) on += x[i2] > 0.0;
                for (size_t v2 = 0; v2 < dim / C3; ++v2) {
                    bool any = false;
                    for (uint32_t c = 0; c < C3 && !any; ++c) any = x[v2 * C3 + c] > 0.0;
                    onVox += any;
                }
                foot += double(on) / double(dim) / double(n);
                footVox += double(onVox) / double(dim / C3) / double(n);
            }
            Session one(cfg, false);
            double moment = 0.0, momentVox = 0.0;
            size_t moments = 0;
            for (size_t k = 0; k < 20; ++k) {
                const std::string w = all[k] + " ";
                for (uint64_t t = 0; t < 4 * w.size(); ++t) {
                    one.present(std::string(1, w[t % w.size()]), 1, 1.0f, true, UINT64_MAX);
                    if (t < w.size()) continue;
                    const auto& st = one.matrix().voxelState();
                    size_t on = 0, onVox = 0;
                    for (size_t i2 = 0; i2 < st.size(); ++i2) on += st[i2] > 0.0f;
                    for (size_t v2 = 0; v2 < st.size() / C3; ++v2) {
                        bool any = false;
                        for (uint32_t c = 0; c < C3 && !any; ++c) any = st[v2 * C3 + c] > 0.0f;
                        onVox += any;
                    }
                    moment += double(on) / double(st.size());
                    momentVox += double(onVox) / double(st.size() / C3);
                    ++moments;
                }
                one.silence(kGap, false);
            }
            std::printf("Footprint of one word while heard: %.1f%% of cell channels (%.1f%% of voxels); at one moment: %.2f%% of cell channels (%.1f%% of voxels)\n",
                        100.0 * foot, 100.0 * footVox, 100.0 * moment / double(moments), 100.0 * momentVox / double(moments));
            // Channel preference: inside each voxel, how much of its activity over all words goes to
            // its two most used channels (2 of 16 fire at a time; with no preference the same two would
            // win only by chance), and how unevenly cells take part across words (variance of the
            // number of words a cell joins, against the binomial variance of an even share).
            {
                double top2 = 0.0, voxels = 0.0;
                for (size_t v2 = 0; v2 < dim / C3; ++v2) {
                    double per[C3] = {}, tot = 0.0;
                    for (const auto& x : shape)
                        for (uint32_t c = 0; c < C3; ++c) per[c] += x[v2 * C3 + c];
                    for (uint32_t c = 0; c < C3; ++c) tot += per[c];
                    if (tot <= 0.0) continue;
                    std::sort(per, per + C3, std::greater<double>());
                    top2 += (per[0] + per[1]) / tot;
                    voxels += 1.0;
                }
                double mean = 0.0, var = 0.0;
                std::vector<double> joins(dim, 0.0);
                for (size_t i2 = 0; i2 < dim; ++i2) {
                    for (const auto& x : shape) joins[i2] += x[i2] > 0.0;
                    mean += joins[i2] / double(dim);
                }
                for (size_t i2 = 0; i2 < dim; ++i2) var += (joins[i2] - mean) * (joins[i2] - mean) / double(dim);
                const double p = mean / double(n), binom = double(n) * p * (1.0 - p);
                std::printf("Channel preference: a voxel's two most used channels carry %.0f%% of its activity over %zu words; cells join %.2f words on average, spread %.1fx what an even share gives\n",
                            100.0 * top2 / std::max(1.0, voxels), n, mean, binom > 0.0 ? var / binom : 0.0);
            }
            const auto& th = s.matrix().voxelThresholds();
            const uint32_t N = cfg.field_dim;
            for (double level : {0.5, 0.9}) {
                std::printf("Cells active for at least %.0f%% of the words:", 100.0 * level);
                double hubAct = 0.0, allAct = 0.0, hubTh = 0.0, otherTh = 0.0, hubX = 0.0, otherX = 0.0;
                size_t hubs = 0, others = 0, hubVox[kFields] = {};
                for (size_t i2 = 0; i2 < dim; ++i2) {
                    size_t on = 0;
                    double act = 0.0;
                    for (const auto& x : shape) {
                        on += x[i2] > 0.0;
                        act += x[i2];
                    }
                    allAct += act;
                    if (on == 0) continue;
                    const size_t vox = i2 / C3;
                    const double xpos = double(vox % N);
                    if (double(on) >= level * double(n)) {
                        ++hubs;
                        hubAct += act;
                        hubTh += th[vox];
                        hubX += xpos;
                        ++hubVox[vox / (dim / C3 / kFields)];
                    } else {
                        ++others;
                        otherTh += th[vox];
                        otherX += xpos;
                    }
                }
                std::printf(" %zu cells (Input %zu, Memory %zu, Reasoning %zu, Output %zu) of %zu active cells, carrying %.0f%% of all activity\n",
                            hubs, hubVox[0], hubVox[1], hubVox[2], hubVox[3], hubs + others, allAct > 0.0 ? 100.0 * hubAct / allAct : 0.0);
                if (hubs && others)
                    std::printf("   their firing threshold %.4f vs other active cells %.4f; depth from the sensory face %.1f vs %.1f\n",
                                hubTh / double(hubs), otherTh / double(others), hubX / double(hubs), otherX / double(others));
            }
        }
        std::printf("Overlap of %zu different words heard alone (%s): mean cosine between two words\n", n,
                    withSpace ? "each followed by a space, as in the pair test" : "no space after the word");
        std::printf("  part      overlap   shared-part removed   share of activity all words share   predicted pairs 1/overlap^2\n");
        for (int f = -1; f < int(kFields); ++f) {
            const size_t lo = f < 0 ? 0 : size_t(f) * perField, hi = f < 0 ? dim : lo + perField;
            auto cut = [&](const std::vector<double>& x) { return std::vector<double>(x.begin() + long(lo), x.begin() + long(hi)); };
            std::vector<std::vector<double>> xs;
            std::vector<double> mean(hi - lo, 0.0);
            for (const auto& x : shape) {
                xs.push_back(cut(x));
                for (size_t i2 = 0; i2 < hi - lo; ++i2) mean[i2] += xs.back()[i2] / double(n);
            }
            double cos = 0.0, cosC = 0.0, shared = 0.0;
            size_t pairs = 0;
            std::vector<std::vector<double>> cs = xs;
            for (auto& x : cs)
                for (size_t i2 = 0; i2 < x.size(); ++i2) x[i2] -= mean[i2];
            for (size_t a = 0; a < n; ++a) {
                double nx = 0.0, dm = 0.0, nm = 0.0;
                for (size_t i2 = 0; i2 < xs[a].size(); ++i2) {
                    nx += xs[a][i2] * xs[a][i2];
                    dm += xs[a][i2] * mean[i2];
                    nm += mean[i2] * mean[i2];
                }
                shared += (nx > 0.0 && nm > 0.0) ? dm * dm / (nx * nm) / double(n) : 0.0;
                for (size_t c = a + 1; c < n; ++c) {
                    cos += lab::cosine(xs[a], xs[c]);
                    cosC += lab::cosine(cs[a], cs[c]);
                    ++pairs;
                }
            }
            cos /= double(pairs);
            cosC /= double(pairs);
            std::printf("  %-9s %.3f     %+.3f                 %.3f                               %.0f\n", f < 0 ? "all" : names[f],
                        cos, cosC, shared, cos > 0.0 ? 1.0 / (cos * cos) : 0.0);
        }
    }
    return 0;
}

// Look-alike words: how alike the matrix's own shapes of words that share most letters are
// (light / night), against unrelated words. The shapes are heard as in the word-pair yardstick
// (listening mode, no learning). Words recalled wrongly were mostly such look-alikes.
int runLookAlikeTest(const Config& cfg) {
    const std::vector<std::pair<std::string, std::string>> alike = {
        {"light", "night"}, {"table", "fable"}, {"cider", "rider"}, {"ember", "amber"}, {"mango", "maple"},
        {"voice", "juice"}, {"badge", "hedge"}, {"quest", "quilt"}, {"kneel", "knife"}, {"frost", "first"}};
    const std::vector<std::pair<std::string, std::string>> unrelated = {
        {"light", "candy"}, {"table", "mouse"}, {"cider", "storm"}, {"ember", "plant"}, {"mango", "river"},
        {"voice", "bench"}, {"badge", "otter"}, {"quest", "honey"}, {"kneel", "zebra"}, {"frost", "apple"}};
    Session s(cfg, false);
    std::map<std::string, std::vector<double>> shape;
    auto hear = [&](const std::string& w) {
        if (shape.count(w)) return;
        const std::string ws = w + " ";
        shape[w] = s.present(ws, 4 * ws.size(), 1.0f, true, ws.size());
        s.silence(kGap, false);
    };
    for (const auto* list : {&alike, &unrelated})
        for (const auto& [a, b] : *list) {
            hear(a);
            hear(b);
        }
    auto mean = [&](const std::vector<std::pair<std::string, std::string>>& list) {
        double m = 0.0;
        for (const auto& [a, b] : list) m += lab::cosine(shape[a], shape[b]) / double(list.size());
        return m;
    };
    const double ma = mean(alike), mu = mean(unrelated);
    std::printf("Look-alike words: similarity of shapes (1 = identical)\n");
    for (const auto& [a, b] : alike) std::printf("  %s / %s: %.3f\n", a.c_str(), b.c_str(), lab::cosine(shape[a], shape[b]));
    std::printf("  look-alike pairs %.3f vs unrelated pairs %.3f -> gap %.3f (smaller = look-alikes kept apart)\n", ma, mu,
                ma - mu);
    return 0;
}

int runWordShapeTest(const Config& cfg, bool withSpace, uint64_t hold) {
    hold = std::max<uint64_t>(1, hold); // ticks each letter is held in the steadiness part (1 = normal stream)
    std::vector<std::string> items = {"apple ", "river ", "storm ", "candy ", "light ", "mouse ", "bench ", "think "};
    if (!withSpace)
        for (auto& w : items) w.pop_back();
    Session s(cfg, false);
    const Patterns P = storeAll(s, items, kStore);
    const size_t n = P.size(), dim = P[0].size();
    std::vector<double> mean(dim, 0.0);
    for (const auto& p : P)
        for (size_t i = 0; i < dim; ++i) mean[i] += p[i] / double(n);
    Patterns C = P;
    for (auto& c : C)
        for (size_t i = 0; i < dim; ++i) c[i] -= mean[i];
    std::printf("Word shapes (untrained): pair, shared letters (not counting the space), similarity raw -> background removed\n");
    double byShared[6] = {}, bySharedC[6] = {};
    int cnt[6] = {};
    for (size_t i = 0; i < n; ++i)
        for (size_t j = i + 1; j < n; ++j) {
            int shared = 0;
            for (char ch = 'a'; ch <= 'z'; ++ch)
                shared += items[i].find(ch) != std::string::npos && items[j].find(ch) != std::string::npos;
            const double raw = lab::cosine(P[i], P[j]), cen = lab::cosine(C[i], C[j]);
            byShared[std::min(shared, 5)] += raw;
            bySharedC[std::min(shared, 5)] += cen;
            ++cnt[std::min(shared, 5)];
        }
    for (int k = 0; k < 6; ++k)
        if (cnt[k])
            std::printf("  %d shared letters (%2d pairs): alike %.3f -> %+.3f with background removed\n", k, cnt[k],
                        byShared[k] / cnt[k], bySharedC[k] / cnt[k]);
    // Share of activity in cells active for at least 6 of the 8 words, and number of such cells.
    size_t common = 0, any = 0;
    double actCommon = 0.0, actAll = 0.0;
    for (size_t i = 0; i < dim; ++i) {
        int in = 0;
        double a = 0.0;
        for (const auto& p : P) {
            in += p[i] > 0.0;
            a += p[i];
        }
        any += in > 0;
        actAll += a;
        if (in >= 6) {
            ++common;
            actCommon += a;
        }
    }
    std::printf("  cells active for >= 6 of 8 words: %.1f%% of all active cells, carrying %.1f%% of the activity\n",
                100.0 * double(common) / double(std::max<size_t>(1, any)), 100.0 * actCommon / std::max(1e-12, actAll));
    // Share of cells a word's shape uses, against a single held letter's and one moment of a word.
    {
        double wordDensity = 0.0;
        for (const auto& p : P) {
            size_t on = 0;
            for (double x : p) on += x > 0.0;
            wordDensity += double(on) / double(dim) / double(n);
        }
        Session u(cfg, false);
        const std::vector<double> letter = u.present("a", kStore, 1.0f, false, kStore / 2);
        size_t onL = 0;
        for (double x : letter) onL += x > 0.0;
        u.silence(kGap, false);
        u.present("apple ", kStore - 1, 1.0f, false, UINT64_MAX);
        const std::vector<double> moment = u.present("apple ", 1, 1.0f, false, 0);
        size_t onM = 0;
        for (double x : moment) onM += x > 0.0;
        std::printf("  share of cells used: a whole word's shape %.1f%%, one moment of a word %.1f%%, a held letter %.1f%%\n",
                    100.0 * wordDensity, 100.0 * double(onM) / double(dim), 100.0 * double(onL) / double(dim));
    }
    // Per field: cells used by one moment and by the whole word, and how alike the 3D state is
    // from one update to the next and between moments half a word apart (steadiness in time).
    {
        Session u(cfg, false);
        const std::string word = items[0];
        const uint64_t period = word.size() * hold;
        for (uint64_t t = 0; t < 10 * period; ++t) u.present(std::string(1, word[(t / hold) % word.size()]), 1, 1.0f, false, UINT64_MAX);
        std::vector<std::vector<double>> moments;
        for (uint64_t t = 0; t < 10 * period; ++t)
            moments.push_back(u.present(std::string(1, word[(t / hold) % word.size()]), 1, 1.0f, false, 0));
        // Whole-cycle shapes: the summed state over each repeat of the word; how alike are repeats?
        {
            std::vector<std::vector<double>> cycles(10);
            for (uint64_t t = 0; t < 10 * period; ++t) {
                auto& c = cycles[t / period];
                if (c.size() != moments[t].size()) c.assign(moments[t].size(), 0.0);
                for (size_t i = 0; i < c.size(); ++i) c[i] += moments[t][i];
            }
            double rep = 0.0;
            for (size_t c = 0; c + 1 < cycles.size(); ++c) rep += lab::cosine(cycles[c], cycles[c + 1]) / double(cycles.size() - 1);
            std::printf("  each letter held %llu tick(s): one repeat of the word vs the next repeat: %.3f alike\n",
                        (unsigned long long)hold, rep);
        }
        const size_t per = dim / kFields;
        std::printf("  per field (Input Memory Reasoning Output), word %s:\n", word.c_str());
        const char* label[4] = {"cells in one moment %", "cells over the word % ", "alike 3 ticks apart   ", "alike 12 ticks apart  "};
        for (int row = 0; row < 4; ++row) {
            std::printf("    %s", label[row]);
            for (uint32_t f = 0; f < kFields; ++f) {
                double v = 0.0;
                if (row == 0) {
                    for (const auto& m : moments) {
                        size_t on = 0;
                        for (size_t i = f * per; i < (f + 1) * per; ++i) on += m[i] > 0.0;
                        v += 100.0 * double(on) / double(per) / double(moments.size());
                    }
                } else if (row == 1) {
                    size_t on = 0;
                    for (size_t i = f * per; i < (f + 1) * per; ++i) {
                        bool any1 = false;
                        for (const auto& m : moments) any1 = any1 || m[i] > 0.0;
                        on += any1;
                    }
                    v = 100.0 * double(on) / double(per);
                } else {
                    const size_t lag = row == 2 ? 3 : size_t(2 * period); // 2 * period = same letter two repeats later
                    int c = 0;
                    for (size_t t = 0; t + lag < moments.size(); ++t, ++c) v += lab::cosine(moments[t], moments[t + lag], f * per, (f + 1) * per);
                    v /= std::max(1, c);
                }
                std::printf(" %7.3f", v);
            }
            std::printf("\n");
        }
    }
    // The same for a space-free comparison: how alike is each word to the lone space pattern?
    const Patterns sp = storeAll(s, {" "}, kStore);
    double simSpace = 0.0;
    for (const auto& p : P) simSpace += lab::cosine(p, sp[0]) / double(n);
    std::printf("  similarity of a word's shape to the shape of the space character alone: %.3f\n", simSpace);
    return 0;
}

// Word load: how many words can the matrix hold? Words are learned one after another (streamed);
// after 8, 16, 32 and 64 words every word learned so far is completed from its first 3 letters
// (heard once) and counted as right when what follows resembles its own stored shape more than
// any other learned word's. Reported for the learning matrix and an untrained twin (whose only
// help is the echo of the 3 letters). Chance = 1 / number of words.
int runWordLoadTest(const Config& cfg, uint64_t maxWords) {
    const std::vector<std::string> words = {
        "apple", "river", "storm", "candy", "light", "mouse", "bench", "think", "green", "house", "plant", "water", "smile",
        "dream", "cloud", "tiger", "fruit", "queen", "jolly", "knife", "lemon", "night", "ocean", "piano", "robot", "sugar",
        "table", "uncle", "voice", "whale", "zebra", "brick", "chair", "dance", "eagle", "flame", "ghost", "honey", "ivory",
        "jewel", "koala", "maple", "nurse", "olive", "pearl", "quilt", "raven", "snake", "torch", "urban", "vivid", "wheat",
        "yacht", "amber", "blaze", "crown", "drift", "elbow", "frost", "grape", "hinge", "index", "joker", "karma"};
    const size_t total = std::min<size_t>(maxWords ? maxWords : words.size(), words.size());
    std::printf("Word load: words learned one after another, each completed from its first 3 letters\n");
    std::printf("  words   learned: right  (first half / second half learned)  own-vs-best-other | untrained: right | chance\n");
    struct Row {
        size_t n, right, rightOld, rightNew;
        double margin;
    };
    std::vector<Row> rows[2];
    for (int learning = 1; learning >= 0; --learning) {
        Session s(cfg, learning == 1);
        Patterns stored;
        size_t next = 8;
        for (size_t w = 0; w < total; ++w) {
            const std::string item = words[w] + " ";
            stored.push_back(s.present(item, kStore, 1.0f, true, kStore / 2));
            s.silence(kGap, true);
            if (w + 1 == next || w + 1 == total) {
                Row r{w + 1, 0, 0, 0, 0.0};
                std::string mistakes;
                for (size_t k = 0; k <= w; ++k) {
                    s.present(words[k].substr(0, 3), 3, 1.0f, false, UINT64_MAX);
                    const std::vector<double> after = s.silence(T(40), false, 0);
                    s.silence(kGap, false);
                    double own = lab::cosine(after, stored[k]), best = -1.0;
                    size_t bestJ = k;
                    for (size_t j = 0; j <= w; ++j) {
                        if (j == k) continue;
                        const double sim = lab::cosine(after, stored[j]);
                        if (sim > best) {
                            best = sim;
                            bestJ = j;
                        }
                    }
                    const bool ok = own > best;
                    if (!ok && learning) mistakes += " " + words[k] + ">" + words[bestJ];
                    r.right += ok;
                    (k < (w + 1) / 2 ? r.rightOld : r.rightNew) += ok;
                    r.margin += (own - best) / double(w + 1);
                }
                rows[learning].push_back(r);
                std::printf("  .. %s, %zu words: %zu right (%.0f%%), first half %zu, second half %zu\n",
                            learning ? "learned" : "untrained", r.n, r.right, 100.0 * double(r.right) / double(r.n),
                            r.rightOld, r.rightNew);
                if (!mistakes.empty()) std::printf("     mixed up (word>taken for):%s\n", mistakes.c_str());
                std::fflush(stdout);
                next *= 2;
            }
        }
    }
    for (size_t i = 0; i < rows[1].size(); ++i) {
        const Row& l = rows[1][i];
        const Row& u = rows[0][i];
        std::printf("  %4zu    %3zu (%3.0f%%)   %3zu / %3zu                          %+.3f           | %3zu (%3.0f%%)      | %.0f%%\n",
                    l.n, l.right, 100.0 * double(l.right) / double(l.n), l.rightOld, l.rightNew, l.margin, u.right,
                    100.0 * double(u.right) / double(u.n), 100.0 / double(l.n));
    }
    return 0;
}

// Pair load: memory that an echo cannot fake. Word pairs ("apple river ") are learned one pair
// after another; then only the first word is heard once and the silence that follows is compared
// with the shape every pair's SECOND word had while it was being learned. Right = the own
// partner is the best match. The cue contains nothing of the partner, so an untrained twin is
// at chance (1 / number of pairs). Tested after 4, 8, 16 and 32 pairs.
// Alphabet (stage 1 of letters -> words -> sentences), against an untrained twin.
//  1. Every letter: the 26 letters are stored one after another; each is recalled from a 40% cue
//     and must be most like its own stored pattern.
//  2. The alphabet in order: the 25 steps "a b", "b c", ... "y z" are taught like word pairs (10
//     times each, with pauses); hearing a letter, the next one must lead at the moment of recall
//     (ticks 7-13 after it), against every letter heard alone.
// Passes when the learned brain gets all 26 letters and all 25 steps.
// Moment of recall for single letters (1D ticks after the cue ends): a letter's partner follows it
// two ticks later while learning, so it comes back much sooner than a word's partner.
constexpr uint64_t kLetterFrom = 4, kLetterTo = 12; // ticks 5-12 (measured on dev brains 3004-3007: the next letter is fully up from tick 5)
// Letters in the alphabet are held kLetterHold ticks each, like saying a letter's name: a letter
// followed by a space every 2 ticks never reaches the 3D level, whose clock restarts at every space
// and steps only every ~2.6 ticks. Every letter is recalled from a kLetterCue glimpse.
constexpr uint64_t kLetterHold = 3;
constexpr float kLetterCue = 0.2f;

int runAlphabetTest(const Config& cfg) {
    std::vector<std::string> letters;
    for (char c = 'a'; c <= 'z'; ++c) letters.push_back(std::string(1, c));
    std::printf("Alphabet: 26 letters recognised from a %.0f%% cue, and 25 steps of the alphabet in order (letters held %llu ticks)\n",
                100.0 * kLetterCue, (unsigned long long)kLetterHold);
    size_t right[2][2] = {};
    std::string missedLetters, missedSteps;
    const int alphaPasses = std::getenv("NCM_ALPHABET_PASSES") ? std::max(1, std::atoi(std::getenv("NCM_ALPHABET_PASSES"))) : 1;
    if (alphaPasses > 1) std::printf("  practised in %d passes\n", alphaPasses);
    for (int learning = 1; learning >= 0; --learning) {
        // 1. Every letter.
        {
            Session s(cfg, learning == 1);
            // NCM_ALPHABET_PASSES: the letters are practised again in every pass (the last pass's
            // patterns are the stored ones).
            Patterns stored;
            for (int pass = 0; pass < alphaPasses; ++pass) stored = storeAll(s, letters, kStore);
            const Patterns recalled = recallAll(s, letters, kLetterCue);
            const auto sims = lab::similarityMatrix(recalled, stored);
            for (size_t k = 0; k < letters.size(); ++k) {
                size_t best = 0;
                for (size_t j = 1; j < letters.size(); ++j)
                    if (sims[k][j] > sims[k][best]) best = j;
                right[learning][0] += best == k;
                if (learning && best != k) missedLetters += " " + letters[k] + ">" + letters[best];
            }
        }
        // 2. The alphabet in order.
        {
            Session s(cfg, learning == 1);
            for (int pass = 0; pass < alphaPasses; ++pass)
            for (size_t k = 0; k + 1 < letters.size(); ++k) {
                for (int r = 0; r < 10; ++r) {
                    s.present(letters[k], kLetterHold, 1.0f, true, UINT64_MAX);
                    s.present(letters[k + 1], kLetterHold, 1.0f, true, UINT64_MAX);
                    s.silence(T(30), true);
                }
                s.silence(kGap, true);
            }
            s.setLearning(false);
            Patterns alone;
            for (const auto& l : letters) {
                alone.push_back(s.present(l, 4 * kLetterHold, 1.0f, true, kLetterHold));
                s.silence(kGap, false);
            }
            s.setLearning(learning == 1);
            std::vector<double> tickRight(20, 0.0), tickActive(20, 0.0);
            for (size_t k = 0; k + 1 < letters.size(); ++k) {
                s.present(letters[k], kLetterHold, 1.0f, false, UINT64_MAX);
                std::vector<double> moment;
                for (uint64_t t = 0; t < T(40); ++t) {
                    s.silence(1, false);
                    std::vector<double> snap;
                    s.accumulate(snap);
                    if (moment.size() != snap.size()) moment.assign(snap.size(), 0.0);
                    if (t >= kLetterFrom && t < kLetterTo)
                        for (size_t i = 0; i < snap.size(); ++i) moment[i] += snap[i];
                    // Tick by tick (diagnostic): is the next letter the most alike now?
                    if (learning && t < tickRight.size()) {
                        double tot = 0.0;
                        for (double x : snap) tot += x;
                        tickActive[t] += tot > 0.0 ? 1.0 : 0.0;
                        double own = lab::cosine(snap, alone[k + 1]), other = -2.0;
                        for (size_t j = 0; j < letters.size(); ++j)
                            if (j != k && j != k + 1) other = std::max(other, lab::cosine(snap, alone[j]));
                        tickRight[t] += tot > 0.0 && own > other ? 1.0 : 0.0;
                    }
                }
                s.silence(kGap, false);
                size_t best = k == 0 ? 1 : 0;
                double bestSim = -2.0;
                for (size_t j = 0; j < letters.size(); ++j) {
                    if (j == k) continue; // the letter just heard
                    const double c = lab::cosine(moment, alone[j]);
                    if (c > bestSim) {
                        bestSim = c;
                        best = j;
                    }
                }
                right[learning][1] += best == k + 1 && bestSim > 0.0;
                if (learning && !(best == k + 1 && bestSim > 0.0))
                    missedSteps += " " + letters[k] + ">" + (bestSim > 0.0 ? letters[best] : std::string("(nothing)"));
            }
            if (learning) {
                std::printf("  next letter tick by tick after the cue (share of steps right / share with any activity):");
                for (size_t t = 0; t < tickRight.size(); ++t)
                    std::printf(" %zu:%.0f/%.0f", t + 1, 100.0 * tickRight[t] / 25.0, 100.0 * tickActive[t] / 25.0);
                std::printf("\n");
            }
        }
    }
    std::printf("  every letter:          learned %zu of 26 (untrained twin %zu of 26)%s%s\n", right[1][0], right[0][0],
                missedLetters.empty() ? "" : ", mixed up:", missedLetters.c_str());
    std::printf("  alphabet in order:     learned %zu of 25 (untrained twin %zu of 25)%s%s\n", right[1][1], right[0][1],
                missedSteps.empty() ? "" : ", wrong next letter:", missedSteps.c_str());
    const bool pass = right[1][0] == 26 && right[1][1] == 25;
    std::printf("  alphabet: %s\n", pass ? "PASS (every letter, every step)" : "FAIL");
    return pass ? 0 : 3;
}

// Observation lab: feeds one brain a stimulus script and does nothing else (no grading); run it
// with the activity monitor (NCM_MONITOR, NCM_MONITOR_VOXELS=1) and read the story with
// tools/monitor/read_monitor.py --story. NCM_SCRIPT = steps separated by ';':
//   say:WORD[:N[:R]]        hear WORD and a space, N times (default 1), R ticks of silence after
//                           each (default 30)
//   seq:W1,W2,...[:N[:R]]   hear the words in order (one space between), N times, R silence after
//   cue:TEXT[:R]            hear TEXT (no space), learning off, then R ticks of silence (default 30)
//   slow:WORD:H[:N[:R]]     hear WORD and a space with every character held H ticks, N times, R silence
//   hold:X:T                hold character X for T ticks
//   rest:T                  silence for T ticks
//   learn:1 | learn:0       learning on (default) or off for the following steps
//   sleep:T[:ETA[:LEVEL]]   sleep T ticks: faint random nudges (LEVEL, default 0.1) replay what it knows,
//                           links firing together weakened by ETA (default 0.002) - unlearning
//   report:TAG              print the learned links' state (BRAINREPORT json line)
//   still:1 | still:0       lessons that change nothing (to show words for the record) / back to normal
//   good | bad              right or wrong for what was just done (feedback_tau brains; only while learning)
//   voice                   record every letter's shape (heard alone) for speaking
//   speak:N[:H]             say N letters: each time the letter the brain now expects most (held H
//                           ticks), heard back by the brain itself; '_' = nothing expected
// An underscore in a text stands for a space (cue:the_cat), since the script travels without spaces.
// NCM_STATE_IN / NCM_STATE_OUT continue a saved brain.
int runScriptTest(const Config& cfg) {
    const char* env = std::getenv("NCM_SCRIPT");
    std::string script = env && *env ? env : "say:apple:10:30;rest:200;cue:app:40";
    // Playground (long lessons over many runs): NCM_SCRIPT_FILE holds the script, NCM_SCRIPT_START
    // skips the steps an earlier run already did, and NCM_DEADLINE_SEC stops before the next step once
    // that much wall time has passed, so the brain is saved just before the machine's time runs out.
    if (const char* file = std::getenv("NCM_SCRIPT_FILE"); file && *file) {
        std::ifstream in(file);
        std::stringstream buf;
        buf << in.rdbuf();
        script = buf.str();
        script.erase(std::remove(script.begin(), script.end(), '\n'), script.end());
        script.erase(std::remove(script.begin(), script.end(), '\r'), script.end());
    }
    const uint64_t startAt = std::getenv("NCM_SCRIPT_START") ? std::strtoull(std::getenv("NCM_SCRIPT_START"), nullptr, 10) : 0;
    const double deadline = std::getenv("NCM_DEADLINE_SEC") ? std::atof(std::getenv("NCM_DEADLINE_SEC")) : 0.0;
    const auto began = std::chrono::steady_clock::now();
    std::replace(script.begin(), script.end(), '_', ' ');
    if (script.size() < 4000) std::printf("Observation script: %s\n", script.c_str());
    else std::printf("Observation script: %zu characters, from step %llu\n", script.size(), (unsigned long long)startAt);
    std::unique_ptr<Session> learner = std::make_unique<Session>(cfg, true);
    Session& s = *learner;
    if (const char* in = std::getenv("NCM_STATE_IN"); in && *in) {
        StateFile st(in, false);
        s.state(st);
        std::printf("  continued the brain saved in %s\n", in);
    }
    auto split = [](const std::string& text, char sep) {
        std::vector<std::string> parts;
        std::string cur;
        for (char c : text) {
            if (c == sep) {
                parts.push_back(cur);
                cur.clear();
            } else {
                cur += c;
            }
        }
        parts.push_back(cur);
        return parts;
    };
    auto num = [](const std::vector<std::string>& f, size_t i, uint64_t fallback) {
        return f.size() > i && !f[i].empty() ? std::strtoull(f[i].c_str(), nullptr, 10) : fallback;
    };
    // One run of the script on a session (the learner, then optionally its untrained twin).
    auto run = [&](Session& s) -> int {
    // Speech (op voice, op speak): each letter's shape heard alone is its "voice" template; speaking
    // = reading which letter the brain's activity now expects most (shapes centred, the letter just
    // said excluded), saying it, and hearing itself say it (the self-hearing loop), letter by letter.
    std::vector<std::vector<double>> voice;
    const std::string alphabet = "abcdefghijklmnopqrstuvwxyz";
    auto recordVoice = [&](Session& ss) {
        voice.clear();
        for (char ch : alphabet) {
            std::vector<double> acc = ss.present(std::string(1, ch), 3, 1.0f, false, 0);
            for (int k = 0; k < 2; ++k) {
                ss.silence(1, false);
                ss.accumulate(acc);
            }
            voice.push_back(acc);
            ss.silence(30, false);
        }
        std::vector<double> mean(voice[0].size(), 0.0);
        for (const auto& v : voice)
            for (size_t k = 0; k < v.size(); ++k) mean[k] += v[k] / double(voice.size());
        for (auto& v : voice)
            for (size_t k = 0; k < v.size(); ++k) v[k] -= mean[k];
        voice.push_back(mean); // last entry: the mean (to centre what is heard)
    };
    bool learn = true;
    // Speaking loop (talk, practice): wait up to 8 silent ticks for the mouth's sheet cells to show a
    // letter (best match, not the one just said), say it, hear itself (at selfFrac strength), go on, until
    // a space, silence or maxN letters. learnOn: whether hearing itself is learnt (practice).
    // firstWait: silent ticks it may wait for its first letter; doubles: the letter just said may come again
    // once a silent tick has passed (for "apple"); leadSpace: a space before any letter does not end it.
    auto speakOut = [&](Session& ss, uint64_t maxN, float selfFrac, bool learnOn, int firstWait = 8, bool doubles = false,
                        bool leadSpace = false, uint64_t letterHold = 1, uint64_t firstGap = 0) {
        const std::string letters = " abcdefghijklmnopqrstuvwxyz";
        std::string said;
        char last = 0;
        for (uint64_t k = 0; k < maxN; ++k) {
            char pick = 0;
            const int wait = said.empty() ? firstWait : 8;
            // speak_gapless: first look right away (the tick it heard the last letter), then wait in silence
            const int w0 = cfg.speak_gapless > 0.5f ? -1 : 0;
            for (int w = w0; w < wait && !pick; ++w) {
                if (w >= 0) ss.silence(1, false);
                std::vector<uint32_t> on = ss.matrix().readMotorSheets();
                std::sort(on.begin(), on.end());
                double best = 0.0;
                for (char ch : letters) {
                    if (ch == last && !(doubles && w != w0)) continue; // a double needs a second look
                    if (ch == ' ' && leadSpace && said.empty()) continue;
                    const auto& fp = ss.codebook().fingerprint(char32_t(uint8_t(ch)));
                    size_t hit = 0;
                    for (uint32_t q : fp) hit += std::binary_search(on.begin(), on.end(), q) ? 1 : 0;
                    const double ov = fp.empty() ? 0.0 : double(hit) / double(fp.size());
                    if (ov > best) best = ov, pick = ch;
                }
            }
            if (!pick || pick == ' ') break;
            said += pick;
            last = pick;
            if (cfg.speak_ior > 0.0f) // competitive queuing: the letter just said is held back for a while
                const_cast<NeuralCellularMatrix&>(ss.matrix()).inhibitMotor(ss.codebook().fingerprint(char32_t(uint8_t(pick))), cfg.speak_ior);
            if (k == 0 && firstGap) ss.silence(firstGap, false); // spellout: after the first letter, the same pause as in the lessons
            ss.present(std::string(1, pick), letterHold, selfFrac, learnOn, UINT64_MAX); // it hears itself (held letterHold ticks)
        }
        return said;
    };
    const bool learns = s.learning(); // the twin never learns, whatever the script says
    if (script.find("report:") != std::string::npos) s.watchActivity(true); // reports show activity while hearing
    uint64_t tick = 0, index = 0, shapeLessons = 0;
    for (const std::string& step : split(script, ';')) {
        if (step.empty()) continue;
        const std::vector<std::string> f = split(step, ':');
        const uint64_t here = index++;
        if (here < startAt) {
            if (f[0] == "learn") learn = num(f, 1, 1) != 0; // keep the learning switch as it was
            continue;
        }
        if (deadline > 0.0 && std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count() >= deadline) {
            std::printf("  STOPPED_AT %llu\n", (unsigned long long)here);
            return 0;
        }
        const std::string& op = f[0];
        const uint64_t start = tick;
        const size_t ahead = size_t(std::max(1.0f, cfg.speak_ahead + 0.5f)); // speak_learn 2: how many letters ahead
        if (op == "say" || op == "seq") {
            std::string text;
            for (const std::string& w : split(f.size() > 1 ? f[1] : "", ',')) text += (text.empty() ? "" : " ") + w;
            text += " ";
            const uint64_t n = num(f, 2, 1), rest = num(f, 3, 30);
            if (cfg.word_shape > 0.5f && text.find(' ') + 1 != text.size()) { // a sentence: each word as its own shape
                const std::vector<std::string> sent = split(f.size() > 1 ? f[1] : "", ',');
                const uint64_t hold = cfg.word_hold > 0.5f ? uint64_t(cfg.word_hold + 0.5f) : 8;
                for (uint64_t k = 0; k < n; ++k) {
                    for (const std::string& w : sent) {
                        if (w.empty()) continue;
                        s.mouthShape(learn ? &s.wordShape(w) : nullptr);
                        s.presentShape(w, hold, learn);
                        s.present(" ", 1, 1.0f, learn, UINT64_MAX);
                        s.mouthShape(nullptr);
                        tick += hold + 1;
                    }
                    s.silence(rest, learn);
                    tick += rest;
                }
            } else
            if (cfg.word_shape > 0.5f && text.find(' ') + 1 == text.size()) { // the word as its own shape
                const std::string w = text.substr(0, text.size() - 1);
                const bool modOut = std::getenv("NCM_SAY_MOD") != nullptr; // debug: learning strength per word
                if (modOut) s.resetModulatorMean();
                const uint64_t hold = cfg.word_hold > 0.5f ? uint64_t(cfg.word_hold + 0.5f) : uint64_t(w.size());
                for (uint64_t k = 0; k < n; ++k) {
                    const bool teach = learn && double(shapeLessons) + 0.5 >= double(cfg.word_mouth_from);
                    s.mouthShape(teach ? &s.wordShape(w) : nullptr); // imitation: the mouth shows the same word
                    s.presentShape(w, hold, learn);
                    s.present(" ", 1, 1.0f, learn, UINT64_MAX);    // its end: the whole word, learnt as one moment
                    s.mouthShape(nullptr);
                    s.silence(rest, learn);
                    tick += hold + 1 + rest;
                }
                ++shapeLessons;
                if (modOut) std::printf("SAYMOD %s %.4f change %.2f scaled %.2f\n", w.c_str(), s.meanModulator(),
                                        s.matrix().learningStats().change, s.matrix().learningStats().scaled);
            } else
            for (uint64_t k = 0; k < n; ++k) {
                // speak_onset: another repetition follows, so after the word's end comes its start again
                const bool wrap = cfg.speak_onset > 0.5f && learn && k + 1 < n;
                for (size_t q = 0; q < text.size(); ++q) { // speak_learn 2: the mouth is shown the letter about to come
                    s.mouthTeacher(q + ahead < text.size() ? text[q + ahead] : wrap ? text[(q + ahead) % text.size()] : 0);
                    if (cfg.speak_plan > 0.0f && learn && (q + 1 == text.size() || cfg.speak_plan_whole > 0.5f) && text.find(' ') + 1 == text.size())
                        s.mouthPlan(text.substr(0, text.size() - 1), cfg.speak_plan); // at the word's end: the whole word's plan
                    s.present(std::string(1, text[q]), 1, 1.0f, learn, UINT64_MAX);
                }
                s.mouthTeacher(0);
                s.silence(rest, learn);
                tick += text.size() + rest;
                if (cfg.speak_practice > 0.5f && learn && k + 1 == n / 2 && text.size() > 3) { // practise out loud
                    for (size_t q = 0; q < 2; ++q) {
                        s.mouthTeacher(q + ahead < text.size() ? text[q + ahead] : 0);
                        s.present(std::string(1, text[q]), 1, 1.0f, true, UINT64_MAX);
                    }
                    s.mouthTeacher(0);
                    speakOut(s, text.size() - 2, std::clamp(1.0f - cfg.self_voice, 0.05f, 1.0f), true);
                    s.silence(rest, learn);
                    tick += text.size() + rest;
                }
            }
        } else if (op == "slow") {
            const std::string text = (f.size() > 1 ? f[1] : "") + " ";
            const uint64_t hold = std::max<uint64_t>(1, num(f, 2, 3)), n = num(f, 3, 1), rest = num(f, 4, 30);
            for (uint64_t k = 0; k < n; ++k) {
                for (size_t q = 0; q < text.size(); ++q) {
                    s.mouthTeacher(q + ahead < text.size() ? text[q + ahead] : 0);
                    s.present(std::string(1, text[q]), hold, 1.0f, learn, UINT64_MAX);
                }
                s.mouthTeacher(0);
                s.silence(rest, learn);
                tick += text.size() * hold + rest;
            }
        } else if (op == "sleep") {
            const uint64_t tt = num(f, 1, 600);
            const float eta = f.size() > 2 && !f[2].empty() ? float(std::atof(f[2].c_str())) : 0.002f;
            const float level = f.size() > 3 && !f[3].empty() ? float(std::atof(f[3].c_str())) : 0.1f;
            s.sleep(tt, learn ? eta : 0.0f, level, 0.01f);
            tick += tt;
        } else if (op == "voice") {
            recordVoice(s);
            tick += alphabet.size() * 35;
        } else if (op == "speak") {
            if (voice.empty()) {
                recordVoice(s);
                tick += alphabet.size() * 35;
            }
            const uint64_t n = num(f, 1, 8), hold = std::max<uint64_t>(1, num(f, 2, 1));
            std::string said;
            char last = 0;
            const std::vector<double>& mean = voice.back();
            // NCM_SPEAK_RISING=1: read only what is newly lighting up (rising activity), where an
            // expectation shows, instead of everything active (which is mostly the echo of what was heard).
            const bool rising = std::getenv("NCM_SPEAK_RISING") && std::atoi(std::getenv("NCM_SPEAK_RISING")) > 0;
            std::vector<double> before;
            s.accumulate(before);
            for (uint64_t k = 0; k < n; ++k) {
                std::vector<double> now;
                s.silence(1, false);
                s.accumulate(now);
                std::vector<double> raw = now;
                if (rising)
                    for (size_t q = 0; q < now.size(); ++q) now[q] = std::max(0.0, now[q] - before[q]);
                else
                    for (size_t q = 0; q < now.size(); ++q) now[q] -= mean[q];
                double best = -2.0;
                char pick = '?';
                for (size_t a = 0; a < alphabet.size(); ++a) {
                    if (alphabet[a] == last) continue;
                    const double cs = lab::cosine(now, voice[a]);
                    if (cs > best) best = cs, pick = alphabet[a];
                }
                if (best <= 0.0) { // nothing expected: the brain falls silent
                    said += '_';
                    last = 0;
                    tick += 1;
                    continue;
                }
                said += pick;
                last = pick;
                before = raw;
                s.present(std::string(1, pick), hold, 1.0f, false, UINT64_MAX); // it hears itself
                before.clear();
                s.accumulate(before);
                tick += 1 + hold;
            }
            std::printf("  spoke: \"%s\"\n", said.c_str());
        } else if (op == "talk") {
            // talk:CUE:MAX - speaking step 3: hear CUE, then speak: wait (up to 8 silent ticks) for the
            // mouth's sheet cells to show a letter (the best match, not the one just said), say it, hear
            // itself say it (at 1 - self_voice strength), and go on, until a space, silence or MAX letters.
            const std::string cueText = f.size() > 1 ? f[1] : "";
            const uint64_t maxN = num(f, 2, 8);
            for (char ch : cueText) s.present(std::string(1, ch), 1, 1.0f, false, UINT64_MAX);
            const std::string said = speakOut(s, maxN, std::clamp(1.0f - cfg.self_voice, 0.05f, 1.0f), false);
            tick += 2 * maxN;
            std::printf("TALK {\"cue\": \"%s\", \"said\": \"%s\"}\n", cueText.c_str(), said.c_str());
            tick += cueText.size();
        } else if (op == "trace") {
            // trace:WORD:GAP:FRAC - speaking diagnosis, teacher-forced: Cosmos hears WORD's letters itself (at FRAC
            // strength, GAP silent ticks after each, as when it speaks); after each letter (and its gap) the
            // mouth's best letter and its overlap. Right = the word's next letter (a space after the last).
            const std::string word = f.size() > 1 ? f[1] : "";
            const uint64_t gap = num(f, 2, 0);
            const float frac = f.size() > 3 && !f[3].empty() ? float(std::atof(f[3].c_str())) : 1.0f;
            const std::string letters = " abcdefghijklmnopqrstuvwxyz";
            std::string top, ovs, second;
            char buf[32];
            for (char ch : word) {
                s.present(std::string(1, ch), 1, frac, false, UINT64_MAX);
                if (gap) s.silence(gap, false);
                std::vector<uint32_t> on = s.matrix().readMotorSheets();
                std::sort(on.begin(), on.end());
                double best = 0.0, best2 = 0.0;
                char pick = '-', pick2 = '-';
                for (char c : letters) {
                    const auto& fp = s.codebook().fingerprint(char32_t(uint8_t(c)));
                    size_t hit = 0;
                    for (uint32_t q : fp) hit += std::binary_search(on.begin(), on.end(), q) ? 1 : 0;
                    const double ov = fp.empty() ? 0.0 : double(hit) / double(fp.size());
                    if (ov > best) best2 = best, pick2 = pick, best = ov, pick = c;
                    else if (ov > best2) best2 = ov, pick2 = c;
                }
                top += pick == ' ' ? '_' : pick;
                second += pick2 == ' ' ? '_' : pick2;
                std::snprintf(buf, sizeof buf, "%s%.3f", ovs.empty() ? "" : ", ", best);
                ovs += buf;
            }
            std::printf("TRACE {\"word\": \"%s\", \"gap\": %llu, \"frac\": %.2f, \"top\": \"%s\", \"second\": \"%s\", \"ov\": [%s]}\n",
                        word.c_str(), (unsigned long long)gap, double(frac), top.c_str(), second.c_str(), ovs.c_str());
            tick += word.size() * (1 + gap);
        } else if (op == "drift") {
            // drift:WORD:HOLD - diagnostic (no learning): hear WORD's shape (word_shape) or letters for HOLD ticks;
            // after every tick, how alike the deep state is to the state after tick 4 (per field, cosine).
            const std::string w = f.size() > 1 ? f[1] : "";
            const uint64_t hold = num(f, 2, 16);
            std::vector<std::vector<double>> snaps;
            for (uint64_t t = 0; t < hold; ++t) {
                if (cfg.word_shape > 0.5f) s.presentShape(w, 1, false);
                else s.present(std::string(1, w[t % w.size()]), 1, 1.0f, false, UINT64_MAX);
                const auto& st = s.matrix().voxelState();
                snaps.emplace_back(st.begin(), st.end());
            }
            const size_t per = snaps.empty() ? 0 : snaps[0].size() / kFields;
            std::string out;
            for (uint32_t k = 0; k < kFields; ++k) {
                out += k ? "],[" : "[[";
                for (size_t t = 0; t < snaps.size(); ++t) {
                    char b[24];
                    std::snprintf(b, sizeof b, "%s%.3f", t ? "," : "",
                                  snaps.size() > 3 ? lab::cosine(snaps[3], snaps[t], k * per, (k + 1) * per) : 0.0);
                    out += b;
                }
            }
            std::printf("DRIFT {\"word\":\"%s\",\"vs_tick4\":%s]]}\n", w.c_str(), out.c_str());
            s.silence(60, false);
            tick += hold + 60;
        } else if (op == "complete") {
            // complete:WORD:FRACTION:TICKS - completion gauge (I-01b, read only, nothing learns; needs word_shape).
            // 1. Hear the FULL shape (and its space, as in repeat); the deep state at the first look (right after
            //    the space, before any silent tick, so recall_hold cannot change it; review-02) is the target. The
            //    30 silent ticks after it still run (the mouth's best share of the word is reported, as before).
            //    2. 150 silent ticks. 3. Hear a FRACTION of the shape (lab::thin, as repeat's partial cue), then its
            //    space. 4. After each of TICKS silent ticks: cosine of the deep state with the target, per field.
            //    Rising = the rest of the pattern is filled in (completion); falling = only an echo. Active voxels
            //    per field are printed once just before the cue (did the rest end quiet?) and after every silent
            //    tick (a blend or hum shows as the count climbing while the cosine looks fine).
            const std::string word = f.size() > 1 ? f[1] : "";
            const double part = f.size() > 2 && !f[2].empty() ? std::atof(f[2].c_str()) : 0.4;
            const uint64_t T = num(f, 3, 30);
            if (cfg.word_shape < 0.5f || word.empty()) {
                std::printf("COMPLETE {\"word\":\"%s\",\"frac\":%.2f,\"error\":\"needs word_shape\"}\n", word.c_str(), part);
            } else {
                const uint64_t hold = cfg.word_hold > 0.5f ? uint64_t(cfg.word_hold + 0.5f) : uint64_t(word.size());
                const std::vector<uint32_t> full = s.wordShape(word);
                auto mouthOwn = [&]() { // the share of the word's own shape that is on the mouth now
                    std::vector<uint32_t> on = s.matrix().readMotorSheets();
                    std::sort(on.begin(), on.end());
                    size_t hit = 0;
                    for (uint32_t q : full) hit += std::binary_search(on.begin(), on.end(), q) ? 1 : 0;
                    return full.empty() ? 0.0 : double(hit) / double(full.size());
                };
                // 1. the target
                s.presentShape(word, hold, false);
                s.present(" ", 1, 1.0f, false, UINT64_MAX);
                std::vector<double> target;
                double bestOwn = -1.0;
                int bestTick = -1;
                {
                    const auto& st = s.matrix().voxelState(); // the first look: the target
                    target.assign(st.begin(), st.end());
                }
                for (int w = -1; w < 30; ++w) {
                    if (w >= 0) s.silence(1, false);
                    const double own = mouthOwn();
                    if (own > bestOwn) bestOwn = own, bestTick = w;
                }
                // 2. rest
                s.silence(150, false);
                auto activeRow = [&]() { // active voxels per field now
                    const auto& st = s.matrix().voxelState();
                    const size_t perF = st.size() / kFields;
                    std::string r = "[";
                    for (uint32_t k = 0; k < kFields; ++k) {
                        size_t n = 0;
                        for (size_t v = k * perF / C3; v < (k + 1) * perF / C3; ++v) {
                            bool on = false;
                            for (uint32_t c = 0; c < C3 && !on; ++c) on = st[v * C3 + c] != 0.0f;
                            n += on ? 1 : 0;
                        }
                        r += (k ? "," : "") + std::to_string(n);
                    }
                    return r + "]";
                };
                const std::string activeBefore = activeRow();
                // 3. the partial cue (exactly as repeat's partial branch; a full cue at FRACTION >= 1)
                if (part < 0.999 && part > 0.0) {
                    const auto cue = lab::thin(full, float(part), cfg.itemSeed(), word[0]);
                    for (uint64_t t = 0; t < hold; ++t) s.tick(&cue, &full, false);
                } else {
                    s.presentShape(word, hold, false);
                }
                s.present(" ", 1, 1.0f, false, UINT64_MAX);
                // 4. silent ticks: how alike the deep state is to the target, per field
                const size_t per = target.size() / kFields;
                std::vector<std::string> rows(kFields);
                std::string activeTicks;
                for (uint64_t t = 0; t < T; ++t) {
                    s.silence(1, false);
                    activeTicks += (t ? "," : "") + activeRow();
                    const auto& st = s.matrix().voxelState();
                    const std::vector<double> now(st.begin(), st.end());
                    for (uint32_t k = 0; k < kFields; ++k) {
                        char b[24];
                        std::snprintf(b, sizeof b, "%s%.4f", t ? "," : "", lab::cosine(now, target, k * per, (k + 1) * per));
                        rows[k] += b;
                    }
                }
                std::string out;
                for (uint32_t k = 0; k < kFields; ++k) out += std::string(k ? ",[" : "[") + rows[k] + "]";
                // target_tick -1 = the first look (the target); target_own / mouth_best_tick = the mouth's best share
                // of the word in the 31 looks after the full shape (kept under the old key for ab.py).
                std::printf("COMPLETE {\"word\":\"%s\",\"frac\":%.2f,\"target_tick\":-1,\"mouth_best_tick\":%d,\"target_own\":%.3f,"
                            "\"active_before\":%s,\"active\":[%s],\"cos\":[%s]}\n",
                            word.c_str(), part, bestTick, bestOwn, activeBefore.c_str(), activeTicks.c_str(), out.c_str());
                tick += hold + 1 + 30 + 150 + hold + 1 + T;
            }
        } else if (op == "probe") {
            // probe:WORD:FRACTION:TICKS:TARGET - drive probe (I-01h, audit-01 finding 4; read only, nothing learns;
            // needs word_shape). TARGET 1 (default): first the target as in complete (the full shape and its
            // space; the deep state at the first look; 30 silent looks; 150 silent ticks). TARGET 0: no target,
            // straight to the cue (as repeat). Then a FRACTION of the shape (lab::thin, as repeat), its space, and
            // TICKS silent ticks (default 20). After the last cue tick, the space and every silent tick one PROBE
            // line: per field and voxel group the voxel count and the mean fixed drive, learned drive and all
            // positive input per voxel on the last 3D step ("step":0 = no 3D step this tick, values are the
            // last step's). Groups: kept = target voxel firing now, missing = target voxel silent now, extra =
            // other voxel firing, rest = other voxel silent (without a target every voxel is extra or rest).
            // Active voxels = kept + extra. Also one PROBE_LINKS line: learned link blocks per voxel with any
            // non-zero weight [near, long, 4d, cue] per field, for all voxels and inside the target (I-01i), and
            // settle_cap's heard counts per field after the full shape and after the cue.
            const std::string word = f.size() > 1 ? f[1] : "";
            const double part = f.size() > 2 && !f[2].empty() ? std::atof(f[2].c_str()) : 0.4;
            const uint64_t T = num(f, 3, 20);
            const bool withTarget = num(f, 4, 1) != 0;
            if (cfg.word_shape < 0.5f || word.empty()) {
                std::printf("PROBE {\"word\":\"%s\",\"frac\":%.2f,\"error\":\"needs word_shape\"}\n", word.c_str(), part);
            } else {
                const auto& mat = s.matrix();
                const uint64_t hold = cfg.word_hold > 0.5f ? uint64_t(cfg.word_hold + 0.5f) : uint64_t(word.size());
                const std::vector<uint32_t> full = s.wordShape(word);
                const size_t nv = mat.voxelState().size() / C3;
                auto isOn = [&](size_t v) {
                    const auto& st = mat.voxelState();
                    for (uint32_t c = 0; c < C3; ++c)
                        if (st[v * C3 + c] != 0.0f) return true;
                    return false;
                };
                auto counts = [](const auto& a) {
                    std::string r = "[";
                    for (size_t k = 0; k < a.size(); ++k) r += (k ? "," : "") + std::to_string(a[k]);
                    return r + "]";
                };
                std::vector<uint8_t> target(nv, 0);
                std::string heardFull = "[]";
                uint64_t used = 0;
                if (withTarget) {
                    s.presentShape(word, hold, false);
                    s.present(" ", 1, 1.0f, false, UINT64_MAX);
                    heardFull = counts(mat.heardCounts());
                    for (size_t v = 0; v < nv; ++v) target[v] = isOn(v) ? 1 : 0;
                    s.silence(30, false);
                    s.silence(150, false);
                    used += hold + 1 + 180;
                }
                // Links: all voxels, and inside the target (the word's own learned partners).
                const auto la = mat.linkBlocks();
                const auto lt = withTarget ? mat.linkBlocks(&target) : decltype(la){};
                auto linkRow = [](const auto& l) {
                    std::string r = "[";
                    for (size_t k = 0; k < l.size(); ++k) {
                        char b[96];
                        std::snprintf(b, sizeof b, "%s[%.2f,%.2f,%.2f,%.2f]", k ? "," : "", l[k][0], l[k][1], l[k][2], l[k][3]);
                        r += b;
                    }
                    return r + "]";
                };
                size_t targetN = 0;
                for (uint8_t x : target) targetN += x;
                static const char* gname[4] = {"kept", "missing", "extra", "rest"};
                uint64_t lastSteps = mat.steps3D();
                auto row = [&](const std::string& label) {
                    std::vector<uint8_t> group(nv);
                    for (size_t v = 0; v < nv; ++v) group[v] = uint8_t((target[v] ? 0 : 2) + (isOn(v) ? 0 : 1));
                    const auto g = mat.driveGroups(group, 4);
                    const bool fresh = mat.steps3D() != lastSteps;
                    lastSteps = mat.steps3D();
                    std::string j = "PROBE {\"word\":\"" + word + "\",\"frac\":" + std::to_string(part) + ",\"tick\":\"" + label +
                                    "\",\"step\":" + (fresh ? "1" : "0") + ",\"fields\":[";
                    for (uint32_t k = 0; k < kFields; ++k) {
                        j += k ? ",{" : "{";
                        for (uint32_t q = 0; q < 4; ++q) {
                            const auto& d = g[size_t(k) * 4 + q];
                            const double n = std::max(1.0, d.voxels);
                            char b[160];
                            std::snprintf(b, sizeof b, "%s\"%s\":[%.0f,%.5f,%.5f,%.5f]", q ? "," : "", gname[q], d.voxels,
                                          d.fixed / n, d.learned / n, d.total / n);
                            j += b;
                        }
                        j += "}";
                    }
                    std::printf("%s]}\n", j.c_str());
                };
                // the partial cue (as repeat's partial branch; a full cue at FRACTION >= 1)
                if (part < 0.999 && part > 0.0) {
                    const auto cue = lab::thin(full, float(part), cfg.itemSeed(), word[0]);
                    for (uint64_t t = 0; t < hold; ++t) s.tick(&cue, &full, false);
                } else {
                    s.presentShape(word, hold, false);
                }
                const std::string heardCue = counts(mat.heardCounts());
                row("cue");
                s.present(" ", 1, 1.0f, false, UINT64_MAX);
                row("space");
                for (uint64_t t = 0; t < T; ++t) {
                    s.silence(1, false);
                    row(std::to_string(t));
                }
                std::printf("PROBE_LINKS {\"word\":\"%s\",\"frac\":%.2f,\"target_voxels\":%zu,\"kinds\":[\"near\",\"long\",\"4d\",\"cue\"],"
                            "\"all\":%s,\"inside_target\":%s,\"heard_full\":%s,\"heard_cue\":%s,\"heard_mean\":[%.1f,%.1f,%.1f,%.1f]}\n",
                            word.c_str(), part, targetN, linkRow(la).c_str(), withTarget ? linkRow(lt).c_str() : "[]",
                            heardFull.c_str(), heardCue.c_str(), mat.heardMeans()[0], mat.heardMeans()[1],
                            mat.heardMeans()[2], mat.heardMeans()[3]);
                tick += used + hold + 1 + T;
            }
        } else if (op == "read" && cfg.word_shape > 0.5f) {
            // read:WORD:N:REST - reading aloud (word_shape): it sees the word's letters one by one, then hears the
            // word as its own shape (and its space) while the mouth shows that shape. Nothing says the letters
            // make the word; any letter->word link must be learnt from the letters coming just before the shape.
            // read_mouth 1: the mouth shows the shape already while the letters are seen (it reads aloud).
            const std::string w = f.size() > 1 ? f[1] : "";
            const uint64_t n = num(f, 2, 1), rest = num(f, 3, 30);
            const uint64_t hold = cfg.word_hold > 0.5f ? uint64_t(cfg.word_hold + 0.5f) : uint64_t(w.size());
            for (uint64_t k = 0; k < n && !w.empty(); ++k) {
                s.mouthShape(learn && cfg.read_mouth > 0.5f ? &s.wordShape(w) : nullptr);
                for (char ch : w) s.present(std::string(1, ch), 1, 1.0f, learn, UINT64_MAX);
                // read_gap 1: the written word ends with its space, so every level takes its one look at the whole
                // letter word (clock_reset 2) before the shape comes. Without it the slower levels only look on their
                // own rhythm: a 3D step on the 3rd letter (seeing letters 1-2), the next on the 6th, by when a short
                // word's shape is already there - so they only ever see its first two letters.
                if (cfg.read_gap > 0.5f) s.present(" ", 1, 1.0f, learn, UINT64_MAX), ++tick;
                s.mouthShape(learn ? &s.wordShape(w) : nullptr);
                s.presentShape(w, hold, learn);
                s.present(" ", 1, 1.0f, learn, UINT64_MAX);
                s.mouthShape(nullptr);
                s.silence(rest, learn);
                tick += w.size() + hold + 1 + rest;
            }
        } else if (op == "scan" || op == "mind") {
            // The MRI layer (read only, nothing learns). A voxel counts as active when its strongest channel reaches
            // level3.active_level; regions are 4x4x4-voxel blocks (64 per field), so a scan is 4 x 64 "voxels" of
            // an fMRI image per tick.
            auto& mat = const_cast<NeuralCellularMatrix&>(s.matrix());
            const uint32_t N = cfg.field_dim, Vf = N * N * N, B = std::max<uint32_t>(1, N / 4), A = N / B;
            const float lvl = cfg.level3.active_level;
            auto activeSet = [&]() {
                const auto& st = s.matrix().voxelState();
                std::vector<uint8_t> on(st.size() / C3, 0);
                for (size_t v = 0; v < on.size(); ++v) {
                    float m = 0.0f;
                    for (uint32_t c = 0; c < C3; ++c) m = std::max(m, st[v * C3 + c]);
                    on[v] = m >= lvl ? 1 : 0;
                }
                return on;
            };
            auto regions = [&](const std::vector<uint8_t>& on) {
                std::vector<int> r(kFields * A * A * A, 0);
                for (size_t v = 0; v < on.size(); ++v) {
                    if (!on[v]) continue;
                    const uint32_t fi = uint32_t(v / Vf), x = uint32_t(v % N), y = uint32_t((v / N) % N), z = uint32_t((v / (N * N)) % N);
                    ++r[((size_t(fi) * A + z / B) * A + y / B) * A + x / B];
                }
                return r;
            };
            const uint64_t hold = cfg.word_hold > 0.5f ? uint64_t(cfg.word_hold + 0.5f) : 8;
            if (op == "scan") {
                // scan:WORD:TICKS - hear WORD (its shape, or its letters), then silence; one SCAN line per tick
                const std::string w = f.size() > 1 ? f[1] : "";
                const uint64_t T = num(f, 2, 60);
                for (uint64_t t = 0; t < T; ++t) {
                    const bool shape = cfg.word_shape > 0.5f;
                    const bool in = shape ? t <= hold : t <= w.size();
                    if (shape && t < hold) s.presentShape(w, 1, false);
                    else if (shape && t == hold) s.present(" ", 1, 1.0f, false, UINT64_MAX);
                    else if (!shape && t <= w.size()) s.present(t < w.size() ? std::string(1, w[t]) : std::string(" "), 1, 1.0f, false, UINT64_MAX);
                    else s.silence(1, false);
                    const auto r = regions(activeSet());
                    std::string row;
                    for (size_t k = 0; k < r.size(); ++k) row += (k ? "," : "") + std::to_string(r[k]);
                    std::printf("SCAN {\"word\":\"%s\",\"t\":%llu,\"input\":%d,\"r\":[%s]}\n", w.c_str(), (unsigned long long)t, in ? 1 : 0, row.c_str());
                }
                s.silence(100, false);
                tick += T + 100;
            } else {
                // mind:w1,w2,... - consciousness-marker battery (read only). Markers from the science of consciousness,
                // computed the way they are on brains; they show brain-like dynamics, they cannot prove sentience.
                std::vector<std::string> ws = split(f.size() > 1 ? f[1] : "", ',');
                std::string j = "{";
                // 1. Perturbational complexity (PCI, Casali et al. 2013, "zap and zip"): perturb the brain directly
                // (a brief random kick to 5% of voxels, like TMS), binarise the response (voxels active that were not
                // active throughout the baseline), and measure its Lempel-Ziv complexity normalised by source entropy.
                auto lz76 = [](const std::vector<uint8_t>& sq) { // Kaspar & Schuster LZ76 complexity
                    const size_t n = sq.size();
                    if (n < 2) return double(n);
                    size_t c = 1, l = 1, i = 0, k = 1, kmax = 1;
                    while (true) {
                        if (sq[i + k - 1] == sq[l + k - 1]) {
                            ++k;
                            if (l + k > n) { ++c; break; }
                        } else {
                            kmax = std::max(kmax, k);
                            ++i;
                            if (i == l) {
                                ++c;
                                l += kmax;
                                if (l + 1 > n) break;
                                i = 0; k = 1; kmax = 1;
                            } else k = 1;
                        }
                    }
                    return double(c);
                };
                auto pci = [&](const std::vector<std::vector<uint8_t>>& resp, double& pOut, size_t& srcOut) {
                    std::vector<size_t> src; // sources that ever respond
                    for (size_t v = 0; !resp.empty() && v < resp[0].size(); ++v) {
                        bool any = false;
                        for (const auto& r : resp) any = any || r[v];
                        if (any) src.push_back(v);
                    }
                    srcOut = src.size();
                    std::vector<uint8_t> sq;
                    for (const auto& r : resp)
                        for (size_t v : src) sq.push_back(r[v]); // time-major: the columns of the sources x time matrix
                    double ones = 0;
                    for (uint8_t b : sq) ones += b;
                    const double L = double(sq.size()), p = L > 0 ? ones / L : 0.0;
                    pOut = p;
                    if (L < 2 || p <= 0.0 || p >= 1.0) return 0.0;
                    const double H = -p * std::log2(p) - (1 - p) * std::log2(1 - p);
                    return lz76(sq) * std::log2(L) / (L * H);
                };
                {
                    s.silence(60, false);
                    std::vector<uint8_t> tonic = activeSet(); // active throughout the baseline
                    for (int t = 0; t < 12; ++t) {
                        s.silence(1, false);
                        const auto on = activeSet();
                        for (size_t v = 0; v < tonic.size(); ++v) tonic[v] = tonic[v] && on[v];
                    }
                    double pciSum = 0.0, shufSum = 0.0, pSum = 0.0, sizeSum = 0.0, srcSum = 0.0, fieldsSum = 0.0, stepsSum = 0.0;
                    const int trials = 4;
                    for (int tr = 0; tr < trials; ++tr) {
                        mat.setNoise(1.0f, 0.05f);
                        s.silence(3, false); // the kick (at least one 3D step)
                        mat.setNoise(0.0f, 0.0f);
                        std::vector<std::vector<uint8_t>> resp;
                        std::vector<uint8_t> last;
                        for (int t = 0; t < 60; ++t) {
                            s.silence(1, false);
                            auto on = activeSet();
                            if (on == last) continue; // only new 3D states (one column per 3D step)
                            last = on;
                            for (size_t v = 0; v < on.size(); ++v) on[v] = on[v] && !tonic[v];
                            resp.push_back(on);
                        }
                        double p = 0.0;
                        size_t nsrc = 0;
                        const double x = pci(resp, p, nsrc);
                        // surrogate: each source's time course shuffled (the complexity of noise with the same density)
                        auto sh = resp;
                        for (size_t v = 0; !sh.empty() && v < sh[0].size(); ++v)
                            for (size_t t = sh.size() - 1; t > 0; --t) {
                                const size_t u = size_t(hashUniform(cfg.seed, 0x5C1, (uint64_t(tr) * 1000003 + v) * 4096 + t) * double(t + 1)) % (t + 1);
                                std::swap(sh[t][v], sh[u][v]);
                            }
                        double ps = 0.0;
                        size_t ns = 0;
                        shufSum += pci(sh, ps, ns);
                        pciSum += x, pSum += p, srcSum += double(nsrc), stepsSum += double(resp.size());
                        double size = 0;
                        std::array<int, kFields> fr{};
                        for (const auto& r : resp)
                            for (size_t v = 0; v < r.size(); ++v)
                                if (r[v]) ++size, fr[v / Vf] = 1;
                        sizeSum += size;
                        fieldsSum += fr[0] + fr[1] + fr[2] + fr[3];
                        s.silence(150, false);
                    }
                    char b[400];
                    std::snprintf(b, sizeof b, "\"pci\":%.4f,\"pci_shuffled\":%.4f,\"resp_density\":%.4f,\"resp_sources\":%.0f,\"resp_steps\":%.1f,\"resp_size\":%.0f,\"fields_reached\":%.2f",
                                  pciSum / trials, shufSum / trials, pSum / trials, srcSum / trials, stepsSum / trials, sizeSum / trials, fieldsSum / trials);
                    j += b;
                }
                // 2. Ignition (global workspace, Dehaene & Changeux): a learnt word shown at growing strength (a share of
                // its lines). A workspace answers all-or-none: little below a threshold, then a jump to a full, lasting,
                // brain-wide answer. Per strength: [share shown, peak share of active voxels in the far fields (Memory..
                // Output) in the 30 ticks after, ticks the answer lasts, best share of the word on the mouth].
                {
                    const float frs[] = {0.05f, 0.1f, 0.2f, 0.3f, 0.4f, 0.6f, 0.8f, 1.0f};
                    j += ",\"ignition\":[";
                    bool firstW = true;
                    for (const std::string& w : ws) {
                        if (w.empty() || cfg.word_shape < 0.5f) continue;
                        const std::vector<uint32_t> full = s.wordShape(w);
                        j += std::string(firstW ? "" : ",") + "{\"word\":\"" + w + "\",\"curve\":[";
                        firstW = false;
                        for (size_t q = 0; q < sizeof frs / sizeof frs[0]; ++q) {
                            const auto cue = lab::thin(full, frs[q], cfg.itemSeed(), w[0]);
                            for (uint64_t t = 0; t < hold; ++t) s.tick(&cue, &full, false);
                            s.present(" ", 1, 1.0f, false, UINT64_MAX);
                            double peak = 0.0, mouth = 0.0;
                            int lasting = 0;
                            for (int t = 0; t < 30; ++t) {
                                s.silence(1, false);
                                const auto on = activeSet();
                                double farAct = 0;
                                for (size_t v = Vf; v < on.size(); ++v) farAct += on[v];
                                farAct /= double(on.size() - Vf);
                                peak = std::max(peak, farAct);
                                lasting += farAct > 0.005 ? 1 : 0;
                                std::vector<uint32_t> m = s.matrix().readMotorSheets();
                                std::sort(m.begin(), m.end());
                                size_t hit = 0;
                                for (uint32_t x : full) hit += std::binary_search(m.begin(), m.end(), x) ? 1 : 0;
                                mouth = std::max(mouth, full.empty() ? 0.0 : double(hit) / double(full.size()));
                            }
                            char b[160];
                            std::snprintf(b, sizeof b, "%s[%.2f,%.5f,%d,%.4f]", q ? "," : "", double(frs[q]), peak, lasting, mouth);
                            j += b;
                            s.silence(150, false);
                        }
                        j += "]}";
                    }
                    j += "]";
                }
                // 3. Criticality (neuronal avalanches, Beggs & Plenz 2003): spontaneous activity from faint random
                // nudges; branching ratio = how many active voxels one active voxel leads to on the next 3D step
                // (regression slope of A(t+1) on A(t)). Awake cortex sits just below 1 (reverberating); far below 1 =
                // activity dies out at once, above 1 = it runs away.
                {
                    mat.setNoise(0.6f, 0.002f);
                    std::vector<double> a;
                    std::vector<uint8_t> last;
                    for (int t = 0; t < 400; ++t) {
                        s.silence(1, false);
                        const auto on = activeSet();
                        if (on == last) continue;
                        last = on;
                        double n = 0;
                        for (uint8_t b : on) n += b;
                        a.push_back(n);
                    }
                    mat.setNoise(0.0f, 0.0f);
                    double sx = 0, sy = 0, sxx = 0, sxy = 0, ratio = 0;
                    size_t m = 0, mr = 0;
                    for (size_t t = 10; t + 1 < a.size(); ++t) {
                        sx += a[t], sy += a[t + 1], sxx += a[t] * a[t], sxy += a[t] * a[t + 1], ++m;
                        if (a[t] > 0) ratio += a[t + 1] / a[t], ++mr;
                    }
                    const double den = double(m) * sxx - sx * sx;
                    const double slope = m > 1 && den != 0 ? (double(m) * sxy - sx * sy) / den : 0.0;
                    const double mean = m ? sx / double(m) : 0.0;
                    char b[200];
                    std::snprintf(b, sizeof b, ",\"branching\":%.4f,\"branching_naive\":%.4f,\"spont_mean_active\":%.1f", slope, mr ? ratio / double(mr) : 0.0, mean);
                    j += b;
                    s.silence(150, false);
                }
                std::printf("MIND %s}\n", j.c_str());
                tick += 4000;
            }
        } else if (op == "lexicon") {
            // lexicon:a,b,c - word_shape: words it could say (their shapes exist), without hearing them
            for (const std::string& w : split(f.size() > 1 ? f[1] : "", ',')) if (!w.empty()) s.wordShape(w);
        } else if (op == "repeat") {
            // repeat:WORD:MAX:WAIT - the console. Cosmos hears WORD (and its space, as in lessons), then has
            // WAIT silent ticks to start saying it back (letters may double, a leading space is skipped), up to
            // MAX letters, hearing itself. No learning. Prints a JSON line and a line to read.
            const std::string word = f.size() > 1 ? f[1] : "";
            const uint64_t maxN = num(f, 2, word.size() + 3);
            const int wait = int(num(f, 3, 30));
            // repeat:WORD:MAX:WAIT:read - reading: it sees only the word's letters (and space), then the mouth is read
            const bool readIt = cfg.word_shape > 0.5f && f.size() > 4 && f[4] == "read";
            if (cfg.word_shape < 0.5f || readIt || cfg.word_repeat_letters > 0.5f) // word_shape: the shape alone
                for (char ch : word + " ") s.present(std::string(1, ch), 1, 1.0f, false, UINT64_MAX);
            std::string said, plan;
            if (cfg.word_shape > 0.5f) { // hear the word as its shape, then read which word the mouth shows
                const uint64_t hold = cfg.word_hold > 0.5f ? uint64_t(cfg.word_hold + 0.5f) : uint64_t(word.size());
                const double part = (!readIt && f.size() > 4 && !f[4].empty()) ? std::atof(f[4].c_str()) : 1.0;
                if (!readIt && part < 0.999 && part > 0.0) { // pattern completion: hear only a share of the word's shape
                    const std::vector<uint32_t> full = s.wordShape(word);
                    const auto cue = lab::thin(full, float(part), cfg.itemSeed(), word[0]);
                    for (uint64_t t = 0; t < hold; ++t) s.tick(&cue, &full, false);
                    s.present(" ", 1, 1.0f, false, UINT64_MAX);
                } else if (!readIt) {
                    s.presentShape(word, hold, false);
                    s.present(" ", 1, 1.0f, false, UINT64_MAX);
                }
                std::vector<std::pair<double, std::string>> best;
                std::vector<float> bestDr, bestVa, bestW;
                double top = -1.0;
                for (int w = -1; w < wait; ++w) { // first look at once, then in silence
                    if (w >= 0) s.silence(1, false);
                    std::vector<uint32_t> on = s.matrix().readMotorSheets();
                    std::sort(on.begin(), on.end());
                    std::vector<std::pair<double, std::string>> ov;
                    for (const auto& [name, fp] : s.wordShapes()) {
                        size_t hit = 0;
                        for (uint32_t q : fp) hit += std::binary_search(on.begin(), on.end(), q) ? 1 : 0;
                        ov.push_back({fp.empty() ? 0.0 : double(hit) / double(fp.size()), name});
                    }
                    std::sort(ov.rbegin(), ov.rend());
                    if (!ov.empty() && ov[0].first > top) {
                        top = ov[0].first, best = ov;
                        if (std::getenv("NCM_MOUTH_DRIVE")) s.matrix().mouthDrive(bestDr, bestVa, &bestW); // at the best moment
                    }
                }
                char buf[96];
                for (size_t r = 0; r < best.size() && r < 4; ++r) {
                    std::snprintf(buf, sizeof buf, "%s%s %.2f", plan.empty() ? "" : ", ", best[r].second.c_str(), best[r].first);
                    plan += buf;
                }
                if (!best.empty() && best[0].first >= cfg.word_say_min &&
                    (cfg.word_say_margin <= 0.0f || best.size() < 2 || best[0].first >= double(cfg.word_say_margin) * best[1].first))
                    said = best[0].second; // loud enough (and, with a margin, clearly the one)
                if (std::getenv("NCM_MOUTH_DRIVE") && !best.empty()) { // where the mouth's activity comes from
                    const std::vector<float>& dr = bestDr;
                    const std::vector<float>& va = bestVa;
                    auto mean = [&](const std::vector<uint32_t>& fp, const std::vector<float>& x) {
                        double t = 0; for (uint32_t q : fp) t += x[q]; return fp.empty() ? 0.0 : t / double(fp.size()); };
                    double allD = 0, allV = 0;
                    for (size_t q = 0; q < dr.size(); ++q) allD += dr[q], allV += va[q];
                    const auto& own = s.wordShape(word);
                    const auto& win = s.wordShapes().at(best[0].second);
                    std::printf("MOUTH {\"heard\":\"%s\",\"winner\":\"%s\",\"drive_own\":%.4f,\"drive_win\":%.4f,\"drive_all\":%.4f,"
                                "\"value_own\":%.4f,\"value_win\":%.4f,\"value_all\":%.4f,\"w_own\":%.4f,\"w_win\":%.4f,\"w_all\":%.4f}\n", word.c_str(), best[0].second.c_str(),
                                mean(own, dr), mean(win, dr), allD / double(dr.size()), mean(own, va), mean(win, va), allV / double(va.size()),
                                mean(own, bestW), mean(win, bestW), [&] { double t = 0; for (float x : bestW) t += x; return bestW.empty() ? 0.0 : t / double(bestW.size()); }());
                }
                for (const auto& [ov, name] : best) // the heard word's own strength on the mouth
                    if (name == word) { std::snprintf(buf, sizeof buf, " | own %.3f", ov); plan += buf; }
                {   // and its strength at its own best moment (any tick), against the mouth's usual background
                    std::snprintf(buf, sizeof buf, " | top %.3f", top);
                    plan += buf;
                }
            } else if (cfg.speak_plan > 0.0f) { // read the plan once (the quiet tick where it shows most), then say it in order
                const std::string letters = "abcdefghijklmnopqrstuvwxyz";
                std::vector<double> best(letters.size(), 0.0);
                double bestSum = -1.0;
                for (int w = 0; w < wait; ++w) {
                    std::vector<uint32_t> on = s.matrix().readMotorSheets();
                    std::sort(on.begin(), on.end());
                    std::vector<double> ov(letters.size(), 0.0);
                    double sum = 0.0;
                    for (size_t i = 0; i < letters.size(); ++i) {
                        const auto& fp = s.codebook().fingerprint(char32_t(uint8_t(letters[i])));
                        size_t hit = 0;
                        for (uint32_t q : fp) hit += std::binary_search(on.begin(), on.end(), q) ? 1 : 0;
                        ov[i] = fp.empty() ? 0.0 : double(hit) / double(fp.size());
                        sum += ov[i];
                    }
                    if (sum > bestSum) bestSum = sum, best = ov;
                    s.silence(1, false);
                }
                // competitive queuing: the strongest letter goes first and is then blocked; letters at least
                // a third as strong as the first are said
                std::vector<size_t> order(letters.size());
                for (size_t i = 0; i < order.size(); ++i) order[i] = i;
                std::sort(order.begin(), order.end(), [&](size_t x, size_t y) { return best[x] > best[y]; });
                char buf[32];
                for (size_t r = 0; r < order.size() && r < 8; ++r) {
                    std::snprintf(buf, sizeof buf, "%s%c%.2f", plan.empty() ? "" : " ", letters[order[r]], best[order[r]]);
                    plan += buf;
                }
                std::vector<size_t> pool; // the plan's letters
                for (size_t i : order) {
                    if (pool.size() >= maxN || best[i] <= 0.0 || best[i] < best[order[0]] / 3.0) break;
                    pool.push_back(i);
                }
                if (cfg.speak_plan_chain < 0.5f) {
                    for (size_t i : pool) said += letters[i];
                } else if (!pool.empty()) { // the order from the next-letter mouth, among the plan's letters
                    said += letters[pool[0]];
                    pool.erase(pool.begin());
                    const float selfFrac = std::clamp(1.0f - cfg.self_voice, 0.05f, 1.0f);
                    while (!pool.empty()) {
                        s.present(std::string(1, said.back()), 1, selfFrac, false, UINT64_MAX); // it hears itself
                        std::vector<double> wish(letters.size(), 0.0);
                        for (int w = 0; w < 3; ++w) {
                            s.silence(1, false);
                            std::vector<uint32_t> on = s.matrix().readMotorSheets();
                            std::sort(on.begin(), on.end());
                            for (size_t i : pool) {
                                const auto& fp = s.codebook().fingerprint(char32_t(uint8_t(letters[i])));
                                size_t hit = 0;
                                for (uint32_t q : fp) hit += std::binary_search(on.begin(), on.end(), q) ? 1 : 0;
                                wish[i] += fp.empty() ? 0.0 : double(hit) / double(fp.size());
                            }
                        }
                        double wmax = 0.0, pmax = 0.0;
                        for (size_t i : pool) wmax = std::max(wmax, wish[i]), pmax = std::max(pmax, best[i]);
                        size_t pick = 0;
                        double top = -1.0;
                        for (size_t k = 0; k < pool.size(); ++k) {
                            const size_t i = pool[k];
                            const double sc = (pmax > 0 ? best[i] / pmax : 0.0) + (wmax > 0 ? wish[i] / wmax : 0.0);
                            if (sc > top) top = sc, pick = k;
                        }
                        said += letters[pool[pick]];
                        pool.erase(pool.begin() + long(pick));
                    }
                }
            } else {
                said = speakOut(s, maxN, std::clamp(1.0f - cfg.self_voice, 0.05f, 1.0f), false, wait, true, true);
            }
            std::printf("%s {\"heard\": \"%s\", \"said\": \"%s\", \"plan\": \"%s\"}\n", readIt ? "READ" : "REPEAT",
                        word.c_str(), said.c_str(), plan.c_str());
            std::printf("CONSOLE you: %-14s cosmos: %-14s %s\n", word.c_str(), said.empty() ? "(silent)" : said.c_str(),
                        said == word ? "RIGHT" : "");
            tick += word.size() + 1 + 2 * maxN;
        } else if (op == "feel") {
            // feel:CUE:WAIT - self-model test. The inner sense is switched off; while Cosmos hears CUE, after each
            // letter read the inner face: which inner states does it show (overlap per state), against how
            // surprised it really was. felt = the overlap-weighted surprise level (0 sure .. 1 lost), -1 = none.
            // Then WAIT silent ticks (like the mouth's readout): after = the felt level at the tick with the
            // most inner cells on, after_on = that count.
            const std::string cueText = f.size() > 1 ? f[1] : "";
            const uint64_t wait = num(f, 2, 8);
            s.innerFeed(std::getenv("NCM_FEEL_FED") != nullptr); // debug: read with the inner sense on
            auto readFelt = [&](size_t& n) {
                std::vector<uint32_t> act = s.matrix().readInnerSheets();
                std::sort(act.begin(), act.end());
                n = act.size();
                double w = 0.0, ws = 0.0;
                for (int id = 0; id < 12; ++id) {
                    if (cfg.inner_states > 1.5f && cfg.inner_states < 2.5f && id != 1 && id != 10) continue; // two states only
                    const auto& fp = s.stateFingerprint(id);
                    size_t hit = 0;
                    for (uint32_t q : fp) hit += std::binary_search(act.begin(), act.end(), q) ? 1 : 0;
                    const double ov = fp.empty() ? 0.0 : double(hit) / double(fp.size());
                    w += ov, ws += ov * ((id / 3) + 0.5) / 4.0;
                }
                return w > 0.0 ? ws / w : -1.0;
            };
            std::string actual, felt, on;
            char buf[64];
            for (char ch : cueText) {
                s.present(std::string(1, ch), 1, 1.0f, false, UINT64_MAX);
                size_t n = 0;
                const double fl = readFelt(n);
                std::snprintf(buf, sizeof buf, "%s%.4f", actual.empty() ? "" : ", ", double(s.matrix().lastSurprise()));
                actual += buf;
                std::snprintf(buf, sizeof buf, "%s%.4f", felt.empty() ? "" : ", ", fl);
                felt += buf;
                std::snprintf(buf, sizeof buf, "%s%zu", on.empty() ? "" : ", ", n);
                on += buf;
            }
            double after = -1.0;
            size_t afterOn = 0;
            for (uint64_t k = 0; k < wait; ++k) {
                s.silence(1, false);
                size_t n = 0;
                const double fl = readFelt(n);
                if (n > afterOn) afterOn = n, after = fl;
            }
            s.innerFeed(true);
            std::printf("FEEL {\"cue\": \"%s\", \"actual\": [%s], \"felt\": [%s], \"on\": [%s], \"after\": %.4f, \"after_on\": %zu}\n",
                        cueText.c_str(), actual.c_str(), felt.c_str(), on.c_str(), after, afterOn);
            tick += cueText.size() + wait;
        } else if (op == "mouth") {
            // mouth:CUE:TICKS - speaking step 1 (listen to the mouth): hear CUE (nothing learnt), then for
            // TICKS silent ticks read the motor face (x = N-1 of the Output field) and, per tick, how much
            // of each letter's fingerprint (space, a-z) its exit lines show. One MOUTH json line per cue.
            const std::string cueText = f.size() > 1 ? f[1] : "";
            const uint64_t n = num(f, 2, 30);
            for (char ch : cueText) s.present(std::string(1, ch), 1, 1.0f, false, UINT64_MAX);
            const std::string letters = " abcdefghijklmnopqrstuvwxyz";
            std::string top, top2;
            std::vector<double> topOverlap, topOverlap2;
            std::vector<size_t> active, active2;
            auto bestLetter = [&](std::vector<uint32_t> on, char& pick) {
                std::sort(on.begin(), on.end());
                double best = 0.0;
                pick = '-';
                for (char ch : letters) {
                    const auto& fp = s.codebook().fingerprint(char32_t(uint8_t(ch)));
                    size_t hit = 0;
                    for (uint32_t q : fp) hit += std::binary_search(on.begin(), on.end(), q) ? 1 : 0;
                    const double ov = fp.empty() ? 0.0 : double(hit) / double(fp.size());
                    if (ov > best) best = ov, pick = ch == ' ' ? '_' : ch;
                }
                return best;
            };
            for (uint64_t k = 0; k < n; ++k) {
                s.silence(1, false);
                std::vector<uint32_t> on = s.matrix().readMotorExit();
                std::sort(on.begin(), on.end());
                active.push_back(on.size());
                double best = 0.0;
                char pick = '-';
                for (char ch : letters) {
                    const auto& fp = s.codebook().fingerprint(char32_t(uint8_t(ch)));
                    size_t hit = 0;
                    for (uint32_t q : fp) hit += std::binary_search(on.begin(), on.end(), q) ? 1 : 0;
                    const double ov = fp.empty() ? 0.0 : double(hit) / double(fp.size());
                    if (ov > best) best = ov, pick = ch == ' ' ? '_' : ch;
                }
                top += pick;
                topOverlap.push_back(best);
                const std::vector<uint32_t> on2 = s.matrix().readMotorSheets();
                active2.push_back(on2.size());
                char pick2 = '-';
                topOverlap2.push_back(bestLetter(on2, pick2));
                top2 += pick2;
            }
            std::printf("MOUTH {\"cue\": \"%s\", \"lines\": %zu, \"top\": \"%s\", \"overlap\": [", cueText.c_str(),
                        s.codebook().linesPerCharacter(), top.c_str());
            for (size_t k = 0; k < topOverlap.size(); ++k) std::printf("%s%.3f", k ? ", " : "", topOverlap[k]);
            std::printf("], \"active\": [");
            for (size_t k = 0; k < active.size(); ++k) std::printf("%s%zu", k ? ", " : "", active[k]);
            std::printf("], \"top2\": \"%s\", \"overlap2\": [", top2.c_str());
            for (size_t k = 0; k < topOverlap2.size(); ++k) std::printf("%s%.3f", k ? ", " : "", topOverlap2[k]);
            std::printf("], \"active2\": [");
            for (size_t k = 0; k < active2.size(); ++k) std::printf("%s%zu", k ? ", " : "", active2[k]);
            std::printf("]}\n");
            tick += cueText.size() + n;
        } else if (op == "cue") {
            const std::string text = f.size() > 1 ? f[1] : "";
            const uint64_t rest = num(f, 2, 30);
            for (char ch : text) s.present(std::string(1, ch), 1, 1.0f, false, UINT64_MAX);
            s.silence(rest, false);
            tick += text.size() + rest;
        } else if (op == "levels") {
            // levels:a/b,c/d,...:AFTER:LESSON - the information-path audit. Each word is heard alone from a
            // quiet brain (activity cleared, nothing learnt), and every level's state is recorded: 1D at the
            // last letter, 2D at the last letter, summed over the word and over AFTER ticks after it, 3D the
            // same plus tick by tick. For each pair, how alike the two words are at each level (cosine).
            // LESSON=1 hears in lesson mode (as words are taught), 0 in recall mode (as cues are heard).
            const uint64_t afterT = num(f, 2, 8);
            const bool lesson = num(f, 3, 1) != 0;
            const auto& m = s.matrix();
            using Vec = std::vector<float>;
            struct Rec { Vec l1, s2last, s2word, s2after, s3word, s3after; std::vector<Vec> s3ticks; uint64_t changes = 0; };
            auto addTo = [](Vec& a, const AVec<float>& x) { if (a.empty()) a.assign(x.size(), 0.0f); for (size_t i = 0; i < x.size(); ++i) a[i] += x[i]; };
            auto copyOf = [](const AVec<float>& x) { return Vec(x.begin(), x.end()); };
            auto hear = [&](const std::string& w) {
                Rec r;
                s.clearActivity();
                s.silence(30, false);
                Vec prev = copyOf(m.voxelState());
                const bool shape = cfg.word_shape > 0.5f; // word_shape: the word heard as its own shape, then its space
                const size_t hold = shape ? (cfg.word_hold > 0.5f ? size_t(cfg.word_hold + 0.5f) : w.size()) : w.size();
                const std::string text = shape ? std::string(hold, '#') + " " : w + " ";
                for (size_t k = 0; k < text.size(); ++k) {
                    if (shape && text[k] == '#') s.presentShape(w, 1, lesson);
                    else s.present(std::string(1, text[k]), 1, 1.0f, lesson, UINT64_MAX);
                    addTo(r.s2word, m.sheetState());
                    addTo(r.s3word, m.voxelState());
                    r.s3ticks.push_back(copyOf(m.voxelState()));
                    if (r.s3ticks.back() != prev) ++r.changes, prev = r.s3ticks.back();
                    if (k + 1 == hold) r.l1 = copyOf(m.lineState()), r.s2last = copyOf(m.sheetState());
                }
                for (uint64_t t = 0; t < afterT; ++t) {
                    s.silence(1, false);
                    addTo(r.s2after, m.sheetState());
                    addTo(r.s3after, m.voxelState());
                    r.s3ticks.push_back(copyOf(m.voxelState()));
                    if (r.s3ticks.back() != prev) ++r.changes, prev = r.s3ticks.back();
                }
                return r;
            };
            auto cosv = [](const Vec& a, const Vec& b) {
                double ab = 0, aa = 0, bb = 0;
                for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) ab += double(a[i]) * b[i], aa += double(a[i]) * a[i], bb += double(b[i]) * b[i];
                return aa > 0 && bb > 0 ? ab / std::sqrt(aa * bb) : (aa == 0 && bb == 0 ? 1.0 : 0.0);
            };
            for (const std::string& pr : split(f.size() > 1 ? f[1] : "", ',')) {
                const std::vector<std::string> ab = split(pr, '/');
                if (ab.size() != 2) continue;
                const Rec a = hear(ab[0]);
                const Rec b = hear(ab[1]);
                std::string ticks;
                for (size_t k = 0; k < std::min(a.s3ticks.size(), b.s3ticks.size()); ++k)
                    ticks += (k ? "," : "") + std::to_string(cosv(a.s3ticks[k], b.s3ticks[k])).substr(0, 5);
                std::string fields;
                {   // per field (Input, Memory, Reasoning, Output): how alike after the word, and how active (A, B)
                    const size_t per = a.s3after.size() / kFields;
                    for (uint32_t k = 0; k < kFields; ++k) {
                        Vec fa(a.s3after.begin() + k * per, a.s3after.begin() + (k + 1) * per), fb(b.s3after.begin() + k * per, b.s3after.begin() + (k + 1) * per);
                        double na = 0, nb = 0;
                        for (float x : fa) na += double(x) * x;
                        for (float x : fb) nb += double(x) * x;
                        char buf[96];
                        std::snprintf(buf, sizeof buf, "%s[%.3f,%.2f,%.2f]", k ? "," : "", cosv(fa, fb), std::sqrt(na), std::sqrt(nb));
                        fields += buf;
                    }
                }
                {   // the mouth-side face of the Output field (the only way into the mouth): how alike, how many voxels on
                    const uint32_t N = uint32_t(cfg.field_dim);
                    Vec fa, fb;
                    size_t ona = 0, onb = 0;
                    for (uint32_t z = 0; z < N; ++z)
                        for (uint32_t y = 0; y < N; ++y) {
                            const size_t v = m.voxelIndex(uint32_t(Field::Output), N - 1, y, z);
                            float sa = 0, sb = 0;
                            for (uint32_t c = 0; c < C3; ++c) fa.push_back(a.s3after[v * C3 + c]), fb.push_back(b.s3after[v * C3 + c]), sa += a.s3after[v * C3 + c], sb += b.s3after[v * C3 + c];
                            ona += sa > 0, onb += sb > 0;
                        }
                    char buf[96];
                    std::snprintf(buf, sizeof buf, "\"face\":[%.3f,%zu,%zu],", cosv(fa, fb), ona, onb);
                    std::printf("LEVELS {%s", buf);
                }
                std::printf("\"fields_after\":[%s],", fields.c_str());
                std::printf("\"pair\":\"%s\",\"lesson\":%d,\"l1_last\":%.3f,\"s2_last\":%.3f,\"s2_word\":%.3f,\"s2_after\":%.3f,"
                            "\"s3_word\":%.3f,\"s3_after\":%.3f,\"s3_changes\":[%llu,%llu],\"s3_ticks\":[%s]}\n",
                            pr.c_str(), lesson ? 1 : 0, cosv(a.l1, b.l1), cosv(a.s2last, b.s2last), cosv(a.s2word, b.s2word), cosv(a.s2after, b.s2after),
                            cosv(a.s3word, b.s3word), cosv(a.s3after, b.s3after), (unsigned long long)a.changes, (unsigned long long)b.changes, ticks.c_str());
                std::fflush(stdout);
            }
        } else if (op == "drive") {
            // drive:WORD:AFTER:LESSON - hear WORD from a quiet brain, wait AFTER ticks, then print where every
            // field's input comes from (DRIVE json): 4D sideways / forward / back, fixed and learned; 3D learned.
            const std::string w = f.size() > 1 ? f[1] : "the";
            const uint64_t afterT = num(f, 2, 2);
            const bool lesson = num(f, 3, 1) != 0;
            s.clearActivity();
            s.silence(30, false);
            for (char ch : w + " ") s.present(std::string(1, ch), 1, 1.0f, lesson, UINT64_MAX);
            s.silence(afterT, false);
            auto& m = const_cast<NeuralCellularMatrix&>(s.matrix());
            std::printf("DRIVE {\"word\":\"%s\",\"lesson\":%d,\"after\":%llu,\"report\":%s}\n", w.c_str(), lesson ? 1 : 0,
                        (unsigned long long)afterT, m.driveReport().c_str());
            std::fflush(stdout);
        } else if (op == "hold") {
            const char ch = f.size() > 1 && !f[1].empty() ? f[1][0] : 'a';
            const uint64_t t = num(f, 2, 20);
            s.present(std::string(1, ch), t, 1.0f, learn, UINT64_MAX);
            tick += t;
        } else if (op == "report") { // report:TAG - the state of the learned links, one BRAINREPORT json line
            auto& m = const_cast<NeuralCellularMatrix&>(s.matrix());
            const auto health = m.weightHealth();
            const auto act = s.takeActivity();
            const auto& ls = m.learningStats();
            const auto gains = m.sliceGains();
            std::string j = "{\"tag\":\"" + (f.size() > 1 ? f[1] : std::string()) + "\",\"tick\":" + std::to_string(tick) +
                            ",\"plastic\":" + std::to_string(m.totalPlasticStrength()) + ",\"fields\":[";
            for (uint32_t k = 0; k < kFields; ++k) {
                // Activity averaged since the last report: [hearing, silence] (0 where there was none).
                auto avg = [&](const double (&x)[2][kFields], const uint64_t (&n)[2], int b) {
                    return n[b] ? x[b][k] / double(n[b]) : 0.0;
                };
                char buf[700];
                std::snprintf(buf, sizeof buf,
                              "%s{\"fill\":%.5f,\"full\":%.5f,\"used\":%.5f,\"hubs\":%.5f,"
                              "\"active3d\":[%.5f,%.5f],\"mean3d\":[%.6f,%.6f],\"active2d\":[%.5f,%.5f],\"active1d\":[%.5f,%.5f],"
                              "\"gain\":[%.4f,%.4f,%.4f]}",
                              k ? "," : "", health[k].meanFill, health[k].shareFull, health[k].shareUsed, health[k].topSourceShare,
                              avg(act.voxel, act.steps, 0), avg(act.voxel, act.steps, 1), avg(act.voxelMean, act.steps, 0),
                              avg(act.voxelMean, act.steps, 1), avg(act.sheet, act.allSteps, 0), avg(act.sheet, act.allSteps, 1),
                              avg(act.line, act.allSteps, 0), avg(act.line, act.allSteps, 1), gains[k][0], gains[k][1], gains[k][2]);
                j += buf;
            }
            { // voxel thresholds per field (homeostasis drift): mean, 90th percentile, max
                const auto& th = m.voxelThresholds();
                const size_t vf = th.size() / kFields;
                j += "],\"theta\":[";
                for (uint32_t k = 0; k < kFields; ++k) {
                    std::vector<float> t(th.begin() + long(k * vf), th.begin() + long((k + 1) * vf));
                    std::sort(t.begin(), t.end());
                    double mean = 0.0;
                    for (float x : t) mean += x;
                    char b[96];
                    std::snprintf(b, sizeof b, "%s[%.4f,%.4f,%.4f]", k ? "," : "", t.empty() ? 0.0 : mean / double(t.size()),
                                  t.empty() ? 0.0 : double(t[t.size() * 9 / 10]), t.empty() ? 0.0 : double(t.back()));
                    j += b;
                }
            }
            { // presynaptic_bound: each source channel's room (1 = unused outgoing budget, 1 - bound = full)
                const auto& pr = m.presynapticRoom();
                double mean = 0.0;
                size_t full = 0;
                float lo = 1.0f;
                for (float x : pr) mean += x, lo = std::min(lo, x);
                for (float x : pr) full += x <= lo + 1e-6f ? 1 : 0;
                char b[160];
                std::snprintf(b, sizeof b, "],\"pre_room\":[%.4f,%.4f,%.4f", pr.empty() ? 1.0 : mean / double(pr.size()), double(lo),
                              pr.empty() ? 0.0 : double(full) / double(pr.size()));
                j += b;
            }
            char tail[400];
            std::snprintf(tail, sizeof tail, "],\"steps\":[%llu,%llu],\"learn_calls\":%llu,\"learn_change\":%.4f,\"scaled\":%.4f,\"mt\":%llu,\"soma\":%llu}",
                          (unsigned long long)act.steps[0], (unsigned long long)act.steps[1], (unsigned long long)ls.calls, ls.change, ls.scaled, (unsigned long long)m.microtubuleCollapses(),
                          (unsigned long long)m.somaticReductions());
            j += tail;
            std::printf("BRAINREPORT %s\n", j.c_str());
        } else if (op == "still") { // still:1 = hear as in a lesson (shapes are recorded) but change nothing
            s.setLearning(learns && num(f, 1, 1) == 0);
        } else if (op == "stream") {
            const std::string text = f.size() > 1 ? f[1] : "";
            const uint64_t hold = std::max<uint64_t>(1, num(f, 2, 1)); // ticks per letter (surprise updates on 3D steps)
            std::string sur;
            for (char ch : text) {
                s.present(std::string(1, ch == '_' ? ' ' : ch), hold, 1.0f, learn, UINT64_MAX);
                char b[16];
                std::snprintf(b, sizeof b, "%s%.3f", sur.empty() ? "" : ",", double(s.matrix().lastSurprise()));
                sur += b;
            }
            std::printf("STREAM {\"text\":\"%s\",\"learn\":%d,\"surprise\":[%s]}\n", text.c_str(), learn ? 1 : 0, sur.c_str());
            tick += text.size() * hold;
        } else if (op == "lesion") {
            const float p = float(std::atof(f.size() > 1 ? f[1].c_str() : "0.1"));
            const_cast<NeuralCellularMatrix&>(s.matrix()).lesion(p);
        } else if (op == "inspect" && cfg.word_shape > 0.5f) {
            // inspect:WORD:KIND:TICKS - the whole path, tick by tick (read only). KIND: hear = the word's shape and its
            // space; read = its letters and a space; plan = the shape and space, then silence (the mouth's letter plan).
            // First a reference: the deep state at the first look after hearing the whole shape cleanly. Then one INSPECT
            // line per tick: input, mode, surprise, active share per level and field, learned share of each field's
            // input, closeness of each field to the reference, the mouth's overlap with the word's shape, with each of its
            // letters in order, and the mouth's top 3 letters.
            const std::string w = f.size() > 1 ? f[1] : "";
            const std::string kind = f.size() > 2 ? f[2] : "hear";
            const uint64_t T = num(f, 3, 40);
            const uint64_t hold = cfg.word_hold > 0.5f ? uint64_t(cfg.word_hold + 0.5f) : 8;
            const auto& mat = s.matrix();
            const size_t VF = mat.voxelState().size() / C3 / kFields;
            s.presentShape(w, hold, false);
            s.present(" ", 1, 1.0f, false, UINT64_MAX);
            const std::vector<double> ref(mat.voxelState().begin(), mat.voxelState().end());
            s.silence(150, false);
            const std::vector<uint32_t> shape = s.wordShape(w);
            const std::string alphabet = " abcdefghijklmnopqrstuvwxyz";
            auto overlap = [](const std::vector<uint32_t>& on, const std::vector<uint32_t>& fp) {
                size_t hit = 0;
                for (uint32_t q : fp) hit += std::binary_search(on.begin(), on.end(), q) ? 1 : 0;
                return fp.empty() ? 0.0 : double(hit) / double(fp.size());
            };
            std::vector<char> inputs;
            if (kind == "read") { for (char c : w) inputs.push_back(c); inputs.push_back(' '); }
            else { for (uint64_t t = 0; t < hold; ++t) inputs.push_back('#'); inputs.push_back(' '); }
            const uint64_t total = inputs.size() + T;
            for (uint64_t t = 0; t < total; ++t) {
                const char in = t < inputs.size() ? inputs[t] : 0;
                if (in == '#') s.presentShape(w, 1, false);
                else if (in) s.present(std::string(1, in), 1, 1.0f, false, UINT64_MAX);
                else s.silence(1, false);
                const MatrixStats st = mat.computeStats(false);
                const auto& vs = mat.voxelState();
                const auto& dl = mat.diagLearned();
                const auto& di = mat.diagTotalInput();
                std::vector<uint32_t> on = mat.readMotorSheets();
                std::sort(on.begin(), on.end());
                char b[160];
                std::string j = "{\"word\":\"" + w + "\",\"kind\":\"" + kind + "\",\"t\":" + std::to_string(t) + ",\"in\":\"" +
                                (in == 0 ? std::string("") : in == ' ' ? std::string("_") : std::string(1, in)) + "\"";
                std::snprintf(b, sizeof b, ",\"mode\":%.3f,\"sur\":%.3f", double(s.lastMode()), double(mat.lastSurprise()));
                j += b;
                auto arr = [&](const char* name, const std::array<double, kFields>& a) {
                    j += std::string(",\"") + name + "\":[";
                    for (uint32_t k = 0; k < kFields; ++k) { std::snprintf(b, sizeof b, "%s%.4f", k ? "," : "", a[k]); j += b; }
                    j += "]";
                };
                arr("line", st.line.active_fraction);
                arr("sheet", st.sheet.active_fraction);
                arr("vox", st.voxel.active_fraction);
                std::array<double, kFields> learned{}, closeness{};
                const std::vector<double> cur(vs.begin(), vs.end());
                for (uint32_t k = 0; k < kFields; ++k) {
                    double l = 0, a = 0;
                    for (size_t v = k * VF; v < (k + 1) * VF && v < dl.size(); ++v) l += std::max(0.0f, dl[v]), a += di[v];
                    learned[k] = a > 0 ? l / a : 0.0;
                    closeness[k] = lab::cosine(ref, cur, k * VF * C3, (k + 1) * VF * C3);
                }
                arr("learned_share", learned);
                arr("ref", closeness);
                std::snprintf(b, sizeof b, ",\"mouth_word\":%.4f,\"letters\":[", overlap(on, shape));
                j += b;
                for (size_t q = 0; q < w.size(); ++q) {
                    std::snprintf(b, sizeof b, "%s%.3f", q ? "," : "", overlap(on, s.codebook().fingerprint(char32_t(uint8_t(w[q])))));
                    j += b;
                }
                std::vector<std::pair<double, char>> tops;
                for (char c : alphabet) tops.push_back({overlap(on, s.codebook().fingerprint(char32_t(uint8_t(c)))), c});
                std::sort(tops.rbegin(), tops.rend());
                j += "],\"top\":[";
                for (int r = 0; r < 3; ++r) {
                    std::snprintf(b, sizeof b, "%s[\"%c\",%.3f]", r ? "," : "", tops[r].second == ' ' ? '_' : tops[r].second, tops[r].first);
                    j += b;
                }
                j += "]}";
                std::printf("INSPECT %s\n", j.c_str());
            }
            s.silence(150, false);
            tick += 300 + total;
        } else if (op == "spell" && cfg.word_shape > 0.5f) {
            // spell:WORD:N:REST - spelling aloud (own voice, dev/design-voice.md). Cosmos hears the word as its shape;
            // then a teacher spells it, and Cosmos hears each letter while its mouth is shown the NEXT letter (one beat
            // early), so it learns "this word, then this letter" and "this letter, then the next". The first letter is
            // shown on the mouth already during the word's shape and its space. The last letter is followed by a space
            // (the end of the spelling).
            const std::string w = f.size() > 1 ? f[1] : "";
            const uint64_t n = num(f, 2, 1), rest = num(f, 3, 40);
            const uint64_t hold = cfg.word_hold > 0.5f ? uint64_t(cfg.word_hold + 0.5f) : 8;
            for (uint64_t k = 0; k < n && !w.empty(); ++k) {
                // spell_plan f > 0 (competitive queuing): while the word is heard, the mouth is shown the word's whole
                // letter plan - every letter at once, each later one fainter (share 1 - f x place), so the word holds
                // the order; speak_ior then says the strongest, holds it back, and the next comes out.
                if (learn && cfg.spell_plan > 0.0f) s.mouthPlan(w, cfg.spell_plan);
                else s.mouthTeacher(learn ? w[0] : 0);
                s.presentShape(w, hold, learn);
                s.present(" ", 1, 1.0f, learn, UINT64_MAX);
                // spell_gap: a pause after the word, longer than its echo on the belts, so the word's cells are linked
                // to its FIRST letter only (shown while it is heard), not to the letters spelled while it still echoes.
                const uint64_t gap = uint64_t(std::max(0.0f, cfg.spell_gap) + 0.5f);
                if (gap) s.mouthTeacher(0), s.silence(gap, learn), tick += gap;
                // spell_hold: each spelled letter is held this many ticks, so the slower levels see every letter on its
                // own (1 tick per letter blurred several letters into one deep moment: "msmsms").
                const uint64_t lh = std::max<uint64_t>(1, uint64_t(cfg.spell_hold + 0.5f));
                for (size_t q = 0; q < w.size(); ++q) {
                    s.mouthTeacher(learn ? (q + 1 < w.size() ? w[q + 1] : ' ') : 0);
                    s.present(std::string(1, w[q]), lh, 1.0f, learn, UINT64_MAX);
                }
                s.mouthTeacher(0);
                s.silence(rest, learn);
                tick += hold + 1 + w.size() * lh + rest;
            }
        } else if (op == "spellout" && cfg.word_shape > 0.5f) {
            // spellout:WORD:MAX - the own-voice test (no learning, no word list): Cosmos hears WORD as its shape, then
            // speaks on its own - each beat the mouth's letter is read against the 26 letters (+ space = stop), it
            // hears itself say it, and goes on (speakOut). Prints what it spelled.
            const std::string w = f.size() > 1 ? f[1] : "";
            const uint64_t maxN = num(f, 2, w.size() + 3);
            const uint64_t hold = cfg.word_hold > 0.5f ? uint64_t(cfg.word_hold + 0.5f) : 8;
            s.presentShape(w, hold, false);
            s.present(" ", 1, 1.0f, false, UINT64_MAX);
            const std::string said = speakOut(s, maxN, std::clamp(1.0f - cfg.self_voice, 0.05f, 1.0f), false, 12, true, true,
                                              std::max<uint64_t>(1, uint64_t(cfg.spell_hold + 0.5f)),
                                              uint64_t(std::max(0.0f, cfg.spellout_gap) + 0.5f));
            std::printf("SPELL {\"heard\": \"%s\", \"said\": \"%s\"}\n", w.c_str(), said.c_str());
            tick += hold + 1 + 2 * maxN;
        } else if (op == "charge") {
            // charge:X - an emotionally charged stretch (Jung's feeling-toned complexes): learning while hearing is
            // X times stronger until charge:1.
            s.setArousal(float(std::atof(f.size() > 1 ? f[1].c_str() : "1")));
        } else if (op == "assoc" && cfg.word_shape > 0.5f) {
            // assoc:WORD:WAIT - Jung's word association experiment. Cosmos hears WORD, then in silence the mouth answers
            // with the first OTHER known word clear enough to say (word_say_min, word_say_margin). Prints the answer,
            // its latency (ticks; WAIT = no answer), its peak, whether the mouth only echoed the cue, and the brain's
            // mean surprise while answering (the "skin response"). No learning.
            const std::string word = f.size() > 1 ? f[1] : "";
            const int wait = int(num(f, 2, 40));
            const uint64_t hold = cfg.word_hold > 0.5f ? uint64_t(cfg.word_hold + 0.5f) : 8;
            s.presentShape(word, hold, false);
            s.present(" ", 1, 1.0f, false, UINT64_MAX);
            std::string answer;
            int latency = wait;
            double peak = 0.0, cuePeak = 0.0, sur = 0.0;
            std::string peakWord;
            for (int t = 0; t < wait; ++t) {
                s.silence(1, false);
                sur += s.matrix().lastSurprise();
                std::vector<uint32_t> on = s.matrix().readMotorSheets();
                std::sort(on.begin(), on.end());
                double best = 0.0, second = 0.0, cue = 0.0;
                std::string bestW;
                for (const auto& [name, fp] : s.wordShapes()) {
                    size_t hit = 0;
                    for (uint32_t q : fp) hit += std::binary_search(on.begin(), on.end(), q) ? 1 : 0;
                    const double ov = fp.empty() ? 0.0 : double(hit) / double(fp.size());
                    if (name == word) { cue = ov; continue; }
                    if (ov > best) second = best, best = ov, bestW = name;
                    else if (ov > second) second = ov;
                }
                cuePeak = std::max(cuePeak, cue);
                if (best > peak) peak = best, peakWord = bestW;
                if (answer.empty() && best >= cfg.word_say_min &&
                    (cfg.word_say_margin <= 0.0f || best >= double(cfg.word_say_margin) * second) && best >= cue)
                    answer = bestW, latency = t;
            }
            std::printf("ASSOC {\"cue\":\"%s\",\"answer\":\"%s\",\"latency\":%d,\"peak\":%.4f,\"peak_word\":\"%s\",\"echo\":%.4f,\"arousal\":%.4f}\n",
                        word.c_str(), answer.c_str(), latency, peak, peakWord.c_str(), cuePeak, sur / double(std::max(1, wait)));
            tick += hold + 1 + uint64_t(wait);
        } else if (op == "good" || op == "bad") {
            if (learn) s.feedback(op == "good" ? 1.0f : -1.0f);
        } else if (op == "rest") {
            const uint64_t t = num(f, 1, 100);
            s.silence(t, learn);
            tick += t;
        } else if (op == "learn") {
            learn = num(f, 1, 1) != 0;
        } else {
            std::fprintf(stderr, "unknown script step '%s'\n", step.c_str());
            return 2;
        }
        std::printf("  ticks %llu-%llu: %s\n", (unsigned long long)start, (unsigned long long)tick, step.c_str());
    }
    std::printf("  SCRIPT_DONE %llu\n", (unsigned long long)index);
    return 0;
    };
    if (int r = run(s)) return r;
    std::fputs(s.profileReport().c_str(), stdout);
    std::fputs(s.matrix().probeReport().c_str(), stdout);
    std::printf("  microtubule reductions: %llu in %zu microtubules\n",
                (unsigned long long)s.matrix().microtubuleCollapses(), s.matrix().microtubules());
    if (s.matrix().somaticOn())
        std::printf("  somatic network reductions: %llu\n", (unsigned long long)s.matrix().somaticReductions());
    std::printf("%s\n", s.matrix().blockReport().c_str()); // which learned blocks are stored, and the memory they take
    std::printf("%s\n", s.matrix().memoryReport().c_str()); // where the memory goes
    std::printf("PEAKMEM %.1f MB\n", peakMemoryMB());           // what the whole program held at most
    { // the three parts from theories of learning: what predictive coding took away, vigilance resets, excitability
        const auto& t = s.matrix().theoryProbe();
        std::printf("THEORY {\"predicted_share\":%.4f,\"compared\":%.0f,\"mean_mismatch\":%.3f,\"resets\":%.0f,\"excitability\":%.4f}\n",
                    t.sent > 0 ? t.predicted / t.sent : 0.0, t.mismatchN, t.mismatchN > 0 ? t.mismatchSum / t.mismatchN : 0.0,
                    t.resets, s.matrix().meanExcitability());
    }
    if (const char* h = std::getenv("NCM_HASH"); h && std::atoi(h) > 0) { // the brain's fingerprint
        StateFile st{StateFile::Fingerprint{}};
        s.state(st);
        std::printf("BRAINHASH %016llx\n", (unsigned long long)st.hash);
    }
    if (const char* out = std::getenv("NCM_STATE_OUT"); out && *out) {
        StateFile st(out, true);
        s.state(st);
        std::printf("  saved the brain to %s\n", out);
    }
    learner.reset(); // free the learner's brain before the twin is built (two big brains do not fit)
    // NCM_SCRIPT_TWIN=1: the same script on an untrained twin (same wiring, learning off), so every
    // cue result has a baseline (a cue can also bring back its word by its own echo).
    if (const char* tw = std::getenv("NCM_SCRIPT_TWIN"); tw && std::atoi(tw) > 0) {
        Session twin(cfg, false);
        std::printf("Untrained twin (same wiring, no learning), same script:\n");
        if (int r = run(twin)) return r;
    }
    return 0;
}

// Vocabulary passes: every word of a list is learned on its own (never linked to another word)
// and tested on its own, pass after pass on one brain (NCM_STATE_IN / NCM_STATE_OUT continue it).
// Teaching: each word NCM_VOCAB_REPEATS times (default 5), 40 silent ticks after each hearing and
// 60 more between words. Test (no learning): every word heard whole in listening mode gives its shape;
// then its first half is heard, and the 25 ticks from 3 ticks after the cue are compared with every
// word's shape, all shapes centred (the mean shape removed). The word is completed when its own
// shape is the most alike. An untrained twin (same wiring) gives the baseline on the first pass.
// NCM_WORDLIST: list letter (default A), NCM_VOCAB_MAX: first N words, NCM_PASS_START: pass label.
int runVocabPassTest(const Config& cfg) {
    const char* listName = std::getenv("NCM_WORDLIST");
    const int listIndex = listName && listName[0] >= 'B' && listName[0] <= 'Z' ? listName[0] - 'B' : -1;
    if (listIndex >= int(extraWordLists().size())) {
        std::fprintf(stderr, "error: no word list %c\n", listName[0]);
        return 2;
    }
    std::vector<std::string> words = listIndex < 0 ? pairWords() : extraWordLists()[size_t(listIndex)];
    if (const char* mx = std::getenv("NCM_VOCAB_MAX"); mx && std::atoi(mx) > 0 && size_t(std::atoi(mx)) < words.size())
        words.resize(size_t(std::atoi(mx)));
    const int repeats = std::getenv("NCM_VOCAB_REPEATS") ? std::max(1, std::atoi(std::getenv("NCM_VOCAB_REPEATS"))) : 5;
    const int pass = std::getenv("NCM_PASS_START") ? std::max(1, std::atoi(std::getenv("NCM_PASS_START"))) : 1;
    const size_t n = words.size();
    std::printf("Vocabulary passes: list %c, %zu words, each learned on its own (%d hearings per pass); this is pass %d\n",
                listIndex < 0 ? 'A' : char('B' + listIndex), n, repeats, pass);
    auto half = [](const std::string& w) { return (w.size() + 1) / 2; };
    auto test = [&](Session& s, const char* who) {
        s.setLearning(false);
        std::vector<std::vector<float>> shape(n);
        for (size_t k = 0; k < n; ++k) { // listening mode: shapes as heard, no learning
            const std::string ws = words[k] + " ";
            std::vector<double> acc = s.present(ws, ws.size(), 1.0f, true, 0);
            for (int t = 0; t < 3; ++t) {
                s.silence(1, false);
                s.accumulate(acc);
            }
            shape[k].assign(acc.begin(), acc.end());
            s.silence(40, false);
        }
        // The rest of each word heard alone after silence (+3). Recorded inside the whole word it still
        // carried the first half's echo (the untrained twin scored 88% on it).
        std::vector<std::vector<float>> rest(n);
        for (size_t k = 0; k < n; ++k) {
            const std::string ws = words[k].substr(half(words[k])) + " ";
            std::vector<double> acc = s.present(ws, ws.size(), 1.0f, true, 0);
            for (int t = 0; t < 3; ++t) {
                s.silence(1, false);
                s.accumulate(acc);
            }
            rest[k].assign(acc.begin(), acc.end());
            s.silence(40, false);
        }
        std::vector<double> mean2(rest[0].size(), 0.0), norm2(n, 0.0);
        for (const auto& sh : rest)
            for (size_t i = 0; i < sh.size(); ++i) mean2[i] += sh[i] / double(n);
        for (size_t k = 0; k < n; ++k) {
            double q = 0.0;
            for (size_t i = 0; i < mean2.size(); ++i) q += (rest[k][i] - mean2[i]) * (rest[k][i] - mean2[i]);
            norm2[k] = std::sqrt(q);
        }
        size_t right2 = 0;
        double margin2Sum = 0.0;
        std::string per2;
        std::vector<double> mean(shape[0].size(), 0.0);
        for (const auto& sh : shape)
            for (size_t i = 0; i < sh.size(); ++i) mean[i] += sh[i] / double(n);
        std::vector<double> norm(n, 0.0);
        for (size_t k = 0; k < n; ++k) {
            double q = 0.0;
            for (size_t i = 0; i < mean.size(); ++i) {
                const double d = shape[k][i] - mean[i];
                q += d * d;
            }
            norm[k] = std::sqrt(q);
        }
        // How distinct the word shapes are: mean cosine between two different words' shapes, raw and centred.
        {
            double rawSum = 0.0, cenSum = 0.0;
            size_t pairs = 0;
            std::vector<double> rawNorm(n, 0.0);
            for (size_t k = 0; k < n; ++k) {
                double q = 0.0;
                for (float v : shape[k]) q += double(v) * v;
                rawNorm[k] = std::sqrt(q);
            }
            for (size_t a = 0; a < n; a += 3)
                for (size_t b2 = a + 1; b2 < n; b2 += 7) {
                    double dr = 0.0, dc = 0.0;
                    for (size_t i = 0; i < mean.size(); ++i) {
                        dr += double(shape[a][i]) * shape[b2][i];
                        dc += (shape[a][i] - mean[i]) * (shape[b2][i] - mean[i]);
                    }
                    if (rawNorm[a] > 0 && rawNorm[b2] > 0) rawSum += dr / (rawNorm[a] * rawNorm[b2]);
                    if (norm[a] > 0 && norm[b2] > 0) cenSum += dc / (norm[a] * norm[b2]);
                    ++pairs;
                }
            double active = 0.0;
            for (size_t k = 0; k < n; ++k) {
                size_t on = 0;
                for (float v : shape[k]) on += v > 0.0f;
                active += double(on) / double(n);
            }
            std::printf("  %s: word shapes - mean likeness of two different words %.3f raw, %+.3f centred; active voxel channels per word %.0f\n", who,
                        pairs ? rawSum / double(pairs) : 0.0, pairs ? cenSum / double(pairs) : 0.0, active);
        }
        std::string per, margins;
        size_t right = 0;
        double marginSum = 0.0;
        std::string wrong;
        for (size_t k = 0; k < n; ++k) {
            const std::string head = words[k].substr(0, half(words[k]));
            for (char ch : head) s.present(std::string(1, ch), 1, 1.0f, false, UINT64_MAX);
            s.silence(3, false);
            std::vector<double> after;
            for (int t = 0; t < 25; ++t) {
                s.silence(1, false);
                s.accumulate(after);
            }
            s.silence(40, false);
            { // echo-free score: against the rest of every word
                double an2 = 0.0;
                std::vector<double> a2(after.size());
                for (size_t i = 0; i < after.size(); ++i) {
                    a2[i] = after[i] - mean2[i];
                    an2 += a2[i] * a2[i];
                }
                an2 = std::sqrt(an2);
                double own2 = 0.0, best2 = -2.0;
                for (size_t j2 = 0; j2 < n; ++j2) {
                    double dot = 0.0;
                    for (size_t i = 0; i < a2.size(); ++i) dot += a2[i] * (rest[j2][i] - mean2[i]);
                    const double cc = an2 > 0.0 && norm2[j2] > 0.0 ? dot / (an2 * norm2[j2]) : 0.0;
                    if (j2 == k) own2 = cc;
                    else if (cc > best2) best2 = cc;
                }
                right2 += own2 > best2;
                margin2Sum += own2 - best2;
                per2 += own2 > best2 ? '1' : '0';
            }
            double an = 0.0;
            for (size_t i = 0; i < after.size(); ++i) {
                after[i] -= mean[i];
                an += after[i] * after[i];
            }
            an = std::sqrt(an);
            double own = 0.0, best = -2.0;
            size_t bestJ = k;
            for (size_t j = 0; j < n; ++j) {
                double dot = 0.0;
                for (size_t i = 0; i < after.size(); ++i) dot += after[i] * (shape[j][i] - mean[i]);
                const double c = an > 0.0 && norm[j] > 0.0 ? dot / (an * norm[j]) : 0.0;
                if (j == k) own = c;
                else if (c > best) best = c, bestJ = j;
            }
            const bool ok = own > best;
            right += ok;
            marginSum += own - best;
            per += ok ? '1' : '0';
            char mb[16];
            std::snprintf(mb, sizeof mb, " %.3f", own - best);
            margins += mb;
            if (!ok && wrong.size() < 900) wrong += " " + head + ">" + words[bestJ];
        }
        std::printf("  %s: completed %zu of %zu words from their first half (%.0f%%, chance %.1f%%), mean margin %+.3f\n", who, right, n,
                    100.0 * double(right) / double(n), 100.0 / double(n), marginSum / double(n));
        std::printf("  %s, word by word in list order: %s\n", who, per.c_str());
        std::printf("  %s: completed the REST of the word (echo-free) %zu of %zu (%.0f%%), mean margin %+.3f\n", who, right2, n,
                    100.0 * double(right2) / double(n), margin2Sum / double(n));
        std::printf("  %s, rest of the word, word by word: %s\n", who, per2.c_str());
        std::printf("  %s, margin word by word (own minus best other):%s\n", who, margins.c_str());
        if (!wrong.empty()) std::printf("  %s, wrong (cue>taken as):%s\n", who, wrong.c_str());
    };
    {
        Session s(cfg, true);
        if (const char* in = std::getenv("NCM_STATE_IN"); in && *in) {
            StateFile st(in, false);
            s.state(st);
            std::printf("  continued the brain saved in %s\n", in);
        }
        s.setLearning(true);
        for (size_t k = 0; k < n; ++k) {
            const std::string ws = words[k] + " ";
            for (int r = 0; r < repeats; ++r) {
                for (char ch : ws) s.present(std::string(1, ch), 1, 1.0f, true, UINT64_MAX);
                s.silence(40, true);
            }
            s.silence(60, true);
        }
        // NCM_VOCAB_SLEEP=T: sleep T ticks after teaching (NCM_SLEEP_ETA, NCM_SLEEP_LEVEL).
        if (const char* sl = std::getenv("NCM_VOCAB_SLEEP"); sl && std::atoi(sl) > 0) {
            const float eta = std::getenv("NCM_SLEEP_ETA") ? float(std::atof(std::getenv("NCM_SLEEP_ETA"))) : 0.002f;
            const float level = std::getenv("NCM_SLEEP_LEVEL") ? float(std::atof(std::getenv("NCM_SLEEP_LEVEL"))) : 0.1f;
            s.sleep(uint64_t(std::atoi(sl)), eta, level, 0.01f);
            std::printf("  slept %d ticks (unlearning %.4f, nudges %.2f)\n", std::atoi(sl), eta, level);
        }
        char label[64];
        std::snprintf(label, sizeof label, "LEARNED after pass %d", pass);
        test(s, label);
        s.setLearning(true);
        if (const char* out = std::getenv("NCM_STATE_OUT"); out && *out) {
            StateFile st(out, true);
            s.state(st);
            std::printf("  saved the brain to %s\n", out);
        }
    }
    if (pass == 1) {
        Session twin(cfg, false);
        test(twin, "UNTRAINED TWIN");
    }
    return 0;
}

// Completion moment in the vocabulary test: ticks 5-10 after a word's first half ends.
constexpr uint64_t kVocabFrom = 4, kVocabTo = 10; // ticks 5-10 (measured: completion peaks at ticks 5-7)

// Vocabulary (stage 2): every word is taught on its own (heard 10 times with pauses, as in the
// pair test), never linked to another word. Then, against an untrained twin (first 60 words):
//  - Completion: hear the first half of a known word; the activity just after must be most like the
//    word's own missing second half (heard alone), among the second halves of all known words.
//    The cue contains nothing of the second half, so only memory can bring it.
//  - Recognition: the activity left after a known word against a never-heard word (list F).
//  - Identity: a whole known word heard now is most like its own shape, among all known words.
// NCM_VOCAB_LISTS: the lists learned one after another (default "A" = 300 words; "AB" = 600, ...).
int runVocabularyTest(const Config& cfg) {
    const char* listsEnv = std::getenv("NCM_VOCAB_LISTS");
    const std::string lists = listsEnv && *listsEnv ? listsEnv : "A";
    std::vector<std::string> words;
    for (char L : lists) {
        const std::vector<std::string>& w = L == 'A' ? pairWords() : extraWordLists().at(size_t(L - 'B'));
        words.insert(words.end(), w.begin(), w.end());
    }
    if (const char* mx = std::getenv("NCM_VOCAB_MAX")) words.resize(std::min<size_t>(words.size(), size_t(std::max(1, std::atoi(mx)))));
    const std::vector<std::string>& novelList = extraWordLists().back(); // list F: never taught here
    if (lists.find('F') != std::string::npos) {
        std::fprintf(stderr, "error: list F is kept for never-heard words\n");
        return 2;
    }
    std::printf("Vocabulary: %zu words (lists %s), each taught on its own; completion from the first half\n", words.size(),
                lists.c_str());
    auto half = [](const std::string& w) { return (w.size() + 1) / 2; };
    for (int learning = 1; learning >= 0; --learning) {
        const size_t n = learning ? words.size() : std::min<size_t>(60, words.size());
        Session s(cfg, learning == 1);
        for (size_t k = 0; k < n; ++k) {
            const std::string ws = words[k] + " ";
            for (int r = 0; r < 10; ++r) {
                for (char ch : ws) s.present(std::string(1, ch), 1, 1.0f, true, UINT64_MAX);
                s.silence(T(30), true);
            }
            s.silence(kGap, true);
        }
        // Yardsticks (listening, no learning): every word's second half alone, and every whole word.
        s.setLearning(false);
        Patterns tail, whole;
        for (size_t k = 0; k < n; ++k) {
            const std::string t = words[k].substr(half(words[k])) + " ";
            tail.push_back(s.present(t, 4 * t.size(), 1.0f, true, t.size()));
            s.silence(kGap, false);
        }
        for (size_t k = 0; k < n; ++k) {
            const std::string ws = words[k] + " ";
            whole.push_back(s.present(ws, ws.size(), 1.0f, true, 0));
            s.silence(kGap, false);
        }
        s.setLearning(learning == 1);
        // Completion, tick by tick and at the moment (ticks 5-10 after the first half ends).
        std::vector<double> tickRight(12, 0.0);
        size_t completed = 0;
        std::string missed;
        for (size_t k = 0; k < n; ++k) {
            const std::string head = words[k].substr(0, half(words[k]));
            for (char ch : head) s.present(std::string(1, ch), 1, 1.0f, false, UINT64_MAX);
            std::vector<double> moment;
            for (uint64_t t = 0; t < T(30); ++t) {
                s.silence(1, false);
                std::vector<double> snap;
                s.accumulate(snap);
                if (moment.size() != snap.size()) moment.assign(snap.size(), 0.0);
                if (t >= kVocabFrom && t < kVocabTo)
                    for (size_t i = 0; i < snap.size(); ++i) moment[i] += snap[i];
                if (t < tickRight.size()) {
                    const double own = lab::cosine(snap, tail[k]);
                    double other = -2.0;
                    for (size_t j = 0; j < n; ++j)
                        if (j != k) other = std::max(other, lab::cosine(snap, tail[j]));
                    tickRight[t] += own > other && own > 0.0 ? 1.0 : 0.0;
                }
            }
            s.silence(kGap, false);
            const double own = lab::cosine(moment, tail[k]);
            double other = -2.0;
            size_t taken = k;
            for (size_t j = 0; j < n; ++j)
                if (j != k) {
                    const double c = lab::cosine(moment, tail[j]);
                    if (c > other) {
                        other = c;
                        taken = j;
                    }
                }
            const bool ok = own > other && own > 0.0;
            completed += ok;
            if (learning && !ok && missed.size() < 600) missed += " " + head + ">" + words[taken];
        }
        // Identity: a whole word heard now, against every word's shape heard before.
        size_t identity = 0;
        for (size_t k = 0; k < n; ++k) {
            const std::string ws = words[k] + " ";
            const std::vector<double> now = s.present(ws, ws.size(), 1.0f, false, 0);
            s.silence(kGap, false);
            size_t best = 0;
            double bestSim = -2.0;
            for (size_t j = 0; j < n; ++j) {
                const double c = lab::cosine(now, whole[j]);
                if (c > bestSim) {
                    bestSim = c;
                    best = j;
                }
            }
            identity += best == k;
        }
        // Recognition: activity left 7-20 ticks after a known word against a never-heard word.
        auto amount = [&](const std::string& w) {
            const std::string ws = w + " ";
            for (char ch : ws) s.present(std::string(1, ch), 1, 1.0f, false, UINT64_MAX);
            double sum = 0.0;
            for (uint64_t t = 0; t < 20; ++t) {
                s.silence(1, false);
                if (t < 6) continue;
                std::vector<double> snap;
                s.accumulate(snap);
                for (double x : snap) sum += x;
            }
            s.silence(kGap, false);
            return sum;
        };
        std::vector<double> known, unknown;
        for (size_t k = 0; k < std::min<size_t>(40, n); ++k) known.push_back(amount(words[(k * 7) % n]));
        for (size_t k = 0; k < 40; ++k) unknown.push_back(amount(novelList[k]));
        size_t above = 0;
        for (double a : known)
            for (double b : unknown) above += a > b;
        std::printf("  %s (%zu words):\n", learning ? "LEARNED" : "UNTRAINED TWIN", n);
        std::printf("    completion from the first half: %zu of %zu (%.0f%%, chance %.1f%%)%s%s\n", completed, n,
                    100.0 * double(completed) / double(n), 100.0 / double(n), missed.empty() ? "" : "; wrong:", missed.c_str());
        std::printf("    completion tick by tick (share right):");
        for (size_t t = 0; t < tickRight.size(); ++t) std::printf(" %zu:%.0f", t + 1, 100.0 * tickRight[t] / double(n));
        std::printf("\n");
        std::printf("    identity: a known word heard again is most like its own shape %zu of %zu (%.0f%%)\n", identity, n,
                    100.0 * double(identity) / double(n));
        std::printf("    recognition: known word above never-heard word in %.0f%% of comparisons\n",
                    100.0 * double(above) / double(known.size() * unknown.size()));
    }
    return 0;
}

// Sentences (stage 3), against an untrained twin. 32 sentences "the <animal> <verb> the <animal>"
// (8 animals x 4 verbs; each animal does each verb once, to a different animal), taught in passes
// (every sentence twice per pass, NCM_SENTENCE_PASSES passes, default 5).
//  - Grammar: after "the <animal>", is the word that comes back one of the verbs?
//  - Sentence memory: after "the <animal> <verb> the", is it that sentence's own object?
//  - Word invariance: how alike one word is in different sentences, against different words.
// Recall is read at the moment of recall (ticks 7-13 after the prefix ends) against every word
// heard alone by the same matrix.
int runSentenceTest(const Config& cfg) {
    const std::vector<std::string> animals = {"cat", "dog", "bird", "fish", "horse", "mouse", "frog", "duck"};
    const std::vector<std::string> verbs = {"sees", "likes", "chases", "finds"};
    std::vector<std::array<std::string, 3>> sentences; // subject, verb, object
    for (size_t a = 0; a < animals.size(); ++a)
        for (size_t v = 0; v < verbs.size(); ++v)
            sentences.push_back({animals[a], verbs[v], animals[(a + 1 + v * 2 + v / 2) % animals.size()]});
    for (auto& t : sentences)
        if (t[2] == t[0]) t[2] = animals[(std::find(animals.begin(), animals.end(), t[0]) - animals.begin() + 3) % animals.size()];
    std::vector<std::string> vocab = animals;
    vocab.insert(vocab.end(), verbs.begin(), verbs.end());
    vocab.push_back("the");
    auto text = [](const std::array<std::string, 3>& t) { return "the " + t[0] + " " + t[1] + " the " + t[2] + " "; };
    const int passes = std::getenv("NCM_SENTENCE_PASSES") ? std::max(1, std::atoi(std::getenv("NCM_SENTENCE_PASSES"))) : 5;
    std::printf("Sentences: %zu sentences like \"%s\" (%zu words), %d passes\n", sentences.size(), text(sentences[0]).c_str(),
                vocab.size(), passes);
    auto indexOf = [&](const std::string& w) { return size_t(std::find(vocab.begin(), vocab.end(), w) - vocab.begin()); };
    for (int learning = 1; learning >= 0; --learning) {
        Session s(cfg, learning == 1);
        // Word invariance, measured before and after learning: every sentence heard once (listening),
        // each word's shape taken while that word is heard.
        auto invariance = [&]() {
            s.setLearning(false);
            std::vector<std::pair<size_t, std::vector<double>>> occ; // (word, shape)
            for (const auto& t : sentences) {
                const std::string str = text(t);
                size_t start = 0;
                for (size_t i = 0; i <= str.size(); ++i) {
                    if (i < str.size() && str[i] != ' ') continue;
                    const std::string w = str.substr(start, i - start);
                    std::vector<double> shape;
                    for (size_t j = start; j <= i && j < str.size(); ++j) {
                        s.present(std::string(1, str[j]), 1, 1.0f, true, UINT64_MAX);
                        s.accumulate(shape);
                    }
                    if (w != "the") occ.push_back({indexOf(w), shape});
                    start = i + 1;
                }
                s.silence(kGap, false);
            }
            s.setLearning(learning == 1);
            double same = 0.0, other = 0.0;
            size_t ns = 0, no = 0;
            for (size_t i = 0; i < occ.size(); ++i)
                for (size_t j = i + 1; j < occ.size(); ++j) {
                    const double c = lab::cosine(occ[i].second, occ[j].second);
                    if (occ[i].first == occ[j].first) {
                        same += c;
                        ++ns;
                    } else {
                        other += c;
                        ++no;
                    }
                }
            return std::array<double, 2>{same / double(std::max<size_t>(1, ns)), other / double(std::max<size_t>(1, no))};
        };
        const auto before = invariance();
        for (int pass = 0; pass < passes; ++pass)
            for (const auto& t : sentences) {
                const std::string str = text(t);
                for (int r = 0; r < 2; ++r) {
                    for (char ch : str) s.present(std::string(1, ch), 1, 1.0f, true, UINT64_MAX);
                    s.silence(T(30), true);
                }
                s.silence(kGap, true);
            }
        const auto after = invariance();
        // Yardstick: every word heard alone by this same matrix (listening, no learning).
        s.setLearning(false);
        Patterns alone;
        for (const auto& w : vocab) {
            const std::string ws = w + " ";
            alone.push_back(s.present(ws, 4 * ws.size(), 1.0f, true, ws.size()));
            s.silence(kGap, false);
        }
        s.setLearning(learning == 1);
        auto next = [&](const std::string& prefix, size_t lastWord) {
            for (char ch : prefix) s.present(std::string(1, ch), 1, 1.0f, false, UINT64_MAX);
            std::vector<double> moment;
            for (uint64_t t = 0; t < T(40); ++t) {
                s.silence(1, false);
                std::vector<double> snap;
                s.accumulate(snap);
                if (moment.size() != snap.size()) moment.assign(snap.size(), 0.0);
                if (t >= 6 && t < 13)
                    for (size_t i = 0; i < snap.size(); ++i) moment[i] += snap[i];
            }
            s.silence(kGap, false);
            size_t best = SIZE_MAX;
            double bestSim = 0.0;
            for (size_t j = 0; j < vocab.size(); ++j) {
                if (j == lastWord) continue;
                const double c = lab::cosine(moment, alone[j]);
                if (c > bestSim) {
                    bestSim = c;
                    best = j;
                }
            }
            return best;
        };
        size_t grammar = 0, memory = 0;
        for (const auto& a : animals) {
            const size_t got = next("the " + a + " ", indexOf(a));
            grammar += got != SIZE_MAX && std::find(verbs.begin(), verbs.end(), vocab[got]) != verbs.end();
        }
        std::string wrong;
        for (const auto& t : sentences) {
            const size_t got = next("the " + t[0] + " " + t[1] + " the ", indexOf("the"));
            memory += got == indexOf(t[2]);
            if (learning && got != indexOf(t[2]))
                wrong += " " + t[0] + "-" + t[1] + ">" + (got == SIZE_MAX ? std::string("(nothing)") : vocab[got]);
        }
        std::printf("  %s:\n", learning ? "LEARNED" : "UNTRAINED TWIN");
        std::printf("    grammar: a verb after \"the <animal>\" %zu of %zu (chance %.0f%%)\n", grammar, animals.size(),
                    100.0 * double(verbs.size()) / double(vocab.size() - 1));
        std::printf("    sentence memory: the right object after \"the <animal> <verb> the\" %zu of %zu (chance %.0f%%)%s%s\n", memory,
                    sentences.size(), 100.0 / double(vocab.size() - 1), wrong.empty() ? "" : "; wrong:", wrong.c_str());
        std::printf("    word invariance: same word in different sentences %.3f vs different words %.3f before learning; %.3f vs %.3f after\n",
                    before[0], before[1], after[0], after[1]);
    }
    return 0;
}

// Emergence: behaviour nobody programmed, against an untrained twin.
//  - Chaining: X -> Y and Y -> Z are taught as separate pairs (never X -> Z). After hearing X, does Z
//    follow Y a moment later (ticks 14-30 after the cue), ahead of every other word?
//  - Typos: a cue with one letter changed (lemon -> lemin); is the right partner still recalled at
//    the moment of recall?
//  - Familiarity: a learned word and a never-heard word; does the matrix answer them differently on
//    its own (activity left 7-20 ticks after the word)?
int runEmergenceTest(const Config& cfg) {
    const auto& W = pairWords();
    const size_t chains = 8, plain = 16;
    std::vector<std::array<std::string, 3>> chain(chains);
    for (size_t i = 0; i < chains; ++i) chain[i] = {W[3 * i], W[3 * i + 1], W[3 * i + 2]};
    std::vector<std::pair<std::string, std::string>> pairs; // all taught pairs (chain links + plain)
    for (const auto& c : chain) pairs.push_back({c[0], c[1]});
    for (const auto& c : chain) pairs.push_back({c[1], c[2]});
    for (size_t i = 0; i < plain; ++i) pairs.push_back({W[3 * chains + 2 * i], W[3 * chains + 2 * i + 1]});
    std::vector<std::string> novel;
    for (size_t i = 0; i < 12; ++i) novel.push_back(W[260 + i]); // never taught
    auto typo = [](std::string w) {
        const size_t at = w.size() / 2;
        w[at] = char('a' + (w[at] - 'a' + 1) % 26);
        return w;
    };
    std::vector<std::string> vocab; // every word that can be recalled
    for (const auto& pr : pairs) {
        if (std::find(vocab.begin(), vocab.end(), pr.first) == vocab.end()) vocab.push_back(pr.first);
        if (std::find(vocab.begin(), vocab.end(), pr.second) == vocab.end()) vocab.push_back(pr.second);
    }
    auto indexOf = [&](const std::string& w) { return size_t(std::find(vocab.begin(), vocab.end(), w) - vocab.begin()); };
    std::printf("Emergence: %zu chains (X->Y, Y->Z taught apart), %zu plain pairs, %zu never-heard words\n", chains, plain,
                novel.size());
    for (int learning = 1; learning >= 0; --learning) {
        Session s(cfg, learning == 1);
        for (const auto& pr : pairs) {
            const std::string pair = pr.first + " " + pr.second + " ";
            for (int r = 0; r < 10; ++r) {
                for (char ch : pair) s.present(std::string(1, ch), 1, 1.0f, true, UINT64_MAX);
                s.silence(T(30), true);
            }
            s.silence(kGap, true);
        }
        // Yardstick: every word heard alone by this same matrix (listening, no learning).
        s.setLearning(false);
        Patterns alone;
        for (const auto& w : vocab) {
            const std::string ws = w + " ";
            alone.push_back(s.present(ws, 4 * ws.size(), 1.0f, true, ws.size()));
            s.silence(kGap, false);
        }
        s.setLearning(learning == 1);
        // Hear a cue once; return the activity summed over ticks [from, to) after it ends.
        auto hear = [&](const std::string& cue, uint64_t from, uint64_t to, std::vector<double>* total) {
            s.present(cue + " ", cue.size() + 1, 1.0f, false, UINT64_MAX);
            std::vector<double> acc;
            for (uint64_t t = 0; t < T(40); ++t) {
                s.silence(1, false);
                std::vector<double> snap;
                s.accumulate(snap);
                if (acc.size() != snap.size()) acc.assign(snap.size(), 0.0);
                if (total && total->size() != snap.size()) total->assign(snap.size(), 0.0);
                for (size_t i = 0; i < snap.size(); ++i) {
                    if (t >= from && t < to) acc[i] += snap[i];
                    if (total && t >= 6 && t < 20) (*total)[i] += snap[i];
                }
            }
            s.silence(kGap, false);
            return acc;
        };
        auto best = [&](const std::vector<double>& a, const std::vector<size_t>& exclude) {
            double b = -2.0;
            size_t bi = 0;
            for (size_t j = 0; j < vocab.size(); ++j) {
                if (std::find(exclude.begin(), exclude.end(), j) != exclude.end()) continue;
                const double c = lab::cosine(a, alone[j]);
                if (c > b) {
                    b = c;
                    bi = j;
                }
            }
            return bi;
        };
        // Chaining: after X, the next link Y should lead at the recall moment, and Z later on, ahead
        // of every word other than X and Y.
        size_t yRight = 0, zRight = 0;
        for (const auto& c : chain) {
            const auto early = hear(c[0], 6, 13, nullptr);
            yRight += best(early, {indexOf(c[0])}) == indexOf(c[1]);
            const auto late = hear(c[0], 13, 30, nullptr);
            zRight += best(late, {indexOf(c[0]), indexOf(c[1])}) == indexOf(c[2]);
        }
        // Typos: one letter changed in each cue; the right partner at the recall moment.
        size_t intact = 0, typoRight = 0, cues = 0;
        for (size_t i = 0; i < pairs.size(); ++i) {
            if (i >= chains && i < 2 * chains) continue; // second chain links: cue is a recalled word too
            ++cues;
            intact += best(hear(pairs[i].first, 6, 13, nullptr), {indexOf(pairs[i].first)}) == indexOf(pairs[i].second);
            typoRight += best(hear(typo(pairs[i].first), 6, 13, nullptr), {indexOf(pairs[i].first)}) == indexOf(pairs[i].second);
        }
        // Familiarity: activity left 7-20 ticks after a learned word vs a never-heard word.
        std::vector<double> known, unknown;
        auto amount = [&](const std::string& w) {
            std::vector<double> total;
            hear(w, 0, 0, &total);
            double sum = 0.0;
            for (double x : total) sum += x;
            return sum;
        };
        for (size_t i = 0; i < novel.size(); ++i) known.push_back(amount(pairs[chains * 2 + i].first));
        for (const auto& w : novel) unknown.push_back(amount(w));
        size_t above = 0, comparisons = 0;
        for (double a : known)
            for (double b : unknown) {
                above += a > b;
                ++comparisons;
            }
        double mk = 0.0, mu = 0.0;
        for (double a : known) mk += a / double(known.size());
        for (double b : unknown) mu += b / double(unknown.size());
        const double chance = 1.0 / double(vocab.size() - 2);
        std::printf("  %s:\n", learning ? "LEARNED" : "UNTRAINED TWIN");
        std::printf("    chaining: Y after X %zu of %zu; Z after X (never taught together) %zu of %zu (chance %.0f%%)\n", yRight,
                    chains, zRight, chains, 100.0 * chance);
        std::printf("    typos: right partner %zu of %zu with the real cue, %zu of %zu with one letter changed\n", intact, cues,
                    typoRight, cues);
        std::printf("    familiarity: activity after a learned word %.1f vs a never-heard word %.1f; learned above never-heard in %.0f%% of comparisons\n",
                    mk, mu, 100.0 * double(above) / double(std::max<size_t>(1, comparisons)));
    }
    return 0;
}

// The moment of recall in the pair test: ticks 7-13 after a cue ends (1D ticks). Measured: the
// cue's own echo dominates the first 5 ticks, the recalled partner leads from tick 7 and fades by
// tick 17-19 (dev brains 3004-3007, 128 words).
constexpr uint64_t kMomentFrom = 6, kMomentTo = 13;

int runPairLoadTest(const Config& cfg, uint64_t maxPairs) {
    // NCM_WORDLIST: A (default, the list above) or B, C, ... (stage 2, unique words in every list).
    const char* listName = std::getenv("NCM_WORDLIST");
    const int listIndex = listName && listName[0] >= 'B' && listName[0] <= 'Z' ? listName[0] - 'B' : -1;
    if (listIndex >= int(extraWordLists().size())) {
        std::fprintf(stderr, "error: word list %s does not exist (A to %c)\n", listName, char('A' + extraWordLists().size()));
        return 2;
    }
    const std::vector<std::string>& words = listIndex < 0 ? pairWords() : extraWordLists()[size_t(listIndex)];
    std::printf("word list %c (%zu words)\n", listIndex < 0 ? 'A' : char('B' + listIndex), words.size());
    const size_t total = std::min<size_t>(maxPairs ? maxPairs : words.size() / 2, words.size() / 2);
    std::printf("Pair load: pairs learned one after another; hear the first word, is the second one recalled?\n");
    double finalRecall[2] = {0.0, 0.0}; // [untrained, learned] true-recall share at the last stage
    // Big runs (NCM_PAIR_FAST set): learning matrix only, no link readouts, tested from 16 pairs on.
    const bool fast = std::getenv("NCM_PAIR_FAST") != nullptr;
    const bool echo = std::getenv("NCM_ECHO") != nullptr; // echo check (diagnostic)
    const bool timecourse = std::getenv("NCM_TIMECOURSE") != nullptr;
    const bool passTests = std::getenv("NCM_PASS_TESTS") != nullptr;
    const bool testOnly = std::getenv("NCM_TEST_ONLY") != nullptr;
    const char* stateIn = std::getenv("NCM_STATE_IN");   // continue a saved brain
    const char* stateOut = std::getenv("NCM_STATE_OUT"); // save the brain at the end
    const int passStart = std::getenv("NCM_PASS_START") ? std::max(1, std::atoi(std::getenv("NCM_PASS_START"))) : 1;
    const int passes = std::getenv("NCM_PASSES") ? std::max(1, std::atoi(std::getenv("NCM_PASSES"))) : 1;
    // Repetition (diagnostic): times each pair is said when learned (default 10), and spaced review.
    const int repeats = std::getenv("NCM_PAIR_REPEATS") ? std::max(1, std::atoi(std::getenv("NCM_PAIR_REPEATS"))) : 10;
    const int review = std::getenv("NCM_REVIEW") ? std::max(0, std::atoi(std::getenv("NCM_REVIEW"))) : 0;
    const int reviewRepeats = std::getenv("NCM_REVIEW_REPEATS") ? std::max(1, std::atoi(std::getenv("NCM_REVIEW_REPEATS"))) : 3;
    // Reference shapes free of the cue: every partner word heard alone by a fresh untrained matrix
    // with the same wiring. An echo of the cue word has nothing in common with them.
    Patterns alone;
    if (!fast) {
        Session ref(cfg, false);
        for (size_t p = 0; p < total; ++p) {
            alone.push_back(ref.present(words[2 * p + 1] + " ", kStore, 1.0f, false, kStore / 2));
            ref.silence(kGap, false);
        }
    }
    for (int learning = 1; learning >= (fast ? 1 : 0); --learning) {
        Session s(cfg, learning == 1);
        Patterns partner; // shape of each pair's second word while the pair was learned
        Patterns cueInPair; // shape of each pair's first word while the pair was learned
        Patterns cueFresh;  // echo check: each cue heard alone right after its pair was learned
        size_t next = fast ? 16 : 4;
        // One brain across runs (NCM_STATE_IN / NCM_STATE_OUT): restore it with its stored patterns.
        if (stateIn && learning == 1) {
            StateFile f(stateIn, false);
            s.state(f);
            f.patterns(partner);
            f.patterns(cueInPair);
            std::printf("  continuing the brain saved in %s (pass %d onward)\n", stateIn, passStart);
            if (passStart == 1 || testOnly) { // a new list (or only a test): this list's own patterns start empty
                partner.clear();
                cueInPair.clear();
            }
        }
        size_t oracleRight = 0; // perfect memory: closest stored cue (see below)
        std::vector<double> tcOwn(T(40), 0.0), tcOther(T(40), 0.0), tcCue(T(40), 0.0), tcRight(T(40), 0.0);
        double tcEver = 0.0, tcN = 0.0;
        for (size_t it = 0; it < total * passes; ++it) {
            // NCM_PASSES: the whole list is taught again (second pass), then tested once more.
            const size_t p = it % total;
            const bool firstPass = it < total && passStart == 1; // the brain's very first pass
            // NCM_TEST_ONLY: a saved brain is only graded on this list (does it still remember it?).
            if (testOnly && p + 1 < total) continue;
            if (!testOnly) {
            const std::string a = words[2 * p] + " ", bw = words[2 * p + 1] + " ";
            const std::string pair = a + bw;
            // The pair is said, then a pause, then said again (10 times). Without the pause the
            // stream "apple river apple river" also teaches "river then apple", and an order rule
            // that strengthens "earlier -> later" and weakens "later -> earlier" cancels itself.
            std::vector<double> shape, cueShape;
            for (int r = 0; r < repeats; ++r) {
                for (size_t pos = 0; pos < pair.size(); ++pos) {
                    s.present(std::string(1, pair[pos]), 1, 1.0f, true, UINT64_MAX);
                    if (r >= repeats / 2) s.accumulate(pos >= a.size() ? shape : cueShape);
                }
                s.silence(T(30), true);
            }
            if (firstPass) {
                partner.push_back(shape);
                cueInPair.push_back(cueShape);
            }
            s.silence(kGap, true);
            // Echo check: the cue heard alone right after its pair was learned (listening, no learning),
            // to tell drift over time from the difference between a word in its pair and alone.
            if (echo && learning == 1 && firstPass) {
                s.setLearning(false);
                cueFresh.push_back(s.present(a, 4 * a.size(), 1.0f, true, a.size()));
                s.silence(kGap, false);
                s.setLearning(true);
            }
            // Spaced review (NCM_REVIEW = older pairs per new pair, NCM_REVIEW_REPEATS times each):
            // after each new pair, older pairs are said again a few times, as when learning words.
            for (int j = 0; j < review && p > 0 && firstPass; ++j) {
                uint64_t h = (uint64_t(p) + 1) * 0x9E3779B97F4A7C15ull ^ (uint64_t(j) + 1) * 0xC2B2AE3D27D4EB4Full;
                h ^= h >> 29;
                h *= 0xBF58476D1CE4E5B9ull;
                h ^= h >> 32;
                const size_t q = size_t(h % uint64_t(p)); // an older pair, spread over all of them
                const std::string old = words[2 * q] + " " + words[2 * q + 1] + " ";
                for (int r = 0; r < reviewRepeats; ++r) {
                    for (size_t pos = 0; pos < old.size(); ++pos) s.present(std::string(1, old[pos]), 1, 1.0f, true, UINT64_MAX);
                    s.silence(T(30), true);
                }
                s.silence(kGap, true);
            }
            } // teaching
            // NCM_PASS_TESTS: graded only at the end of every pass (a learning curve over passes).
            const bool stageTest = testOnly ? p + 1 == total : passTests ? p + 1 == total
                                             : (firstPass && (p + 1 == next || p + 1 == total)) || (!firstPass && it + 1 == total * passes);
            if (stageTest) {
                if (passTests) std::printf("  after pass %zu over all %zu pairs:\n", size_t(passStart) + it / total, total);
                else if (!firstPass) std::printf("  after %d passes over all %zu pairs:\n", passes, total);
                oracleRight = 0;
                std::fill(tcOwn.begin(), tcOwn.end(), 0.0); // moment-by-moment readout: this test only
                std::fill(tcOther.begin(), tcOther.end(), 0.0);
                std::fill(tcCue.begin(), tcCue.end(), 0.0);
                std::fill(tcRight.begin(), tcRight.end(), 0.0);
                tcEver = tcN = 0.0;
                size_t right = 0, rightOld = 0, rightNew = 0, rightAlone = 0, rightOwn = 0, rightMoment = 0;
                std::string momentPairs; // per pair in list order: 1 = recalled at the moment
                std::vector<bool> recalledOwn(p + 1, false);
                double margin = 0.0, marginOwn = 0.0;
                std::string mistakes, mistakesOwn;
                // Yardstick in the matrix's own present language: every partner word heard alone
                // by this same matrix now (no learning), a few repeats each.
                // Heard in listening mode (as while learning: learned links muted by novelty) but
                // with learning paused, so stored memories do not fire into the reference shapes.
                Patterns ownAlone;
                s.setLearning(false);
                for (size_t k = 0; k <= p; ++k) {
                    const std::string bw2 = words[2 * k + 1] + " ";
                    ownAlone.push_back(s.present(bw2, 4 * bw2.size(), 1.0f, true, bw2.size()));
                    s.silence(kGap, false);
                }
                // Echo check (NCM_ECHO): every cue word heard alone the same way, to see how much of
                // the activity after a cue is the cue's own echo.
                Patterns cueOwn;
                if (echo)
                    for (size_t k = 0; k <= p; ++k) {
                        const std::string aw2 = words[2 * k] + " ";
                        cueOwn.push_back(s.present(aw2, 4 * aw2.size(), 1.0f, true, aw2.size()));
                        s.silence(kGap, false);
                    }
                double echoSum[2][4] = {}; // [wrong, right] x {after~cue, after~own, after~taken, cue~taken}
                // Drift (with the echo check): how alike a word heard alone now is to the same word as it
                // was while its pair was learned (1 = unchanged), for right and wrong pairs.
                double drift[2][3] = {}; // [wrong, right] x {cue now vs in pair, cue now vs just after learning, just after vs in pair}
                size_t echoN[2] = {0, 0}, rightNoEcho = 0;
                std::string stillWrong;
                s.setLearning(learning == 1);
                // Stored links, read directly (no dynamics): the learned flow from each cue word's
                // own shape into every partner's shape, and back. Tells "not stored" from "stored
                // but not expressed".
                if (learning && !fast) {
                    Patterns cueAlone;
                    s.setLearning(false);
                    for (size_t k = 0; k <= p; ++k) {
                        const std::string aw = words[2 * k] + " ";
                        cueAlone.push_back(s.present(aw, 4 * aw.size(), 1.0f, true, aw.size()));
                        s.silence(kGap, false);
                    }
                    s.setLearning(true);
                    size_t linkRight = 0;
                    double fOwn = 0.0, fOther = 0.0, fBack = 0.0, fSelf = 0.0;
                    for (size_t k = 0; k <= p; ++k) {
                        const double own = s.flow(cueAlone[k], ownAlone[k]);
                        double best = 0.0;
                        for (size_t j = 0; j <= p; ++j)
                            if (j != k) best = std::max(best, s.flow(cueAlone[k], ownAlone[j]));
                        linkRight += own > best;
                        fOwn += own / double(p + 1);
                        fOther += best / double(p + 1);
                        fBack += s.flow(ownAlone[k], cueAlone[k]) / double(p + 1);
                        fSelf += s.flow(cueAlone[k], cueAlone[k]) / double(p + 1);
                    }
                    // The same with what all words share removed (mean shape subtracted): the part of
                    // each shape that is specific to the word.
                    {
                        const size_t dim = cueAlone[0].size();
                        std::vector<double> mean(dim, 0.0);
                        for (size_t k = 0; k <= p; ++k)
                            for (size_t i = 0; i < dim; ++i) mean[i] += (cueAlone[k][i] + ownAlone[k][i]) / double(2 * (p + 1));
                        Patterns cc = cueAlone, pc = ownAlone;
                        for (size_t k = 0; k <= p; ++k)
                            for (size_t i = 0; i < dim; ++i) {
                                cc[k][i] -= mean[i];
                                pc[k][i] -= mean[i];
                            }
                        size_t right2 = 0, rightBack = 0;
                        double o2 = 0.0, x2 = 0.0, b2 = 0.0;
                        for (size_t k = 0; k <= p; ++k) {
                            const double own = s.flow(cc[k], pc[k]);
                            double best = -1e9, bestB = -1e9;
                            for (size_t j = 0; j <= p; ++j)
                                if (j != k) {
                                    best = std::max(best, s.flow(cc[k], pc[j]));
                                    bestB = std::max(bestB, s.flow(pc[k], cc[j]));
                                }
                            const double back = s.flow(pc[k], cc[k]);
                            right2 += own > best;
                            rightBack += back > bestB;
                            o2 += own / double(p + 1);
                            x2 += best / double(p + 1);
                            b2 += back / double(p + 1);
                        }
                        std::printf("     WORD-SPECIFIC LINKS (shared part removed): cue->own partner strongest for %zu of %zu "
                                    "(own %+.4f, best other %+.4f); partner->cue %zu of %zu (%+.4f)\n",
                                    right2, p + 1, o2, x2, rightBack, p + 1, b2);
                    }
                    std::printf("     STORED LINKS cue->partner: strongest link points to the right partner for %zu of %zu\n"
                                "       strength: cue->own partner %.4f, cue->best other partner %.4f, partner->cue %.4f, cue->itself %.4f\n",
                                linkRight, p + 1, fOwn, fOther, fBack, fSelf);
                }
                for (size_t k = 0; k <= p; ++k) {
                    const std::string cue = words[2 * k] + " ";
                    const std::vector<double> cueNow = s.present(cue, cue.size(), 1.0f, false, 0);
                    // Perfect memory (a yardstick, not part of the brain): pick the pair whose cue, as it
                    // was while the pair was learned, is most like the cue heard now. Right for every
                    // pair = the brain's own word patterns keep the pairs apart; storage is the limit.
                    if (learning && cueInPair.size() > p) {
                        double bestCue = -2.0;
                        size_t bestJ = 0;
                        for (size_t j = 0; j <= p; ++j) {
                            const double sim = lab::cosine(cueNow, cueInPair[j]);
                            if (sim > bestCue) {
                                bestCue = sim;
                                bestJ = j;
                            }
                        }
                        oracleRight += bestJ == k;
                    }
                    // Recall moment by moment (NCM_TIMECOURSE, last stage): the same 40 ticks of silence,
                    // ticked one at a time; at every tick the activity is compared with the own partner,
                    // the best other partner and the cue itself (as learned).
                    std::vector<double> after, moment;
                    if (!(timecourse && learning && p + 1 == total)) {
                        // Ticked one at a time (same dynamics as one call); the recall moment is kept.
                        for (uint64_t t = 0; t < T(40); ++t) {
                            s.silence(1, false);
                            std::vector<double> snap;
                            s.accumulate(snap);
                            if (after.size() != snap.size()) after.assign(snap.size(), 0.0);
                            if (moment.size() != snap.size()) moment.assign(snap.size(), 0.0);
                            for (size_t i2 = 0; i2 < snap.size(); ++i2) {
                                after[i2] += snap[i2];
                                if (t >= kMomentFrom && t < kMomentTo) moment[i2] += snap[i2];
                            }
                        }
                    }
                    if (timecourse && learning && p + 1 == total) {
                        bool ever = false;
                        for (uint64_t t = 0; t < T(40); ++t) {
                            s.silence(1, false);
                            std::vector<double> snap;
                            s.accumulate(snap);
                            if (after.size() != snap.size()) after.assign(snap.size(), 0.0);
                            if (moment.size() != snap.size()) moment.assign(snap.size(), 0.0);
                            for (size_t i2 = 0; i2 < snap.size(); ++i2) {
                                after[i2] += snap[i2];
                                if (t >= kMomentFrom && t < kMomentTo) moment[i2] += snap[i2];
                            }
                            if (t >= tcOwn.size()) continue;
                            const double own = lab::cosine(snap, ownAlone[k]);
                            double other = -1.0;
                            for (size_t j = 0; j <= p; ++j)
                                if (j != k) other = std::max(other, lab::cosine(snap, ownAlone[j]));
                            tcOwn[t] += own;
                            tcOther[t] += other;
                            tcCue[t] += cueInPair.size() > k ? lab::cosine(snap, cueInPair[k]) : 0.0;
                            tcRight[t] += own > other ? 1.0 : 0.0;
                            ever = ever || own > other;
                        }
                        tcEver += ever ? 1.0 : 0.0;
                        tcN += 1.0;
                    }
                    // Recall at the moment of recall: the same comparison on ticks 7-13 after the cue only
                    // (after the cue's own echo has faded, before the recalled word fades), for every pair.
                    {
                        const double ownM = lab::cosine(moment, ownAlone[k]);
                        double bestM = -1.0;
                        for (size_t j = 0; j <= p; ++j)
                            if (j != k) bestM = std::max(bestM, lab::cosine(moment, ownAlone[j]));
                        rightMoment += ownM > bestM;
                        momentPairs += ownM > bestM ? '1' : '0';
                    }
                    s.silence(kGap, false);
                    const bool havePatterns = partner.size() > p && cueInPair.size() > p; // absent when only testing
                    const double own = havePatterns ? lab::cosine(after, partner[k]) : 0.0;
                    double best = -1.0;
                    size_t bestJ = k;
                    for (size_t j = 0; j <= p && havePatterns; ++j) {
                        if (j == k) continue;
                        const double sim = lab::cosine(after, partner[j]);
                        if (sim > best) {
                            best = sim;
                            bestJ = j;
                        }
                    }
                    const bool ok = havePatterns && own > best;
                    right += ok;
                    (k < (p + 1) / 2 ? rightOld : rightNew) += ok;
                    margin += (own - best) / double(p + 1);
                    if (!ok && learning) mistakes += " " + words[2 * k] + ">" + words[2 * bestJ + 1];
                    // Strict count: against the partner words' shapes heard alone (fresh matrix).
                    if (!fast) {
                        double ownA = lab::cosine(after, alone[k]), bestA = -1.0;
                        for (size_t j = 0; j <= p; ++j)
                            if (j != k) bestA = std::max(bestA, lab::cosine(after, alone[j]));
                        rightAlone += ownA > bestA;
                    }
                    double ownO = lab::cosine(after, ownAlone[k]), bestO = -1.0;
                    size_t bestOJ = k;
                    for (size_t j = 0; j <= p; ++j) {
                        if (j == k) continue;
                        const double sim = lab::cosine(after, ownAlone[j]);
                        if (sim > bestO) {
                            bestO = sim;
                            bestOJ = j;
                        }
                    }
                    rightOwn += ownO > bestO;
                    recalledOwn[k] = ownO > bestO;
                    if (echo && learning) {
                        const int ok = ownO > bestO ? 1 : 0;
                        echoSum[ok][0] += lab::cosine(after, cueOwn[k]);
                        echoSum[ok][1] += ownO;
                        echoSum[ok][2] += ok ? 0.0 : bestO;
                        echoSum[ok][3] += ok ? 0.0 : lab::cosine(cueOwn[k], ownAlone[bestOJ]);
                        drift[ok][0] += lab::cosine(cueOwn[k], cueInPair[k]);
                        if (k < cueFresh.size()) {
                            drift[ok][1] += lab::cosine(cueOwn[k], cueFresh[k]);
                            drift[ok][2] += lab::cosine(cueFresh[k], cueInPair[k]);
                        }
                        ++echoN[ok];
                        // The same choice with the cue's own echo taken out of the activity.
                        std::vector<double> rest = after;
                        double dot = 0.0, nn = 0.0;
                        for (size_t i = 0; i < rest.size(); ++i) {
                            dot += rest[i] * cueOwn[k][i];
                            nn += cueOwn[k][i] * cueOwn[k][i];
                        }
                        const double proj = nn > 0.0 ? dot / nn : 0.0;
                        for (size_t i = 0; i < rest.size(); ++i) rest[i] = std::max(0.0, rest[i] - proj * cueOwn[k][i]);
                        double o2 = lab::cosine(rest, ownAlone[k]), b2 = -1.0;
                        size_t b2J = k;
                        for (size_t j = 0; j <= p; ++j) {
                            if (j == k) continue;
                            const double sim = lab::cosine(rest, ownAlone[j]);
                            if (sim > b2) {
                                b2 = sim;
                                b2J = j;
                            }
                        }
                        rightNoEcho += o2 > b2;
                        if (o2 <= b2) stillWrong += " " + words[2 * k] + ">" + words[2 * b2J + 1];
                    }
                    marginOwn += (ownO - bestO) / double(p + 1);
                    if (ownO <= bestO && learning) mistakesOwn += " " + words[2 * k] + ">" + words[2 * bestOJ + 1];
                }
                std::printf("  .. %s, %zu pairs: %zu right (%.0f%%), older half %zu, newer half %zu, margin %+.3f, chance %.0f%%\n",
                            learning ? "learned" : "untrained", p + 1, right, 100.0 * double(right) / double(p + 1), rightOld,
                            rightNew, margin, 100.0 / double(p + 1));
                std::printf("     strict (partner shape heard alone): %zu right (%.0f%%)\n", rightAlone,
                            100.0 * double(rightAlone) / double(p + 1));
                std::printf("     TRUE RECALL (partner heard alone by this same matrix): %zu of %zu right (%.0f%%), margin %+.3f\n",
                            rightOwn, p + 1, 100.0 * double(rightOwn) / double(p + 1), marginOwn);
                finalRecall[learning] = double(rightOwn) / double(p + 1);
                std::printf("     RECALL AT THE MOMENT (ticks %llu-%llu after the cue, partner heard alone by this same matrix): %zu of %zu right (%.0f%%)\n",
                            (unsigned long long)kMomentFrom + 1, (unsigned long long)kMomentTo, rightMoment, p + 1,
                            100.0 * double(rightMoment) / double(p + 1));
                if (learning) std::printf("     recalled at the moment, pair by pair in list order: %s\n", momentPairs.c_str());
                if (timecourse && learning && p + 1 == total && tcN > 0.0) {
                    std::printf("     RECALL MOMENT BY MOMENT (ticks after the cue ends; similarity to the own partner, the best other partner, the cue itself; share right at that tick):\n");
                    for (size_t t = 0; t < tcOwn.size(); t += 2)
                        std::printf("       tick %2zu: own %.3f  best other %.3f  cue %.3f  right %3.0f%%\n", t + 1, tcOwn[t] / tcN,
                                    tcOther[t] / tcN, tcCue[t] / tcN, 100.0 * tcRight[t] / tcN);
                    std::printf("       right at some moment: %.0f%% of pairs\n", 100.0 * tcEver / tcN);
                }
                if (learning && cueInPair.size() > p)
                    std::printf("     PERFECT MEMORY (closest stored cue, as learned): %zu of %zu right (%.0f%%)\n", oracleRight, p + 1,
                                100.0 * double(oracleRight) / double(p + 1));
                if (!mistakesOwn.empty()) std::printf("       wrong (cue>recalled):%s\n", mistakesOwn.c_str());
                if (echo && learning) {
                    for (int ok = 1; ok >= 0; --ok) {
                        const double n = double(std::max<size_t>(1, echoN[ok]));
                        std::printf("       echo check, %s pairs (%zu): activity after cue is like the cue %.3f, like own "
                                    "partner %.3f", ok ? "right" : "wrong", echoN[ok], echoSum[ok][0] / n, echoSum[ok][1] / n);
                        if (!ok)
                            std::printf(", like the word taken %.3f; cue itself like the word taken %.3f",
                                        echoSum[ok][2] / n, echoSum[ok][3] / n);
                        std::printf("\n");
                    }
                    std::printf("       echo check: right with the cue's echo taken out %zu of %zu (%.0f%%)\n", rightNoEcho, p + 1,
                                100.0 * double(rightNoEcho) / double(p + 1));
                    if (!stillWrong.empty()) std::printf("       echo check: still wrong (cue>taken):%s\n", stillWrong.c_str());
                    for (int ok = 1; ok >= 0; --ok) {
                        const double n = double(std::max<size_t>(1, echoN[ok]));
                        std::printf("       drift, %s pairs: cue alone now vs in its pair %.3f; cue alone now vs alone just after learning %.3f (drift over time); alone just after vs in its pair %.3f (context)\n",
                                    ok ? "right" : "wrong", drift[ok][0] / n, drift[ok][1] / n, drift[ok][2] / n);
                    }
                }
                // Per pair (learning matrix): the stored link measured on the words as they were
                // heard together (cue -> own partner vs the strongest cue -> other partner), and
                // whether the partner was truly recalled. Tells "not stored" from "not expressed".
                if (learning && !fast) {
                    std::printf("     per pair: link to own partner / strongest other (stored?) | recalled?\n");
                    for (size_t k = 0; k <= p; ++k) {
                        const double own = s.flow(cueInPair[k], partner[k]);
                        double best = 0.0;
                        for (size_t j = 0; j <= p; ++j)
                            if (j != k) best = std::max(best, s.flow(cueInPair[k], partner[j]));
                        const bool recalled = recalledOwn[k];
                        std::printf("       %2zu %-6s %.3f / %.3f %-4s | %s\n", k + 1, words[2 * k].c_str(), own, best,
                                    own > best ? "yes" : "NO", recalled ? "yes" : "NO");
                    }
                }
                // Calibration: does a partner word heard inside its pair look like itself heard alone?
                if (!fast) {
                    size_t match = 0;
                    double ownSim = 0.0, otherSim = 0.0;
                    for (size_t k = 0; k <= p; ++k) {
                        const double own = lab::cosine(partner[k], alone[k]);
                        double best = -1.0;
                        for (size_t j = 0; j <= p; ++j)
                            if (j != k) best = std::max(best, lab::cosine(partner[k], alone[j]));
                        match += own > best;
                        ownSim += own / double(p + 1);
                        otherSim += best / double(p + 1);
                    }
                    std::printf("     calibration: word inside its pair vs the same word alone: %zu of %zu recognisable (alike %.3f, best other %.3f)\n",
                                match, p + 1, ownSim, otherSim);
                }
                if (!mistakes.empty()) std::printf("     wrong partner (cue>recalled):%s\n", mistakes.c_str());
                std::fflush(stdout);
                next *= 2;
            }
        }
        if (stateOut && learning == 1) {
            StateFile f(stateOut, true);
            s.state(f);
            f.patterns(partner);
            f.patterns(cueInPair);
            std::printf("  brain saved in %s\n", stateOut);
        }
    }
    // Pass: the learning matrix truly recalls at least 75% of the partners at the last stage, and
    // the untrained twin (which can only guess or echo) at most 25%.
    const bool pass = finalRecall[1] >= 0.75 && finalRecall[0] <= 0.25;
    std::printf("  word pairs: true recall %.0f%% (need >= 75%%) vs untrained %.0f%% (need <= 25%%): %s\n",
                100.0 * finalRecall[1], 100.0 * finalRecall[0], pass ? "PASS" : "FAIL");
    return pass ? 0 : 3;
}

// Pair links (diagnostic): is order stored? One pair ("apple river ", said 10 times with pauses)
// is learned. The 3D state at every tick position of the pair is summed over the last repeats;
// the learned flow between those states is printed as a table (row = from, column = to).
// A stored order shows as strong flow from a position to the positions that follow it and weak
// flow back. Also printed: how alike the states are, and the flow into an unrelated word.
int runPairLinksTest(const Config& cfg) {
    const std::string pair = "apple river ";
    Session s(cfg, true);
    std::vector<std::vector<double>> P(pair.size());
    const int repeats = 10;
    for (int r = 0; r < repeats; ++r) {
        for (size_t pos = 0; pos < pair.size(); ++pos) {
            s.present(std::string(1, pair[pos]), 1, 1.0f, true, UINT64_MAX);
            if (r >= repeats / 2) s.accumulate(P[pos]);
        }
        s.silence(T(30), true);
    }
    s.setLearning(false); // listening mode, links unchanged: the stored pair does not fire into it
    const std::vector<double> other = s.present("candy ", 24, 1.0f, true, 6);
    s.setLearning(true);
    s.silence(kGap, false);
    std::printf("Pair links after learning %c%s%c (10 times, with pauses): learned flow from row to column\n        ", '"', pair.c_str(), '"');
    for (size_t j = 0; j < pair.size(); ++j) std::printf("   %c   ", pair[j] == ' ' ? '_' : pair[j]);
    std::printf(" | candy\n");
    for (size_t i = 0; i < pair.size(); ++i) {
        std::printf("   %c   ", pair[i] == ' ' ? '_' : pair[i]);
        for (size_t j = 0; j < pair.size(); ++j) std::printf(" %.3f ", s.flow(P[i], P[j]));
        std::printf(" | %.3f\n", s.flow(P[i], other));
    }
    std::printf("  how alike the states are (row vs column):\n");
    for (size_t i = 0; i < pair.size(); ++i) {
        std::printf("   %c   ", pair[i] == ' ' ? '_' : pair[i]);
        for (size_t j = 0; j < pair.size(); ++j) std::printf(" %.3f ", lab::cosine(P[i], P[j]));
        std::printf(" | %.3f\n", lab::cosine(P[i], other));
    }
    // Word level: first word (positions 0-5) -> second word (6-11) and back.
    std::vector<double> A, B;
    for (size_t i = 0; i < pair.size(); ++i) {
        auto& t = i < 6 ? A : B;
        if (t.size() != P[i].size()) t.assign(P[i].size(), 0.0);
        for (size_t k = 0; k < t.size(); ++k) t[k] += P[i][k];
    }
    std::printf("  word level: apple->river %.4f, river->apple %.4f, apple->apple %.4f, river->river %.4f, apple->candy %.4f\n",
                s.flow(A, B), s.flow(B, A), s.flow(A, A), s.flow(B, B), s.flow(A, other));
    return 0;
}

// Context (diagnostic): does a word keep its identity whatever came before it? Untrained matrix,
// listening only. "river" is heard after a pause, after "apple", after "storm" and after itself;
// its shape (3D state summed over its own letters) is compared across those settings, per field,
// and with a different word ("candy") heard in the same settings.
int runWordContextTest(const Config& cfg) {
    const char* names[kFields] = {"Input", "Memory", "Reasoning", "Output"};
    Session s(cfg, false);
    auto shapeOf = [&](const std::string& before, const std::string& word) {
        std::vector<double> shape;
        for (int r = 0; r < 6; ++r) {
            if (!before.empty()) s.present(before, before.size(), 1.0f, true, UINT64_MAX);
            // The matrix shows a chunk only after hearing it (one chunk = 3 ticks), so the word's
            // shape is read 3 ticks late: from its 4th tick to 3 ticks after its end.
            for (size_t i = 0; i < word.size(); ++i) {
                s.present(std::string(1, word[i]), 1, 1.0f, true, UINT64_MAX);
                if (r >= 2 && i >= 3) s.accumulate(shape);
            }
            for (int t = 0; t < 3; ++t) {
                s.silence(1, false);
                if (r >= 2) s.accumulate(shape);
            }
            s.silence(T(30) - 3, false);
        }
        s.silence(kGap, false);
        return shape;
    };
    const std::vector<double> rPause = shapeOf("", "river "), rApple = shapeOf("apple ", "river "),
                              rStorm = shapeOf("storm ", "river "), rSelf = shapeOf("river ", "river "),
                              rPause2 = shapeOf("", "river "), cPause = shapeOf("", "candy "),
                              cApple = shapeOf("apple ", "candy ");
    const size_t per = rPause.size() / kFields;
    std::printf("Word context (untrained): how alike is \"river\" to itself in different settings, per field\n");
    std::printf("                                          Input  Memory Reason Output\n");
    auto row = [&](const char* label, const std::vector<double>& a, const std::vector<double>& b2) {
        std::printf("  %-38s", label);
        for (uint32_t f = 0; f < kFields; ++f) std::printf("  %.3f", lab::cosine(a, b2, f * per, (f + 1) * per));
        std::printf("\n");
    };
    row("river after a pause, heard twice", rPause, rPause2);
    row("river after a pause vs after apple", rPause, rApple);
    row("river after apple vs after storm", rApple, rStorm);
    row("river after a pause vs after river", rPause, rSelf);
    row("river vs candy, both after a pause", rPause, cPause);
    row("river vs candy, both after apple", rApple, cApple);
    (void)names;
    return 0;
}

// Recall detail (diagnostic): what exactly comes back. 8 memories are stored as in CP3, then each
// is cued (40%). The cells active at the end of the cue (last 10 ticks) are compared with each
// stored memory's cells (binary sets, per field and overall):
//   complete = share of the own memory's cells that came back,
//   clean    = share of the active cells that belong to the own memory,
//   other    = share of the active cells that belong to the best-matching other memory,
//   size     = active cells / own memory's cells (1 = same size as stored).
// Shows whether a failure is an incomplete memory, the right memory plus extra cells, or the
// wrong memory. Learning matrix and untrained twin.
int runRecallDetailTest(const Config& cfg) {
    const std::vector<std::string> items = {"a", "k", "z", "m", "q", "e", "t", "w"};
    std::printf("Recall detail: %zu memories, each cued at %.0f%%; cells active at the end of the cue vs stored cells\n",
                items.size(), 100.0 * kCueFraction);
    for (int learning = 1; learning >= 0; --learning) {
        Session s(cfg, learning == 1);
        const Patterns stored = storeAll(s, items, kStore);
        // A stored memory's cells: voxel channels active in at least a quarter of its storage ticks.
        const double storedTicks = double(kStore - kStore / 2);
        std::vector<std::vector<uint8_t>> sets;
        for (const auto& p : stored) {
            std::vector<uint8_t> set(p.size());
            for (size_t i = 0; i < p.size(); ++i) set[i] = p[i] > 0.0 && p[i] / storedTicks > 0.02;
            sets.push_back(set);
        }
        const size_t per = stored[0].size() / kFields;
        std::printf("  %s\n    memory  complete  clean   other(best)  size   | recalled as | full cue: complete clean | 40%% cue reaches (complete 40/full)\n", learning ? "LEARNED" : "UNTRAINED");
        double sumC = 0, sumP = 0, sumO = 0, sumS = 0, sumRatio = 0;
        for (size_t k = 0; k < items.size(); ++k) {
            std::vector<double> window;
            for (uint64_t t = 0; t < kCue; ++t) {
                s.present(items[k], 1, kCueFraction, false, UINT64_MAX);
                if (t + 10 >= kCue) s.accumulate(window);
            }
            s.silence(kGap, false);
            std::vector<uint8_t> act(window.size());
            size_t nAct = 0;
            for (size_t i = 0; i < window.size(); ++i) nAct += (act[i] = window[i] / 10.0 > 0.02);
            auto overlap = [&](const std::vector<uint8_t>& set, size_t& setSize) {
                size_t both = 0;
                setSize = 0;
                for (size_t i = 0; i < set.size(); ++i) {
                    setSize += set[i];
                    both += set[i] && act[i];
                }
                return both;
            };
            size_t ownSize = 0;
            const size_t ownBoth = overlap(sets[k], ownSize);
            size_t bestOther = 0, bestJ = k;
            for (size_t j = 0; j < sets.size(); ++j) {
                if (j == k) continue;
                size_t sz = 0;
                const size_t o = overlap(sets[j], sz);
                if (o > bestOther) {
                    bestOther = o;
                    bestJ = j;
                }
            }
            double best = -1.0;
            size_t endsIn = k;
            for (size_t j = 0; j < stored.size(); ++j) {
                const double sim = lab::cosine(window, stored[j]);
                if (sim > best) {
                    best = sim;
                    endsIn = j;
                }
            }
            // Reference: the full letter, same window length, same counting.
            std::vector<double> full;
            for (uint64_t t = 0; t < kCue; ++t) {
                s.present(items[k], 1, 1.0f, false, UINT64_MAX);
                if (t + 10 >= kCue) s.accumulate(full);
            }
            s.silence(kGap, false);
            size_t fullBoth = 0, fullAct = 0;
            for (size_t i = 0; i < full.size(); ++i) {
                const bool a = full[i] / 10.0 > 0.02;
                fullAct += a;
                fullBoth += a && sets[k][i];
            }
            const double complete = ownSize ? double(ownBoth) / double(ownSize) : 0.0;
            const double completeFull = ownSize ? double(fullBoth) / double(ownSize) : 0.0;
            const double cleanFull = fullAct ? double(fullBoth) / double(fullAct) : 0.0;
            const double clean = nAct ? double(ownBoth) / double(nAct) : 0.0;
            const double other = nAct ? double(bestOther) / double(nAct) : 0.0;
            const double size = ownSize ? double(nAct) / double(ownSize) : 0.0;
            sumC += complete / items.size();
            sumP += clean / items.size();
            sumO += other / items.size();
            sumS += size / items.size();
            std::printf("    %-6s  %.2f      %.2f    %.2f (%s)     %.2f   | %-4s%-9s | %.2f     %.2f  | %.0f%%\n", items[k].c_str(), complete, clean,
                        other, items[bestJ].c_str(), size, items[endsIn].c_str(), endsIn == k ? "" : " <-WRONG", completeFull,
                        cleanFull, completeFull > 0 ? 100.0 * complete / completeFull : 0.0);
            sumRatio += completeFull > 0 ? complete / completeFull / items.size() : 0.0;
        }
        std::printf("    mean    %.2f      %.2f    %.2f          %.2f   | 40%% cue reaches %.0f%% of what the full letter brings\n", sumC, sumP, sumO, sumS, 100.0 * sumRatio);
        (void)per;
    }
    return 0;
}

} // namespace ncm
