#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "ncm/BlockStore.hpp"
#include "ncm/LinkStore.hpp"
#include "ncm/Buffer.hpp"
#include "ncm/Config.hpp"
#include "ncm/Microtubule.hpp"
#include "ncm/Somatic.hpp"
#include "ncm/State.hpp"

namespace ncm {

struct LevelStats {
    std::array<double, kFields> active_fraction{}; // share of cells counted as active
    std::array<double, kFields> mean{};            // mean channel value
};

// Running totals of learning activity, for diagnostics.
struct LearningStats {
    uint64_t calls = 0;    // learn() calls that applied a non-zero rate
    uint64_t learners = 0; // voxel updates (active voxels per call, summed)
    double change = 0.0;   // total absolute Hebbian change to learned strengths
    double scaled = 0.0;   // total strength removed by synaptic scaling
};

struct MatrixStats {
    LevelStats line;  // 1D
    LevelStats sheet; // 2D
    LevelStats voxel; // 3D
};

// The Neural Cellular Matrix: four 3D fields; every voxel holds a 2D sheet;
// every sheet cell holds a 1D line (spec Section 2).
//
// Each level advances with its own step function, written as "update every cell
// from the current buffers into the next buffers" with no hidden state, so the
// same logic ports directly to GPU compute shaders later (spec Stage 6).
// Diagnostic: where a field's 3D input came from on the last step. `plastic` is the learned part,
// `total` all positive input (learned + fixed paths); the *Active sums cover firing voxels only.
struct DriveBreakdown {
    double plastic = 0.0, total = 0.0, plasticActive = 0.0, totalActive = 0.0, activeVoxels = 0.0;
};
// Diagnostic: net input of the firing voxels of a field on the last step, by source.
enum DriveSource : uint32_t {
    kLearnedWithin, kLearned4D, kFixedLocal, kFixedLongRange, kFixed4D, kInputDepth, kFixedSpread, kUpward,
    kSources
};
struct DriveSources {
    double firing = 0.0;               // firing voxels
    std::array<double, kSources> net{}; // summed over firing voxels
};
// Diagnostic: how the learned connections of a field are used. Fill = a channel's incoming learned
// strength / plastic budget; topSourceShare = share of all outgoing learned strength held by the
// top 1% of source channels (hubs).
struct WeightHealth {
    double meanFill = 0.0, shareFull = 0.0, shareUsed = 0.0, topSourceShare = 0.0;
};

class NeuralCellularMatrix {
public:
    explicit NeuralCellularMatrix(const Config& cfg);

    NeuralCellularMatrix(const NeuralCellularMatrix&) = delete;
    NeuralCellularMatrix& operator=(const NeuralCellularMatrix&) = delete;

    void step1D();
    void step2D();
    void step3D();

    // Hebbian learning (spec Section 5A), applied right after step3D():
    // association + order - Oja normalization, scaled by the modulator M in [0, 1].
    // Learns the 3D neighbourhood, long-range and 4D connections from excitatory
    // sources, and each voxel's sheet modulation. M = 0 leaves everything frozen.
    void learn(float modulator);
    // Settling: one more learning pass from every cell's word trace (what it fired during the word).
    void learnWord(float modulator);
    void settleCap(float* out, size_t b, size_t e);

    // Sleep: faint random nudges (each voxel with probability `prob` gets `level` on one channel per
    // 3D step) let the brain fall into what it has learned; 0 = off.
    void setNoise(float level, float prob) { noiseLevel_ = level, noiseProb_ = prob; }
    // Sleep unlearning (Crick-Mitchison): every learned link between two voxels firing together now is
    // weakened by eta x (their product); the slow consolidated part is left alone, so what is stored
    // stays while over-strong attractors (magnets) are trimmed most.
    void learnSleep(float eta);
    // lesion: every learned link is cut (set to 0) with probability p, fixed by the seed (robustness tests).
    void lesion(float p);
    // Learning from right and wrong (feedback_tau): good (+1) or bad (-1) for what was just done.
    void feedback(float signal);
    // 2D learning (sheet_learn), applied right after step2D().
    void learn2D(float modulator);

    // The current surprise modulator M in [0, 1]. Besides gating learning it sets the
    // mode: high M = encoding (learned connections turned down), low M = recall.
    void setModulator(float modulator) { modulator_ = modulator; }

    // Pharmakon: whether the coming 3D step is also a 4D step (the 4D-lattice coupling updates
    // and learns only then; in between its drive is held).
    void setTick4D(bool fourD) { tick4_ = fourD; }
    // bind_clean: whether the coming 3D step is the word-end (space) step; with bind_clean 1 it does
    // not add to the word trace (audit-01 finding 3a). Set by the session around step3D().
    void setWordEndStep(bool on) { wordEndStep_ = on; }
    // settle_cap's heard counts per field (diagnostic): the last heard step's, and their long-run mean
    // (settle_fair's cap reference). Only kept while settle_cap > 0.
    std::array<size_t, kFields> heardCounts() const { return heardActive_; }
    std::array<double, kFields> heardMeans() const { return heardMean_; }
    // 3D steps taken so far (diagnostic: whether a tick had a 3D step).
    uint64_t steps3D() const { return steps3D_; }

    // Learn by predicting (predict_surprise): after a 3D step, how much of the voxels' firing their
    // learned links did not predict (0 = fully expected, 1 = all new). Kept until the next call.
    float predictSurprise();
    float lastSurprise() const { return lastSurprise_; }
    // inspect (diagnostics): each voxel's learned input and all its positive input on the last 3D step.
    const AVec<float>& diagLearned() const { return diagPlastic3_; }
    const AVec<float>& diagTotalInput() const { return diagInput3_; }

    // Field roles: a word ends here. The Memory field forgets its order window and pauses learning
    // for a few 3D steps, so it never links one word to the next.
    void wordBoundary();

    // Share of a fingerprint's motor-surface lines whose exit cells are active:
    // how strongly the matrix is "about to say" that character (spec Section 5A).
    double motorOverlap(const std::vector<uint32_t>& fingerprint) const;

    // Sensory surface (spec Section 6B): face x = 0 of the Input field.
    // `active_lines` are surface line indices whose entry cells fire this tick;
    // all other entry cells are held silent while input is on.
    void setSensoryInput(const std::vector<uint32_t>& active_lines);
    void clearSensoryInput();

    // Motor surface (spec Section 6C): face x = N-1 of the Output field.
    // Clamping places a pattern on the exit cells (imitation, spec Section 7B).
    void clampMotor(const std::vector<uint32_t>& active_lines);
    void releaseMotor();
    // Surface line indices whose exit cells are currently active.
    std::vector<uint32_t> readMotorExit() const;
    // Speaking step 2 (imitation): the mouth's sheet cells (the Output field's far face, one per
    // surface line) are set to a letter's fingerprint while it is heard in a lesson, so the usual
    // learning ties "what came before" to "the mouth says this". readMotorSheets: those that fire.
    void clampMotorSheets(const std::vector<uint32_t>& active_lines);
    // speak_ior (competitive queuing): the mouth cells of a letter just said are inhibited for a while, so the next
    // strongest letter of the plan comes out instead of the same one again (inhibition of return).
    void inhibitMotor(const std::vector<uint32_t>& active_lines, float amount);
    void releaseMotorSheets() { motorSheetOn_ = false; }
    std::vector<uint32_t> readMotorSheets() const;
    // Diagnostic: per mouth line, the learned downward drive into its sheet cell right now (strongest
    // channel of sum_c w[b][c] x voxel_c) and the cell's present value (strongest channel).
    void mouthDrive(std::vector<float>& drive, std::vector<float>& value, std::vector<float>* weight = nullptr) const;
    // inner_sense: the inner face's sheet cells (x = 0 of field inner_field) show the brain's own state;
    // readInnerSheets: those that fire (read with the inner sense off, it is the brain's own guess).
    void clampInnerSheets(const std::vector<uint32_t>& active_lines);
    void releaseInnerSheets() { innerSheetOn_ = false; }
    void setInnerLines(const std::vector<uint32_t>& active_lines); // inner_lines: enter like the ear
    void clearInnerLines() { innerLineOn_ = false; }
    std::vector<uint32_t> readInnerSheets() const;

    // Silences every cell (states only; learned connections and thresholds are kept).
    // A diagnostic, used to test whether lingering activity causes memories to merge.
    void clearActivity();

    MatrixStats computeStats(bool voxelOnly = false) const; // voxelOnly: leave the sheet and line levels at 0
    const LearningStats& learningStats() const { return learnStats_; }
    const std::array<float, kFields>& fieldGains() const { return fieldGain_; }
    // Diagnostic: the gain control of the 4D cells in each w-slice (lattice; Prime: the field's gain).
    std::array<std::array<float, 3>, kFields> sliceGains() const {
        std::array<std::array<float, 3>, kFields> out{};
        for (uint32_t s = 0; s < kFields; ++s) out[s] = {fieldGain_[s], fieldGain_[s], fieldGain_[s]};
        if (cellGain_.empty()) return out;
        const size_t per = cellGain_.size() / kFields;
        for (uint32_t s = 0; s < kFields; ++s) {
            float lo = 1e9f, hi = -1e9f;
            double sum = 0.0;
            for (size_t k = s * per; k < (s + 1) * per; ++k) {
                lo = std::min(lo, cellGain_[k]);
                hi = std::max(hi, cellGain_[k]);
                sum += cellGain_[k];
            }
            out[s] = {lo, float(sum / double(per)), hi};
        }
        return out;
    }
    // Total strength of the plastic (learned) part of all connections.
    double totalPlasticStrength() const;
    // Diagnostic: total learned (plastic) drive the pattern `from` would send into the pattern
    // `to` (both 3D state vectors, e.g. accumulated activity), normalized by both patterns'
    // norms. Measures a stored association directly, independent of recall dynamics.
    double plasticFlow(const std::vector<double>& from, const std::vector<double>& to);
    std::array<DriveBreakdown, kFields> driveBreakdown() const;
    std::array<WeightHealth, kFields> weightHealth();
    std::array<DriveSources, kFields> driveSources() const;

    const Config& config() const { return cfg_; }
    const AVec<float>& lineState() const { return s1_.cur; }
    const AVec<float>& sheetState() const { return s2_.cur; }
    const AVec<float>& voxelState() const { return s3_.cur; }
    const AVec<float>& voxelThresholds() const { return s3_.theta; }
    const std::vector<float>& presynapticRoom() const { return preRoom_; } // diagnostic (presynaptic_bound)
    // Read-only views for the activity monitor (Monitor.hpp).
    const std::vector<uint8_t>& lineQuiet() const { return lineQuietCur_; }   // 1 = the line is silent
    const std::vector<uint8_t>& sheetQuiet() const { return sheetQuietCur_; } // 1 = the voxel's sheet is silent
    const AVec<float>& latticeDriveFixed() const { return hold4Fixed_; }     // held 4D-lattice drive (Pharmakon)
    const AVec<float>& latticeDriveLearned() const { return hold4Learned_; }
    // Microtubule objective reductions so far (all voxels).
    // Firing probe (env NCM_PROBE=1): per w-slice, sound and silence, why voxels fire or not.
    std::string probeReport() const;
    uint64_t microtubuleCollapses() const { return mt1_.collapses() + mt2_.collapses() + mt3_.collapses(); }
    uint64_t somaticReductions() const { return soma_.reductions(); }
    float somaticMismatch() const { return soma_.mismatch(); }
    bool somaticOn() const { return soma_.on(); }
    size_t microtubules() const { return mt1_.tubes() + mt2_.tubes() + mt3_.tubes(); }
    size_t memoryBytes() const;
    std::string memoryReport() const; // where the memory goes, part by part (MEMORY json line)
    // Which learned blocks are stored (ever learned something), per kind and field, and the memory
    // they take against storing every block (one BLOCKS json line).
    std::string blockReport() const;
    // I-01i (audit-01 finding 5): per field, the mean number of learned link blocks per voxel holding any
    // non-zero weight (fast or slow), by kind [near, long-range, 4D, cue route]. With `inside` (a 0/1 mask
    // per voxel), only voxels in the mask count, and only blocks whose source is also in the mask (the
    // learned partners a voxel has inside one memory). Read only.
    std::array<std::array<double, 4>, kFields> linkBlocks(const std::vector<uint8_t>* inside = nullptr) const;
    // I-01h (audit-01 finding 4): per field and voxel group, the drive on the last 3D step, summed over the
    // group's voxels. group[v] picks the group (>= groups = skipped). fixed = the net fixed input (local,
    // long-range, 4D scaffold, input depth, spread, upward) after the silence gate; learned = the learned
    // input as applied (recall_gain, agc_plastic, learned upward; the settle_hold term is not in it);
    // total = all positive input. Read only.
    struct DriveGroup { double voxels = 0.0, firing = 0.0, fixed = 0.0, learned = 0.0, total = 0.0; };
    std::vector<DriveGroup> driveGroups(const std::vector<uint8_t>& group, uint32_t groups) const;
    double prunedWeights() const { return pruned_; } // weights removed by pruning so far (not saved)
    // Save or restore everything that changes while the brain runs (one brain across runs).
    // Restoring needs a brain built with the same configuration and seed.
    void state(StateFile& s);

    size_t voxelIndex(uint32_t field, uint32_t x, uint32_t y, uint32_t z) const {
        return ((size_t(field) * N_ + z) * N_ + y) * N_ + x;
    }

private:
    void initInhibitory();
    void initSharedRules();
    void initPositionWeights();
    void initVoxelWeights();
    void initSurfaces();
    void applySurfaceClamps();

    // Calls fn(block, src) - or fn(block, src, kind) - for every learned C3 x C3 block entering
    // voxel v: neighbourhood (kind 0, except self-persistence), long-range (1), 4D (2) and the
    // learned cue route (3), from excitatory sources only. Blocks are handed over whole (empty
    // ones as zeros); what fn writes is stored (only the non-zero links). A fn taking
    // const float* only reads, and nothing is stored back.
    // with4D = false skips the 4D-lattice blocks (Pharmakon: they learn only on 4D steps).
    template <class Fn>
    void forEachLearnedBlock(size_t v, Fn&& fn, bool with4D = true);

    Config cfg_;
    uint32_t N_, S_, L_;
    size_t V_, Vf_, SS_, Q_, P_;

    LevelState s1_; // 1D line cells, C1 channels
    LevelState s2_; // 2D sheet cells, C2 channels
    LevelState s3_; // 3D voxels, C3 channels

    std::vector<uint8_t> inhib2_; // inhibitory flag per sheet cell
    std::vector<uint8_t> inhib3_; // inhibitory flag per voxel

    // Drive per cell for the local competition (spec Section 3C); scratch, rewritten every step.
    AVec<float> drive2_;
    AVec<float> drive3_;
    AVec<float> diagPlastic3_; // learned part of each voxel's input on the last step (diagnostic)
    AVec<float> diagInput3_;   // all positive input of each voxel on the last step (diagnostic)
public:
    // Time spent per level (seconds), for finding what to speed up (NCM_PROFILE prints it).
    double time1D = 0.0, time2D = 0.0, time3D = 0.0, timeLearn = 0.0;
private:
    std::vector<float> lineWeight_; // recency weight of each line position in the upward summary
    AVec<float> asmInh_;            // learned inhibitory weight per long-range link (assembly inhibition)
    AVec<float> usage3_;            // per voxel channel: share of its learned-input budget in use (pattern separation)
    // Learned cue route (spread_plastic): one C3 x C3 block per feedforward spread source.
    AVec<float> WS_;
    std::array<size_t, kFields> spreadLinks_{};   // spread sources per voxel of each field (all earlier fields)
    std::array<size_t, kFields> spreadBase_{};    // first block of each field in WS_
    uint32_t spreadCount(uint32_t g) const { return g == 0 ? spreadK_ : std::min<uint32_t>(spreadK_, cfg_.link4d_spread); }
    size_t spreadBlock(size_t v, uint32_t g, uint32_t l) const {
        if (lattice_) return v * spreadK_ + l; // Pharmakon: every voxel has spreadK_ sources
        const uint32_t f = uint32_t(v / Vf_);
        size_t off = 0;
        for (uint32_t h = 0; h < g; ++h) off += spreadCount(h);
        return spreadBase_[f] + (v - size_t(f) * Vf_) * spreadLinks_[f] + off + l;
    }
    AVec<float> diagSource3_;  // net input per voxel and DriveSource on the last step (diagnostic)

    // Fatigue per cell (2D and 3D), and each voxel's long-run average activity (covariance learning).
    AVec<float> fatigue2_;
    AVec<float> fatigue3_;
    AVec<float> average3_;
    // Per line: 1 if the line is entirely silent in s1_.cur / s1_.next (event-driven skipping).
    std::vector<uint8_t> lineQuietCur_, lineQuietNext_;
    std::vector<float> preRoom_; // per source voxel channel: unused share of its outgoing budget
    // Per voxel: 1 if its whole sheet is silent in s2_.cur / s2_.next; sheetSkip_ marks the
    // sheets skipped in the current 2D step.
    std::vector<uint8_t> sheetQuietCur_, sheetQuietNext_, sheetSkip_;
    AVec<float> orderTrace3_; // per voxel channel: decaying recent activity (order timing window)
    AVec<float> ctx3_;        // per voxel channel: slow trace of recent firing (held clues; context_tau)
    AVec<float> fbTrace_;     // per voxel channel: what it did lately, for right/wrong (feedback_tau)
    AVec<float> hold4Ctx_;    // per voxel channel: learned 4D drive from the partners' held clues
    uint32_t quietSteps_ = 0; // 3D steps since the last input (a pause clears the held clues)
    AVec<float> chanTheta3_;  // per voxel channel: threshold offset (channel balance); empty when off

    LearningStats learnStats_;
    float modulator_ = 0.0f;
    // Slow homeostasis (homeo_tau > 0): per cell, its activity averaged over homeo_tau steps; the
    // threshold follows that average, not the last step, so one word heard does not shift which
    // cells answer the next. Empty = the threshold follows each step's activity (as before).
    std::vector<float> homeo2_, homeo3_;
    // Acetylcholine (ach): per area its level, 1 = new (take in, learn), 0 = familiar (recall).
    std::vector<float> achArea_;
    std::vector<float> wordTrace_;          // settle_bind: per voxel channel, its peak firing during the current word
    bool wordEndStep_ = false;              // bind_clean: this 3D step is the word-end (space) step
    uint64_t steps3D_ = 0;                  // 3D steps taken (diagnostic, not saved)
    const float* learnFrom_ = nullptr;      // learnWord: learn() reads these traces instead of the state
    float learnScale_ = 1.0f;
    std::array<size_t, kFields> heardActive_{}; // settle_cap: voxels firing per field at the last heard step
    std::array<double, kFields> heardMean_{};   // settle_fair: long-run mean of those counts (average_tau; not saved)
    std::vector<float> budgetGrow_; // budget_grow: per voxel channel and link kind, how far its budget has grown (x plastic_budget)
    std::vector<double> achExplained_, achFired_;
public:
    void updateAch(bool hearing);
    std::string driveReport(); // where each field's input comes from, now (audit)
    float achMean() const { double t = 0; for (float a : achArea_) t += a; return achArea_.empty() ? -1.0f : float(t / achArea_.size()); }
private:
    float homeoAvg(std::vector<float>& avg, size_t i, float now) const {
        if (avg.empty()) return now;
        float& a = avg[i];
        a += (now - a) / cfg_.homeo_tau;
        return a;
    }
    uint32_t memoryPause_ = 0; // field roles: 3D steps left in which the Memory field does not learn
    float lastSurprise_ = 1.0f;
    float noiseLevel_ = 0.0f, noiseProb_ = 0.0f; // sleep nudges
    uint64_t noiseStep_ = 0; // learn by predicting: share of the last 3D step's firing not predicted

    // Cosmos Pharmakon (lattice4d): the 4D lattice.
    bool lattice_ = false;
    uint32_t B_ = 0;           // voxels per lattice cell along each inner axis (the 4D links' grid)
    uint32_t R_ = 0;           // voxels per 4D working area along each axis (gain, soma, microtubules, ACh)
    uint32_t hBlocks_ = 3;     // learned 4D blocks per voxel: 3 other fields (Prime) or 80 lattice neighbours
    bool tick4_ = true;        // the current 3D step is a 4D step
    std::vector<int8_t> lat4_; // 80 x (dx, dy, dz, dw): the 4D neighbourhood
    std::vector<float> latScale_;   // per 4D-lattice offset: scaffold scale (lattice_falloff, direction)
    std::vector<float> latDir_;
    float latAvgHave_ = 0.0f;       // average weight of a voxel's existing 4D links (lattice_edge_norm 2)     // per 4D-lattice offset: direction scale, also for the learned part (as Prime's feedback)
    std::vector<uint32_t> latPerm_; // lattice_scramble: 80 x B^3 shuffles of the place inside a 4D cell
    AVec<float> hold4Fixed_, hold4Learned_, hold4Out_; // per voxel channel: 4D drive held between 4D steps (Out: learned, from w-1)
    std::vector<float> cellGain_;          // gain control per 4D cell
    // Firing probe (NCM_PROBE=1): per voxel this step, the 4D-lattice signal from excitatory and from
    // inhibitory partners, the strongest channel's final input and the firing threshold; and sums
    // per w-slice x {sound, silence}.
    bool probe_ = false;
    AVec<float> probeExc_, probeInh_, probeMax_, probeThr_;
    struct ProbeSums {
        double steps = 0, voxels = 0, with4D = 0, exc = 0, inh = 0, learned4D = 0, input = 0, maxIn = 0, thr = 0,
               above = 0, active = 0, fired = 0, gain = 0, strength = 0, strong = 0;
        std::array<double, 8> sources{};
    };
    std::array<std::array<ProbeSums, 2>, kFields> probeSums_{};
    // Gain-control region of voxel v (lattice_agc: 4D cell, w-slice or whole brain).
    size_t gainOf(size_t v) const {
        const int grain = int(cfg_.lattice_agc + 0.5f);
        return grain == 2 ? 0 : grain == 1 ? v / Vf_ : cell4Of(v);
    }
    size_t cell4Of(size_t v) const {
        const uint32_t x = uint32_t(v % N_), y = uint32_t((v / N_) % N_), z = uint32_t((v / (size_t(N_) * N_)) % N_);
        const uint32_t A = N_ / R_;
        return ((size_t(v / Vf_) * A + z / R_) * A + y / R_) * A + x / R_;
    }
    // The counterpart of voxel (x, y, z, w) in the 4D cell at lattice offset k, or SIZE_MAX outside.
    size_t lattice4Partner(uint32_t x, uint32_t y, uint32_t z, uint32_t w, uint32_t k) const {
        const int8_t* o = lat4_.data() + 4 * k;
        if (!latPerm_.empty()) { // scrambled counterpart: shuffle the place inside the 4D cell
            const uint32_t B = B_;
            const uint32_t p = ((z % B) * B + (y % B)) * B + (x % B);
            const uint32_t q = latPerm_[size_t(k) * B * B * B + p];
            x = x - x % B + q % B;
            y = y - y % B + (q / B) % B;
            z = z - z % B + q / (B * B);
        }
        const int64_t nx = int64_t(x) + o[0] * int64_t(B_), ny = int64_t(y) + o[1] * int64_t(B_),
                      nz = int64_t(z) + o[2] * int64_t(B_), nw = int64_t(w) + o[3];
        if (nx < 0 || ny < 0 || nz < 0 || nw < 0 || nx >= N_ || ny >= N_ || nz >= N_ || nw >= int64_t(kFields))
            return SIZE_MAX;
        return voxelIndex(uint32_t(nw), uint32_t(nx), uint32_t(ny), uint32_t(nz));
    }

    // Per-field gain on incoming signals (gain control), adapted toward the target activity.
    std::array<float, kFields> fieldGain_{1.0f, 1.0f, 1.0f, 1.0f};

    // Shared rules per level (evolved in Stage 5): row-major [out][in] channel matrices.
    AVec<float> W1_; // 3 offsets (left, self, right) x C1 x C1
    AVec<float> W2_; // 9 offsets (3 x 3) x C2 x C2

    // Fixed random position weights (spec Section 2B), shared per level.
    AVec<float> U1_; // line position k -> sheet cell:  L  x C2 x C1
    AVec<float> D1_; // sheet cell -> line entry cell:  C1 x C2 (the carry spreads it over positions)
    AVec<float> U2_; // sheet position  -> voxel:       SS x C3 x C2
    AVec<float> D2_; // voxel -> sheet position:        SS x C2 x C3

    // Learned connections (spec Section 2C) = fixed scaffold (StartingRule strengths, a
    // scaled one-to-one channel map applied on the fly) + the plastic parts stored here.
    // Per voxel, its incoming plastic blocks (C3 x C3 each), stored link by link (LinkStore):
    // blocks 0..26 the neighbourhood offsets (self block unused), then the long-range links
    // (longB_ + l), then the 4D links (h4B_ + k: 3 other fields, or 80 lattice neighbours).
    LinkStore links_;
    uint32_t longB_ = 27, h4B_ = 27;
    // Pharmakon: the learned cue route (spread_plastic) lives in links_ too, as blocks wsB_ + l
    // (no slow part); wsLinks_ says so. Loading reads it before links_, so it waits in wsLoad_.
    uint32_t wsB_ = 0;
    bool wsLinks_ = false;
    std::vector<std::vector<std::pair<uint32_t, float>>> wsLoad_;
    bool isCueBlock(const float* p) const {
        if (!wsLinks_) return false;
        const float* ws = LinkStore::workspace();
        return p >= ws + size_t(wsB_) * 2 * LinkStore::kBlock && p < ws + size_t(links_.blocksPerVoxel()) * 2 * LinkStore::kBlock;
    }
    std::vector<uint32_t> lrTarget_; // per voxel: long-range target voxels (fixed at random)
    std::vector<uint32_t> spreadPos_; // per voxel: random positions (index within a field) feeding it from earlier fields
    uint32_t spreadK_ = 0;                // random 4D sources per voxel (link4d_spread, scaled with size if set)
    std::vector<uint32_t> inputDepthPos_; // per Input-field voxel: random sensory-face positions (y + z*N)
    double pruned_ = 0.0;
    // Consolidated (slow) plastic parts: with consolidation on, each block handed over by
    // forEachLearnedBlock has its slow block right after it. Transmission uses fast + slow.
    float* slowOf(float* fastBlock) {
        if (!links_.hasSlow()) return nullptr;
        if (!WS_.empty() && fastBlock >= WS_.data() && fastBlock < WS_.data() + WS_.size()) return nullptr;
        if (isCueBlock(fastBlock)) return nullptr; // the cue route has no slow part
        return fastBlock + LinkStore::kBlock;
    }
    const float* slowOf(const float* fastBlock) const {
        if (!links_.hasSlow()) return nullptr;
        if (!WS_.empty() && fastBlock >= WS_.data() && fastBlock < WS_.data() + WS_.size()) return nullptr;
        if (isCueBlock(fastBlock)) return nullptr;
        return fastBlock + LinkStore::kBlock;
    }
    AVec<float> M2_;               // per voxel: C2 x C2 sheet modulation
    // Inner-level learning: per sheet cell q (voxel q / SS), one chunk (stored link by link, LinkStore):
    // the voxel's C3 x C2 learned upward weights from that cell (path 1, [c][b]), then the cell's
    // C2 x C3 learned downward weights (path 2, [b][c]); and each voxel's learned amount
    // (critical period). Saved in the dense layout of the old arrays (up: [v][c][cell][b],
    // down: [v][cell][b][c]).
    static constexpr size_t kInnerDown = size_t(C3) * C2; // the downward part starts here in a chunk
    LinkStore inner_; // per voxel: SS chunks (no slow part)
    bool innerUp_ = false, innerDown_ = false;
    AVec<float> innerLearned_;
    void stateInner(StateFile& st, bool down);
    void stateCue(StateFile& st);
    // 2D learned lateral links: per sheet cell 8 neighbours x C2 x C2 (sheet_learn).
    AVec<float> L2_;
    // Loop guard (link_use): per voxel channel, the resource of its learned links (1 = rested).
    AVec<float> linkRes_;
    // Predictive coding: a copy of the top-down predictions (hold4Learned_) read while it is rewritten.
    AVec<float> pred4_;
    // Vigilance: per voxel, its last mismatch (0..1) and the 3D steps left of a reset.
    AVec<float> mismatch3_, reset3_;
    // Engram allocation: per voxel, its excitability (0..1), and the 3D steps counted for its jitter.
    AVec<float> excit3_;
    uint64_t allocStep_ = 0;
    // A probe of the three parts while hearing: [prediction, firing] sums of what is sent inward,
    // mismatches above vigilance, resets, mean excitability (for the report).
public:
    struct TheoryProbe {
        double sent = 0.0, predicted = 0.0, mismatchN = 0.0, mismatchSum = 0.0, resets = 0.0;
    };
    const TheoryProbe& theoryProbe() const { return theory_; }
    double meanExcitability() const {
        double s = 0.0;
        for (float e : excit3_) s += e;
        return excit3_.empty() ? 1.0 : s / double(excit3_.size());
    }
private:
    TheoryProbe theory_;
    // up_evidence: per sheet cell, the share of its last drive that came from its own voxel.
    AVec<float> parentShare2_;
    // Microtubules in every cell (microtubule, mt_levels): one layer per level.
    MicrotubuleLayer mt1_, mt2_, mt3_;
    SomaticNetwork soma_;
    SomaticNetwork::Params somaParams() const;
    MicrotubuleLayer::Params mtParams() const;
    std::vector<uint32_t> mtActive_; // scratch: cells with any activity
    // Sheet cell next to q at offset (dy, dx), or SIZE_MAX at the edge; with sheet_continuous the
    // sheet continues into the neighbouring voxel's sheet (same z and w).
    size_t sheetNeighbour(size_t q, int dy, int dx) const {
        const size_t v = q / SS_, cell = q % SS_;
        int sy = int(cell / S_) + dy, sx = int(cell % S_) + dx;
        if (sy >= 0 && sx >= 0 && sy < int(S_) && sx < int(S_)) return v * SS_ + size_t(sy) * S_ + size_t(sx);
        if (cfg_.sheet_continuous < 0.5f) return SIZE_MAX;
        int x = int(v % N_), y = int((v / N_) % N_);
        const size_t rest = v / (size_t(N_) * N_); // z and w
        if (sx < 0) { --x; sx += int(S_); } else if (sx >= int(S_)) { ++x; sx -= int(S_); }
        if (sy < 0) { --y; sy += int(S_); } else if (sy >= int(S_)) { ++y; sy -= int(S_); }
        if (x < 0 || y < 0 || x >= int(N_) || y >= int(N_)) return SIZE_MAX;
        const size_t vn = (rest * N_ + size_t(y)) * N_ + size_t(x);
        return vn * SS_ + size_t(sy) * S_ + size_t(sx);
    }

    // Surfaces: surface line index -> sheet cell index q.
    std::vector<uint32_t> sensoryQ_;
    std::vector<uint32_t> motorQ_;
    std::vector<int32_t> motorLineOf_; // speak_ior: sheet cell -> motor surface line (-1 = not a mouth cell)
    std::vector<float> motorIOR_;      // speak_ior: inhibition per motor line, fading over speak_ior_tau ticks
    std::vector<uint8_t> sensoryDrive_;
    std::vector<uint8_t> motorDrive_;
    bool sensoryOn_ = false;
    bool motorOn_ = false;
    bool motorSheetOn_ = false;
    std::vector<uint8_t> motorSheetDrive_;
    std::vector<uint32_t> innerQ_;
    bool innerSheetOn_ = false;
    bool innerLineOn_ = false;
    std::vector<uint8_t> innerLineDrive_;
    std::vector<uint8_t> innerSheetDrive_;
};

} // namespace ncm
