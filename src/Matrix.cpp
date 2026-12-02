#include "ncm/Matrix.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <type_traits>
#include <stdexcept>

#include "ncm/Random.hpp"

#include <chrono>

namespace {
// Adds the time spent in a scope to a counter (profiling).
struct ScopeTimer {
    double& total;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    explicit ScopeTimer(double& t) : total(t) {}
    ~ScopeTimer() { total += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); }
};
} // namespace

namespace ncm {
namespace {

// y += scale * (A x), with A row-major [R][Cc]. Sizes are compile-time constants so the
// compiler can unroll fully and vectorize across rows; each row's sum keeps the same order,
// so results are bit-identical to the generic loop.
template <uint32_t R, uint32_t Cc>
inline void matvecFixed(const float* __restrict A, const float* __restrict x, float* __restrict y, float scale) {
    float acc[R];
    for (uint32_t r = 0; r < R; ++r) acc[r] = 0.0f;
    for (uint32_t c = 0; c < Cc; ++c) {
        const float xc = x[c];
        for (uint32_t r = 0; r < R; ++r) acc[r] += A[size_t(r) * Cc + c] * xc;
    }
    for (uint32_t r = 0; r < R; ++r) y[r] += scale * acc[r];
}

// y += scale * (W x) for one stored block (LinkStore::View): a whole block as before; a block of
// few links sums only those, row by row in column order, so each row's sum is the same number
// (a link not stored only ever added a zero). Fast part, then slow part, as two sums.
inline void sparseAdd(const uint8_t* pos, const float* w, uint32_t n, const float* __restrict x,
                      float* __restrict y, float scale) {
    float acc[C3];
    for (uint32_t r = 0; r < C3; ++r) acc[r] = 0.0f;
    for (uint32_t k = 0; k < n; ++k) acc[pos[k] / C3] += w[k] * x[pos[k] % C3];
    for (uint32_t r = 0; r < C3; ++r) y[r] += scale * acc[r];
}
inline void addLinksFast(const LinkStore::View& b, const float* x, float* y, float scale) { // fast part only
    if (!b.n) return;
    if (!b.pos) return matvecFixed<C3, C3>(b.fast, x, y, scale);
    sparseAdd(b.pos, b.fast, b.n, x, y, scale);
}
inline void addLinks(const LinkStore::View& b, const float* x, float* y, float scale) {
    if (!b.n) return; // an empty block adds nothing
    if (!b.pos) {
        matvecFixed<C3, C3>(b.fast, x, y, scale);
        if (b.slow) matvecFixed<C3, C3>(b.slow, x, y, scale);
        return;
    }
    sparseAdd(b.pos, b.fast, b.n, x, y, scale);
    if (b.slow) sparseAdd(b.pos, b.slow, b.n, x, y, scale);
}

// Inner chunk (C3 x C2 upward part at 0, C2 x C3 downward part at kDown): the upward dots of a
// voxel's channels with a sheet cell (dot[c] = sum over b in order), and the downward product
// into the sheet cell (y[b] += scale * sum over c in order). Links not stored only added zeros.
constexpr uint32_t kInnerDownAt = C3 * C2;
inline void innerUpDots(const LinkStore::View& ch, const float* sc, float* dot) {
    for (uint32_t c = 0; c < C3; ++c) dot[c] = 0.0f;
    if (!ch.pos) {
        for (uint32_t c = 0; c < C3; ++c) {
            const float* row = ch.fast + size_t(c) * C2;
            float d = 0.0f;
            for (uint32_t b = 0; b < C2; ++b) d += row[b] * sc[b];
            dot[c] = d;
        }
        return;
    }
    for (uint32_t k = 0; k < ch.n && ch.pos[k] < kInnerDownAt; ++k) dot[ch.pos[k] / C2] += ch.fast[k] * sc[ch.pos[k] % C2];
}
inline void innerDownAdd(const LinkStore::View& ch, const float* x, float* y, float scale) {
    float acc[C2];
    for (uint32_t b = 0; b < C2; ++b) acc[b] = 0.0f;
    if (!ch.pos) {
        const float* w = ch.fast + kInnerDownAt;
        for (uint32_t c = 0; c < C3; ++c)
            for (uint32_t b = 0; b < C2; ++b) acc[b] += w[size_t(b) * C3 + c] * x[c];
    } else {
        for (uint32_t k = 0; k < ch.n; ++k) {
            if (ch.pos[k] < kInnerDownAt) continue;
            const uint32_t i = ch.pos[k] - kInnerDownAt;
            acc[i / C3] += ch.fast[k] * x[i % C3];
        }
    }
    for (uint32_t b = 0; b < C2; ++b) y[b] += scale * acc[b];
}

// Dispatches the block sizes the matrix uses to the fixed-size kernel.
inline void matvecAdd(const float* __restrict A, const float* __restrict x, float* __restrict y,
                      uint32_t rows, uint32_t cols, float scale) {
    if (rows == C1 && cols == C1) return matvecFixed<C1, C1>(A, x, y, scale);
    if (rows == C1 && cols == C2) return matvecFixed<C1, C2>(A, x, y, scale);
    if (rows == C2 && cols == C1) return matvecFixed<C2, C1>(A, x, y, scale);
    if (rows == C2 && cols == C2) return matvecFixed<C2, C2>(A, x, y, scale);
    if (rows == C2 && cols == C3) return matvecFixed<C2, C3>(A, x, y, scale);
    if (rows == C3 && cols == C2) return matvecFixed<C3, C2>(A, x, y, scale);
    if (rows == C3 && cols == C3) return matvecFixed<C3, C3>(A, x, y, scale);
    for (uint32_t r = 0; r < rows; ++r) {
        const float* a = A + size_t(r) * cols;
        float acc = 0.0f;
        for (uint32_t c = 0; c < cols; ++c) acc += a[c] * x[c];
        y[r] += scale * acc;
    }
}

inline void setIdentity(float* A, uint32_t n, float value) {
    for (uint32_t i = 0; i < n; ++i) A[size_t(i) * n + i] = value;
}

// y += scale * x: a scaffold connection, a scaled one-to-one channel map.
inline void addScaled(const float* __restrict x, float* __restrict y, uint32_t n, float scale) {
    for (uint32_t c = 0; c < n; ++c) y[c] += scale * x[c];
}

// Bounded, sparse activation f (spec Section 4A): rectified and capped at 1.
inline float activate(float x) { return std::clamp(x, 0.0f, 1.0f); }

// Homeostasis (spec Section 3C) tracks a cell's mean activity, so over time each
// cell averages the target level: strongly on a small share of the time, silent otherwise.
inline void adaptThreshold(float& theta, float meanActivity, const LevelParams& lp, float target) {
    if (lp.homeostasis_rate > 0.0f)
        theta = std::clamp(theta + lp.homeostasis_rate * (meanActivity - target), lp.theta_min, lp.theta_max);
}

// Writes one cell's activated state; returns its drive (mean activated value).
// With keep < C, only the `keep` most strongly driven channels stay active: competition
// among the neurons inside one cell (ties go to the lower channel).
template <uint32_t C>
inline float activateCell(const float* in, float* out, float theta, uint32_t keep = C) {
    float sum = 0.0f;
    for (uint32_t c = 0; c < C; ++c) out[c] = activate(in[c] - theta);
    if (keep < C) {
        for (uint32_t c = 0; c < C; ++c) {
            if (out[c] == 0.0f) continue;
            uint32_t stronger = 0;
            for (uint32_t d = 0; d < C; ++d)
                if (in[d] > in[c] || (in[d] == in[c] && d < c)) ++stronger;
            if (stronger >= keep) out[c] = 0.0f;
        }
    }
    for (uint32_t c = 0; c < C; ++c) sum += out[c];
    return sum / float(C);
}

// 1D cells: no competition (lines carry sequences intact, spec Section 3C).
template <uint32_t C>
inline void finishCell(const float* in, float* out, float& theta, const LevelParams& lp, float target) {
    adaptThreshold(theta, activateCell<C>(in, out, theta), lp, target);
}

// Scales a cell's output (divisive fatigue) and returns its new mean.
template <uint32_t C>
inline float scaleCell(float* out, float factor) {
    float sum = 0.0f;
    for (uint32_t c = 0; c < C; ++c) sum += (out[c] *= factor);
    return sum / float(C);
}

// Lateral inhibition as local competition (spec Section 3C): a cell keeps its
// activity only if fewer than `winners` of its neighbours are driven harder
// (ties go to the lower index); otherwise its neighbours suppress it. Allowing a
// few winners per neighbourhood lets small groups of neighbouring cells fire
// together, which Hebbian learning needs to bind them. Returns the final mean.
template <uint32_t C>
inline float competeCell(float* out, float ownDrive, size_t own, const size_t* rivals, uint32_t rivalCount,
                         const float* drive, uint32_t winners, float fireLevel = 0.0f, float fireGain = 0.0f) {
    uint32_t stronger = 0;
    bool wins = ownDrive > 0.0f;
    for (uint32_t r = 0; wins && r < rivalCount; ++r) {
        const float d = drive[rivals[r]];
        if (d > ownDrive || (d == ownDrive && rivals[r] < own))
            if (++stronger >= winners) wins = false;
    }
    if (wins) {
        if (fireGain > 0.0f) {
            // Rate coding (a neuron's firing curve): silent below the firing level, rising
            // steeply above it, saturating at 1. Signals keep their strength between fields,
            // and fatigue lowers the rate smoothly instead of switching the cell on and off.
            float sum = 0.0f;
            for (uint32_t c = 0; c < C; ++c)
                sum += (out[c] = std::min(1.0f, fireGain * std::max(0.0f, out[c] - fireLevel)));
            return sum / float(C);
        }
        if (fireLevel > 0.0f) {
            // Firing: a winner whose strongest channel reaches the firing level fires at full
            // strength (its pattern across channels kept, strongest channel = 1), like a
            // neuron that spikes; below the level it stays silent instead of passing on a
            // faint copy of its input.
            float strongest = 0.0f;
            for (uint32_t c = 0; c < C; ++c) strongest = std::max(strongest, out[c]);
            if (strongest >= fireLevel) {
                float sum = 0.0f;
                for (uint32_t c = 0; c < C; ++c) sum += (out[c] /= strongest);
                return sum / float(C);
            }
            for (uint32_t c = 0; c < C; ++c) out[c] = 0.0f;
            return 0.0f;
        }
        return ownDrive;
    }
    for (uint32_t c = 0; c < C; ++c) out[c] = 0.0f;
    return 0.0f;
}

// One block of learned connections from cell j to cell i (spec Section 5A):
//   dW[a][b] = rate * ( (post[a] - c*avgPost)*(pre[b] - c*avgPre)        association (covariance)
//                     + lambda*(prePrev[b]*post[a] - pre[b]*postPrev[a])  order: j before i
//                     - post[a]^2 * W[a][b] )                             Oja normalization
// c blends plain Hebbian (0) and covariance (1) association. Strengths stay
// non-negative; a connection's sign comes from its source cell.
// `preRoom` (optional, per source channel in [0, 1]) scales strengthening by the source's unused
// outgoing budget (presynaptic bound); `linkMax` bounds each link by its own room.
// Returns the total absolute change applied to the block.
template <uint32_t C>
inline double hebbianBlock(float* W, const float* post, const float* postPrev, const float* pre,
                           const float* prePrev, float avgPost, float avgPre, float rate, float lambda,
                           float oja, float hetero, const float* preRoom, float linkMax, int ltdMode = 0,
                           float ltdScale = 1.0f) {
    double change = 0.0;
    for (uint32_t a = 0; a < C; ++a) {
        const float pa = post[a], qa = postPrev[a];
        if (pa == 0.0f && qa == 0.0f) continue;
        float* row = W + size_t(a) * C;
        const float da = pa - avgPost;
        for (uint32_t b = 0; b < C; ++b) {
            // Heterosynaptic depression: a silent input of an active cell is weakened by
            // `hetero` times the covariance term (1 = full covariance, 0 = only active inputs
            // change). Silent inputs include other memories' cells, so this erases them.
            const float preTerm = pre[b] == 0.0f ? hetero * (0.0f - avgPre) : pre[b] - avgPre;
            float dw;
            if (ltdMode == 0) {
                dw = da * preTerm + lambda * (prePrev[b] * pa - pre[b] * qa) - oja * pa * pa * row[b];
            } else {
                // order_ltd (audit-01 finding 3b): the weakening side of the order term scaled by ltdScale.
                // 1: the order term's net value where it is negative (late -> early); 2: its depressing
                // half (source now x target before) always. 0 scale = no order-driven weakening.
                float order = ltdMode == 2 ? lambda * (prePrev[b] * pa - ltdScale * pre[b] * qa)
                                           : lambda * (prePrev[b] * pa - pre[b] * qa);
                if (ltdMode == 1 && order < 0.0f) order *= ltdScale;
                dw = da * preTerm + order - oja * pa * pa * row[b];
            }
            float grow = preRoom ? preRoom[b] : 1.0f;
            if (linkMax > 0.0f) grow *= std::max(0.0f, 1.0f - row[b] / linkMax); // per-link bound
            const float updated = std::max(0.0f, row[b] + rate * (dw > 0.0f ? grow * dw : dw));
            change += std::fabs(updated - row[b]);
            row[b] = updated;
        }
    }
    return change;
}

// Predictive learning: each link changes by the error of the channel it feeds (fired minus
// predicted) times what its source did a moment before; growth is bounded as in hebbianBlock.
template <uint32_t C>
inline double predictiveBlock(float* W, const float* err, const float* prePrev, float rate, const float* preRoom,
                              float linkMax) {
    double change = 0.0;
    for (uint32_t a = 0; a < C; ++a) {
        const float e = err[a];
        if (e == 0.0f) continue;
        float* row = W + size_t(a) * C;
        for (uint32_t b = 0; b < C; ++b) {
            const float x = prePrev[b];
            if (x == 0.0f) continue;
            const float dw = e * x;
            float grow = preRoom ? preRoom[b] : 1.0f;
            if (linkMax > 0.0f) grow *= std::max(0.0f, 1.0f - row[b] / linkMax);
            const float updated = std::max(0.0f, row[b] + rate * (dw > 0.0f ? grow * dw : dw));
            change += std::fabs(updated - row[b]);
            row[b] = updated;
        }
    }
    return change;
}

inline bool anyActive(const float* a, const float* b, uint32_t n) {
    for (uint32_t c = 0; c < n; ++c)
        if (a[c] != 0.0f || b[c] != 0.0f) return true;
    return false;
}

// Event-driven updates (spec Section 3C): a silent source contributes nothing, so it is skipped.
inline bool isSilent(const float* x, size_t n) {
    for (size_t i = 0; i < n; ++i)
        if (x[i] != 0.0f) return false;
    return true;
}

// A held-clue trace too faint to matter (it decays toward zero but never reaches it).
inline bool isFaint(const float* x) {
    for (uint32_t i = 0; i < C3; ++i)
        if (x[i] > 1e-3f) return false;
    return true;
}

void fillNormal(AVec<float>& w, Rng& rng, double stddev) {
    for (float& v : w) v = float(rng.normal() * stddev);
}

} // namespace

NeuralCellularMatrix::NeuralCellularMatrix(const Config& cfg) : cfg_(cfg) {
    if (cfg.field_dim < 2 || cfg.sheet_dim < 2 || cfg.line_len < 2)
        throw std::invalid_argument("field, sheet and line sizes must all be at least 2");

    N_ = cfg.field_dim;
    S_ = cfg.sheet_dim;
    L_ = cfg.line_len;
    // Recency weights, scaled so they sum to the line length: older letters count less, but the
    // total signal a line hands up stays what it was without weighting (a held letter keeps
    // its full strength).
    lineWeight_.resize(L_);
    float weightSum = 0.0f;
    for (uint32_t k = 0; k < L_; ++k) weightSum += (lineWeight_[k] = std::pow(std::clamp(cfg.line_recency, 0.0f, 1.0f), float(k)));
    for (uint32_t k = 0; k < L_; ++k) lineWeight_[k] *= float(L_) / std::max(weightSum, 1e-6f);
    Vf_ = cfg.voxelsPerField();
    V_ = cfg.voxels();
    SS_ = cfg.sheetCellsPerVoxel();
    Q_ = cfg.sheetCells();
    P_ = cfg.lineCells();
    lattice_ = cfg.lattice4d > 0.5f;
    if (const char* pr = std::getenv("NCM_PROBE"); pr && std::atoi(pr) > 0) probe_ = true;
    if (lattice_) {
        if (N_ % kFields != 0 || N_ / kFields < 2)
            throw std::invalid_argument("the 4D lattice needs field_dim divisible by 4 (at least 8)");
        // R_: the 4D cells as working areas (gain control, somatic nodes, microtubule groups,
        // acetylcholine areas) - always a quarter of a field's side, so those parts work as before.
        // B_: the lattice the 4D links run on. lattice_cell > 0 makes it denser: cells of that many
        // voxels per side, so the number of lattice cells grows with the cube of the brain's width.
        R_ = N_ / kFields;
        B_ = R_;
        if (cfg.lattice_cell > 0.5f) {
            B_ = uint32_t(cfg.lattice_cell + 0.5f);
            if (B_ < 1 || N_ % B_ != 0) throw std::invalid_argument("lattice_cell must divide field_dim");
        }
        for (int dw = -1; dw <= 1; ++dw)
            for (int dz = -1; dz <= 1; ++dz)
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx)
                        if (dx || dy || dz || dw)
                            for (int c : {dx, dy, dz, dw}) lat4_.push_back(int8_t(c));
        hBlocks_ = uint32_t(lat4_.size() / 4); // 80
        for (uint32_t k = 0; k < hBlocks_; ++k) {
            int d = 0;
            for (int a = 0; a < 4; ++a) d += lat4_[4 * k + a] != 0;
            const int dw = lat4_[4 * k + 3]; // source at w + dw
            const float dir = dw > 0 ? cfg.lattice_back : dw == 0 ? cfg.lattice_side : 1.0f;
            latDir_.push_back(dir);
            latScale_.push_back(dir * std::pow(std::max(0.0f, cfg.lattice_falloff), float(d - 1)));
        }
        if (cfg.lattice_edge_norm > 1.5f) { // average weight of the existing links over all voxels
            double sum = 0.0;
            for (size_t v = 0; v < V_; ++v) {
                const uint32_t x = uint32_t(v % N_), y = uint32_t((v / N_) % N_), z = uint32_t((v / (size_t(N_) * N_)) % N_);
                for (uint32_t k = 0; k < hBlocks_; ++k)
                    if (lattice4Partner(x, y, z, uint32_t(v / Vf_), k) != SIZE_MAX) sum += latScale_[k];
            }
            latAvgHave_ = float(sum / double(V_));
        }
        if (cfg.lattice_scramble > 0.5f) {
            const uint32_t inner = B_ * B_ * B_;
            latPerm_.resize(size_t(hBlocks_) * inner);
            // Offsets are listed so that k and hBlocks_-1-k are opposite directions.
            for (uint32_t k = 0; k < hBlocks_ / 2; ++k) {
                uint32_t* p = latPerm_.data() + size_t(k) * inner;
                for (uint32_t i = 0; i < inner; ++i) p[i] = i;
                for (uint32_t i = inner - 1; i > 0; --i) { // Fisher-Yates, fixed by the seed
                    const uint32_t j = uint32_t(std::min<double>(i, hashUniform(cfg.seed, kStreamLattice4d, uint64_t(k) * inner + i) * double(i + 1)));
                    std::swap(p[i], p[j]);
                }
                uint32_t* back = latPerm_.data() + size_t(hBlocks_ - 1 - k) * inner;
                for (uint32_t i = 0; i < inner; ++i) back[p[i]] = i;
            }
        }
        hold4Fixed_.assign(V_ * C3, 0.0f);
        hold4Learned_.assign(V_ * C3, 0.0f);
        if (cfg.learning.encoding_suppression_4d_out >= 0.0f) hold4Out_.assign(V_ * C3, 0.0f);
        const size_t A = N_ / R_;
        cellGain_.assign(A * A * A * kFields, 1.0f);
    }

    if (probe_) {
        probeExc_.assign(V_, 0.0f);
        probeInh_.assign(V_, 0.0f);
        probeMax_.assign(V_, 0.0f);
        probeThr_.assign(V_, 0.0f);
    }
    s1_.allocate(P_, C1);
    lineQuietCur_.assign(Q_, 1);
    lineQuietNext_.assign(Q_, 1);
    sheetQuietCur_.assign(V_, 1);
    sheetQuietNext_.assign(V_, 1);
    sheetSkip_.assign(V_, 0);
    s2_.allocate(Q_, C2);
    s3_.allocate(V_, C3);
    drive2_.assign(Q_, 0.0f);
    drive3_.assign(V_, 0.0f);
    diagPlastic3_.assign(V_, 0.0f);
    diagInput3_.assign(V_, 0.0f);
    fatigue2_.assign(Q_, 0.0f);
    fatigue3_.assign(V_, 0.0f);
    average3_.assign(V_, cfg.target_activity);
    orderTrace3_.assign(V_ * C3, 0.0f);
    if (cfg.learning.context_tau > 0.0f) {
        ctx3_.assign(V_ * C3, 0.0f);
        hold4Ctx_.assign(V_ * C3, 0.0f);
    }
    if (cfg.learning.feedback_tau > 0.0f) fbTrace_.assign(V_ * C3, 0.0f);
    if (cfg.learning.channel_balance > 0.0f) chanTheta3_.assign(V_ * C3, 0.0f);
    if (cfg_.learning.assembly_inhibition > 0.0f) asmInh_.assign(V_ * size_t(cfg_.long_range_links), 0.0f);
    if (cfg_.separation > 0.0f) usage3_.assign(V_ * C3, 0.0f);
    diagSource3_.assign(V_ * kSources, 0.0f);

    initInhibitory();
    initSharedRules();
    initPositionWeights();
    initVoxelWeights();
    initSurfaces();
}

void NeuralCellularMatrix::initInhibitory() {
    inhib2_.resize(Q_);
    inhib3_.resize(V_);
    for (size_t q = 0; q < Q_; ++q)
        inhib2_[q] = hashUniform(cfg_.seed, kStreamInhibitory2, q) < cfg_.inhibitory_share;
    for (size_t v = 0; v < V_; ++v)
        inhib3_[v] = hashUniform(cfg_.seed, kStreamInhibitory3, v) < cfg_.inhibitory_share;
}

void NeuralCellularMatrix::initSharedRules() {
    const StartingRule& r = cfg_.rule;

    W1_.assign(3 * C1 * C1, 0.0f);
    setIdentity(W1_.data() + 0 * C1 * C1, C1, r.line_carry); // offset -1: from the left neighbour

    W2_.assign(9 * C2 * C2, 0.0f);
    for (uint32_t o = 0; o < 9; ++o)
        setIdentity(W2_.data() + size_t(o) * C2 * C2, C2, o == 4 ? r.sheet_self : r.sheet_neighbour);
}

void NeuralCellularMatrix::initPositionWeights() {
    // Fixed random projections, scaled by 1/sqrt(fan-in) so summaries and drives
    // keep a similar magnitude at every size (spec Section 2B).
    U1_.resize(size_t(L_) * C2 * C1);
    D1_.resize(size_t(C1) * C2);
    U2_.resize(SS_ * C3 * C2);
    D2_.resize(SS_ * C2 * C3);

    Rng u1(mix64(cfg_.seed ^ kStreamPositionUp1));
    Rng d1(mix64(cfg_.seed ^ kStreamPositionDown1));
    Rng u2(mix64(cfg_.seed ^ kStreamPositionUp2));
    Rng d2(mix64(cfg_.seed ^ kStreamPositionDown2));
    fillNormal(U1_, u1, 1.0 / std::sqrt(double(L_) * C1));
    fillNormal(D1_, d1, 1.0 / std::sqrt(double(C2)));
    fillNormal(U2_, u2, 1.0 / std::sqrt(double(SS_) * C2));
    fillNormal(D2_, d2, 1.0 / std::sqrt(double(C3)));
}

void NeuralCellularMatrix::initVoxelWeights() {
    // Every learned connection = fixed scaffold + plastic part. The scaffold is a scaled
    // one-to-one channel map (StartingRule strengths) applied on the fly and never stored
    // or changed; these arrays hold only the plastic part, which starts at zero.
    const uint32_t K = cfg_.long_range_links;

    const bool slow = cfg_.learning.consolidation_rate > 0.0f; // consolidated (slow) blocks beside the fast ones
    longB_ = 27;
    h4B_ = 27 + K;
    links_.init(V_, h4B_ + hBlocks_, slow);
    M2_.assign(V_ * C2 * C2, 0.0f);
    innerUp_ = cfg_.learning.inner_up > 0.0f;
    innerDown_ = cfg_.learning.inner_down > 0.0f;
    static_assert(2 * size_t(C3) * C2 == LinkStore::kBlock, "an inner chunk is one block");
    if (innerUp_ || innerDown_) {
        inner_.init(V_, uint32_t(SS_), false);
        innerLearned_.assign(V_, 0.0f);
    }
    if (cfg_.learning.sheet_learn > 0.0f) L2_.assign(Q_ * 8 * C2 * C2, 0.0f);
    if (cfg_.up_evidence > 0.0f) parentShare2_.assign(Q_, 0.0f);
    if (cfg_.learning.link_use > 0.0f) linkRes_.assign(V_ * C3, 1.0f);
    if (cfg_.learning.budget_grow > 0.0f) budgetGrow_.assign(V_ * C3 * 4, 1.0f);
    if (cfg_.settle_bind > 0.0f) wordTrace_.assign(V_ * C3, 0.0f);
    if (cfg_.ach > 0.5f) achArea_.assign(lattice_ ? cellGain_.size() : kFields, 1.0f), achExplained_.assign(achArea_.size(), 0.0), achFired_.assign(achArea_.size(), 0.0);
    if (cfg_.homeo_tau > 0.0f) { // slow homeostasis: thresholds follow each cell's long-run activity
        homeo2_.assign(Q_, cfg_.target_activity);
        homeo3_.assign(V_, cfg_.target_activity);
    }
    if (lattice_ && (cfg_.learning.pc_error > 0.0f || cfg_.learning.art_vigilance > 0.0f)) {
        if (hold4Out_.empty())
            throw std::invalid_argument("pc_error and art_vigilance need the outward 4D links split off (encoding_suppression_4d_out >= 0)");
        pred4_.assign(V_ * C3, 0.0f);
    }
    if (lattice_ && cfg_.learning.art_vigilance > 0.0f) mismatch3_.assign(V_, -1.0f), reset3_.assign(V_, 0.0f);
    if (cfg_.learning.alloc_gain > 0.0f) excit3_.assign(V_, 1.0f);
    if (cfg_.microtubule > 0.5f) {
        const int levels = int(cfg_.mt_levels + 0.5f);
        const uint32_t len = uint32_t(cfg_.mt_len + 0.5f);
        if (levels & 1) mt1_.init(P_, C1, len, cfg_.seed, 1);
        if (levels & 2) mt2_.init(Q_, C2, len, cfg_.seed, 2);
        if (levels & 4) {
            mt3_.init(V_, C3, len, cfg_.seed, 3);
            if (cfg_.mt_orch > 0.5f && lattice_) { // tubular inception: the tubes of each 4D cell work as one
                std::vector<uint32_t> g(V_);
                for (size_t v = 0; v < V_; ++v) g[v] = uint32_t(cell4Of(v));
                mt3_.setGroups(std::move(g), uint32_t(cellGain_.size()));
            }
        }
    }
    if (cfg_.soma > 0.5f) { // the somatic network: one node per 4D cell (per field without the lattice)
        std::vector<uint32_t> node(V_);
        for (size_t v = 0; v < V_; ++v) node[v] = uint32_t(lattice_ ? cell4Of(v) : v / Vf_);
        soma_.init(V_, C3, std::move(node), uint32_t(lattice_ ? cellGain_.size() : kFields), cfg_.seed, cfg_.compare > 0.5f, cfg_.soma_local > 0.5f);
    }
    lrTarget_.resize(V_ * K);

    // Long-range targets: random voxels in the same field, fixed for life (spec Section 3C).
    // Pharmakon: anywhere in the whole lattice (no fields).
    const int64_t voxels = int64_t(V_);
#pragma omp parallel for schedule(dynamic, 256)
    for (int64_t vi = 0; vi < voxels; ++vi) {
        const size_t v = size_t(vi);
        const bool anywhere = lattice_ && cfg_.lattice_lr_slice < 0.5f;
        const size_t fieldBase = anywhere ? 0 : (v / Vf_) * Vf_;
        const size_t range = anywhere ? V_ : Vf_;
        for (uint32_t l = 0; l < K; ++l) {
            size_t t = v;
            uint64_t attempt = 0;
            while (t == v && range > 1) {
                const double u = hashUniform(cfg_.seed, kStreamLongRange, (uint64_t(v) * K + l) * 64 + attempt++);
                t = fieldBase + std::min(size_t(u * double(range)), range - 1);
            }
            lrTarget_[v * K + l] = uint32_t(t);
        }
    }

    // Pattern-separating 4D sources: random positions within a field, fixed for life. With
    // link4d_spread_scaled the count grows with the field's side length (link4d_spread is the
    // count at side 12): the active share of a field falls as 1/side (activity enters through a
    // face), so each target then sees the same expected number of active sources at any size.
    spreadK_ = cfg_.link4d_spread;
    if (cfg_.link4d_spread_scaled > 0.5f && spreadK_ > 0)
        spreadK_ = std::max<uint32_t>(1, uint32_t(double(cfg_.link4d_spread) * double(N_) / 12.0 + 0.5));
    // Input-field depth sources: each interior voxel of the Input field (x > 0) gets fixed
    // random sources on the field's sensory face (x = 0). The face's active share is the same
    // at every size, so the count is not scaled (growth-safe).
    const uint32_t KD = cfg_.input_depth_spread;
    inputDepthPos_.assign(Vf_ * KD, 0);
    for (size_t v = 0; v < Vf_ * KD; ++v) {
        const double u = hashUniform(cfg_.seed, kStreamInputDepth, uint64_t(v));
        inputDepthPos_[v] = uint32_t(std::min(size_t(u * double(size_t(N_) * N_)), size_t(N_) * N_ - 1));
    }
    const uint32_t S4 = spreadK_;
    if (lattice_) {
        // Pharmakon: every voxel hears spreadK_ random voxels anywhere in the lattice.
        if (cfg_.spread_plastic > 0.0f && S4 > 0) { // the learned cue route: blocks wsB_ + l of links_
            wsB_ = h4B_ + hBlocks_;
            wsLinks_ = true;
            links_.init(V_, wsB_ + S4, links_.hasSlow());
        }
        spreadPos_.assign(V_ * S4, 0);
        const bool local = cfg_.spread_local > 0.5f;
        for (size_t v = 0; v < V_; ++v) {
            const uint32_t x = uint32_t(v % N_), y = uint32_t((v / N_) % N_), z = uint32_t((v / (size_t(N_) * N_)) % N_);
            const uint32_t w = uint32_t(v / Vf_);
            for (uint32_t l = 0; l < S4; ++l) {
                const uint64_t key = uint64_t(v) * S4 + l;
                const double u = hashUniform(cfg_.seed, kStreamLink4dSpread, key);
                if (cfg_.lattice_spread_back > 0.5f) { // a random voxel in a random slice nearer the senses
                    if (w == 0) {
                        spreadPos_[v * S4 + l] = UINT32_MAX; // none
                        continue;
                    }
                    const uint32_t g = std::min<uint32_t>(uint32_t(u * double(w)), w - 1);
                    const double p = hashUniform(cfg_.seed, kStreamLattice4d, key + (uint64_t(1) << 42));
                    spreadPos_[v * S4 + l] = uint32_t(size_t(g) * Vf_ + std::min(size_t(p * double(Vf_)), Vf_ - 1));
                    continue;
                }
                if (!local) {
                    spreadPos_[v * S4 + l] = uint32_t(std::min(size_t(u * double(V_)), V_ - 1));
                    continue;
                }
                // Local: a random place in a random one of the 4D cells around (own cell included).
                size_t t = v;
                for (uint64_t attempt = 0; t == v || t == SIZE_MAX; ++attempt) {
                    const double a = hashUniform(cfg_.seed, kStreamLink4dSpread, key * 64 + attempt + (uint64_t(1) << 40));
                    const double b = hashUniform(cfg_.seed, kStreamLattice4d, key * 64 + attempt + (uint64_t(1) << 41));
                    const uint32_t k = std::min<uint32_t>(uint32_t(a * 81.0), 80u); // 80 = own cell
                    const uint32_t inner = B_ * B_ * B_;
                    const uint32_t p = std::min<uint32_t>(uint32_t(b * double(inner)), inner - 1);
                    const uint32_t px = x - x % B_ + p % B_, py = y - y % B_ + (p / B_) % B_, pz = z - z % B_ + p / (B_ * B_);
                    if (k == 80) {
                        t = voxelIndex(w, px, py, pz);
                    } else {
                        const int8_t* o = lat4_.data() + 4 * k;
                        const int64_t nx = int64_t(px) + o[0] * int64_t(B_), ny = int64_t(py) + o[1] * int64_t(B_),
                                      nz = int64_t(pz) + o[2] * int64_t(B_), nw = int64_t(w) + o[3];
                        t = (nx < 0 || ny < 0 || nz < 0 || nw < 0 || nx >= N_ || ny >= N_ || nz >= N_ || nw >= int64_t(kFields))
                                ? SIZE_MAX
                                : voxelIndex(uint32_t(nw), uint32_t(nx), uint32_t(ny), uint32_t(nz));
                    }
                }
                spreadPos_[v * S4 + l] = uint32_t(t);
            }
        }
        return;
    }
    if (cfg_.spread_plastic > 0.0f && S4 > 0) {
        size_t blocks = 0;
        for (uint32_t f = 0; f < kFields; ++f) {
            size_t links = 0;
            for (uint32_t g = 0; g < f; ++g) links += spreadCount(g);
            spreadLinks_[f] = links;
            spreadBase_[f] = blocks;
            blocks += Vf_ * links;
        }
        WS_.assign(blocks * C3 * C3, 0.0f);
    }
    spreadPos_.assign(V_ * S4, 0);
    for (size_t v = 0; v < V_; ++v)
        for (uint32_t l = 0; l < S4; ++l) {
            const double u = hashUniform(cfg_.seed, kStreamLink4dSpread, uint64_t(v) * S4 + l);
            spreadPos_[v * S4 + l] = uint32_t(std::min(size_t(u * double(Vf_)), Vf_ - 1));
        }
}

void NeuralCellularMatrix::initSurfaces() {
    const size_t lines = cfg_.surfaceLines();
    sensoryQ_.resize(lines);
    motorQ_.resize(lines);
    if (cfg_.speak_ior > 0.0f) motorLineOf_.assign(Q_, -1), motorIOR_.assign(lines, 0.0f);
    innerQ_.resize(lines);
    sensoryDrive_.assign(lines, 0);
    motorDrive_.assign(lines, 0);

    // Surface line index = ((z * N + y) * S + sy) * S + sx over one face of a field.
    for (uint32_t z = 0; z < N_; ++z)
        for (uint32_t y = 0; y < N_; ++y)
            for (uint32_t cell = 0; cell < SS_; ++cell) {
                const size_t s = (size_t(z) * N_ + y) * SS_ + cell;
                const size_t vin = voxelIndex(uint32_t(Field::Input), 0, y, z);
                const size_t vout = voxelIndex(uint32_t(Field::Output), N_ - 1, y, z);
                sensoryQ_[s] = uint32_t(vin * SS_ + cell);
                motorQ_[s] = uint32_t(vout * SS_ + cell);
                if (cfg_.speak_ior > 0.0f) motorLineOf_[vout * SS_ + cell] = int32_t(s);
                const uint32_t fi = uint32_t(std::clamp(cfg_.inner_field, 0.0f, float(kFields - 1)) + 0.5f);
                innerQ_[s] = uint32_t(voxelIndex(fi, cfg_.inner_face > 0.5f ? N_ - 1 : 0, y, z) * SS_ + cell);
            }
}

void NeuralCellularMatrix::setSensoryInput(const std::vector<uint32_t>& active_lines) {
    std::fill(sensoryDrive_.begin(), sensoryDrive_.end(), uint8_t(0));
    for (uint32_t s : active_lines)
        if (s < sensoryDrive_.size()) sensoryDrive_[s] = 1;
    sensoryOn_ = true;
}

void NeuralCellularMatrix::clearSensoryInput() { sensoryOn_ = false; }

void NeuralCellularMatrix::clampMotor(const std::vector<uint32_t>& active_lines) {
    std::fill(motorDrive_.begin(), motorDrive_.end(), uint8_t(0));
    for (uint32_t s : active_lines)
        if (s < motorDrive_.size()) motorDrive_[s] = 1;
    motorOn_ = true;
}

void NeuralCellularMatrix::releaseMotor() { motorOn_ = false; }

void NeuralCellularMatrix::inhibitMotor(const std::vector<uint32_t>& active_lines, float amount) {
    if (motorIOR_.empty()) return;
    for (uint32_t s : active_lines)
        if (s < motorIOR_.size()) motorIOR_[s] += amount;
}

void NeuralCellularMatrix::clampMotorSheets(const std::vector<uint32_t>& active_lines) {
    motorSheetDrive_.assign(motorQ_.size(), uint8_t(0));
    for (uint32_t s : active_lines)
        if (s < motorSheetDrive_.size()) motorSheetDrive_[s] = 1;
    motorSheetOn_ = true;
}

void NeuralCellularMatrix::mouthDrive(std::vector<float>& drive, std::vector<float>& value, std::vector<float>* weight) const {
    drive.assign(motorQ_.size(), 0.0f);
    if (weight) weight->assign(motorQ_.size(), 0.0f);
    value.assign(motorQ_.size(), 0.0f);
    for (size_t s = 0; s < motorQ_.size(); ++s) {
        const size_t q = motorQ_[s], v = q / SS_, cell = q % SS_;
        const float* cv = s2_.cur.data() + q * C2;
        float acc[C2] = {};
        if (!innerLearned_.empty()) {
            const LinkStore::View vw = inner_.view(v, uint32_t(cell));
            if (vw.n) innerDownAdd(vw, s3_.cur.data() + v * C3, acc, 1.0f);
            if (weight && vw.n) { // the cell's total learned downward strength (strongest channel)
                float w1[C2] = {}, ones[C3];
                for (uint32_t c = 0; c < C3; ++c) ones[c] = 1.0f;
                innerDownAdd(vw, ones, w1, 1.0f);
                for (uint32_t b = 0; b < C2; ++b) (*weight)[s] = std::max((*weight)[s], w1[b]);
            }
        }
        for (uint32_t b = 0; b < C2; ++b) drive[s] = std::max(drive[s], acc[b]), value[s] = std::max(value[s], cv[b]);
    }
}

std::vector<uint32_t> NeuralCellularMatrix::readMotorSheets() const {
    std::vector<uint32_t> active;
    const float level = cfg_.level2.active_level;
    for (size_t s = 0; s < motorQ_.size(); ++s) {
        const float* cell = s2_.cur.data() + size_t(motorQ_[s]) * C2;
        float best = 0.0f;
        for (uint32_t c = 0; c < C2; ++c) best = std::max(best, cell[c]);
        if (best >= level) active.push_back(uint32_t(s));
    }
    return active;
}

void NeuralCellularMatrix::clampInnerSheets(const std::vector<uint32_t>& active_lines) {
    innerSheetDrive_.assign(innerQ_.size(), uint8_t(0));
    for (uint32_t s : active_lines)
        if (s < innerSheetDrive_.size()) innerSheetDrive_[s] = 1;
    innerSheetOn_ = true;
}

void NeuralCellularMatrix::setInnerLines(const std::vector<uint32_t>& active_lines) {
    innerLineDrive_.assign(innerQ_.size(), uint8_t(0));
    for (uint32_t s : active_lines)
        if (s < innerLineDrive_.size()) innerLineDrive_[s] = 1;
    innerLineOn_ = true;
}

std::vector<uint32_t> NeuralCellularMatrix::readInnerSheets() const {
    std::vector<uint32_t> active;
    const float level = cfg_.level2.active_level;
    for (size_t s = 0; s < innerQ_.size(); ++s) {
        const float* cell = s2_.cur.data() + size_t(innerQ_[s]) * C2;
        float best = 0.0f;
        for (uint32_t c = 0; c < C2; ++c) best = std::max(best, cell[c]);
        if (best >= level) active.push_back(uint32_t(s));
    }
    return active;
}

std::vector<uint32_t> NeuralCellularMatrix::readMotorExit() const {
    std::vector<uint32_t> active;
    const float level = cfg_.level1.active_level;
    for (size_t s = 0; s < motorQ_.size(); ++s) {
        const float* cell = s1_.cur.data() + (size_t(motorQ_[s]) * L_ + (L_ - 1)) * C1;
        float sum = 0.0f;
        for (uint32_t c = 0; c < C1; ++c) sum += cell[c];
        if (sum / float(C1) >= level) active.push_back(uint32_t(s));
    }
    return active;
}

void NeuralCellularMatrix::applySurfaceClamps() {
    if (sensoryOn_) {
        for (size_t s = 0; s < sensoryQ_.size(); ++s) {
            float* entry = s1_.next.data() + size_t(sensoryQ_[s]) * L_ * C1; // position 0
            const float v = sensoryDrive_[s] ? 1.0f : 0.0f;
            for (uint32_t c = 0; c < C1; ++c) entry[c] = v;
            const size_t q = sensoryQ_[s];
            lineQuietNext_[q] = isSilent(s1_.next.data() + q * L_ * C1, size_t(L_) * C1);
        }
    }
    if (innerLineOn_) { // inner sense, entering like the ear
        for (size_t s = 0; s < innerQ_.size(); ++s) {
            float* entry = s1_.next.data() + size_t(innerQ_[s]) * L_ * C1; // position 0
            const float v = innerLineDrive_[s] ? 1.0f : 0.0f;
            for (uint32_t c = 0; c < C1; ++c) entry[c] = v;
            const size_t q = innerQ_[s];
            lineQuietNext_[q] = isSilent(s1_.next.data() + q * L_ * C1, size_t(L_) * C1);
        }
    }
    if (motorOn_) {
        for (size_t s = 0; s < motorQ_.size(); ++s) {
            float* exitCell = s1_.next.data() + (size_t(motorQ_[s]) * L_ + (L_ - 1)) * C1;
            const float v = motorDrive_[s] ? 1.0f : 0.0f;
            for (uint32_t c = 0; c < C1; ++c) exitCell[c] = v;
            const size_t q = motorQ_[s];
            lineQuietNext_[q] = isSilent(s1_.next.data() + q * L_ * C1, size_t(L_) * C1);
        }
    }
}

// 1D level: every line carries its sequence one cell per tick toward the exit,
// driven from above by its parent sheet cell (spec Sections 2B, 6B).
void NeuralCellularMatrix::step1D() {
    ScopeTimer timer_(time1D);
    const float* s1 = s1_.cur.data();
    const float* s2 = s2_.cur.data();
    float* out = s1_.next.data();
    float* theta = s1_.theta.data();
    const float gd = cfg_.downward_gain;
    const LevelParams lp = cfg_.level1;
    const float target = cfg_.target_activity;
    const uint32_t L = L_;

    const int64_t lines = int64_t(Q_);
#pragma omp parallel for schedule(dynamic, 256)
    for (int64_t qi = 0; qi < lines; ++qi) {
        const size_t q = size_t(qi);
        const float* parent = s2 + q * C2;
        const float* line = s1 + q * L * C1;
        float* lineOut = out + q * L * C1;
        // A silent line under a silent parent stays silent: skip the arithmetic. Quiet flags
        // (kept per buffer) let such lines be skipped without reading them, and without
        // rewriting zeros that are already there; results are identical.
        if (lineQuietCur_[q] && isSilent(parent, C2)) {
            if (!lineQuietNext_[q]) {
                std::fill(lineOut, lineOut + size_t(L) * C1, 0.0f);
                lineQuietNext_[q] = 1;
            }
            if (lp.homeostasis_rate > 0.0f)
                for (uint32_t k = 0; k < L; ++k) adaptThreshold(theta[q * L + k], 0.0f, lp, target);
            continue;
        }
        for (uint32_t k = 0; k < L; ++k) {
            float in[C1] = {};
            for (int o = -1; o <= 1; ++o) {
                const int kk = int(k) + o;
                if (kk < 0 || kk >= int(L)) continue;
                matvecAdd(W1_.data() + size_t(o + 1) * C1 * C1, line + size_t(kk) * C1, in, C1, C1, 1.0f);
            }
            // The parent writes into the entry cell only; the carry moves what entered
            // along the line, so each line holds the last L entries in order.
            if (k == 0) matvecAdd(D1_.data(), parent, in, C1, C2, gd);
            if (mt1_.on()) mt1_.addPush(q * L + k, in, cfg_.mt_decay);
            finishCell<C1>(in, lineOut + size_t(k) * C1, theta[q * L + k], lp, target);
        }
        lineQuietNext_[q] = isSilent(lineOut, size_t(L) * C1);
    }

    applySurfaceClamps();
    if (!motorIOR_.empty()) { // speak_ior: the held-back letters recover over speak_ior_tau ticks
        const float keep = 1.0f - 1.0f / std::max(1.0f, cfg_.speak_ior_tau);
        for (float& x : motorIOR_) x *= keep;
    }
    s1_.swap();
    lineQuietCur_.swap(lineQuietNext_);
    if (mt1_.on()) { // microtubules of the line cells, on the 1D clock
        mtActive_.clear();
        const float* s = s1_.cur.data();
        for (size_t q = 0; q < Q_; ++q)
            if (!lineQuietCur_[q])
                for (uint32_t k = 0; k < L_; ++k)
                    if (!isSilent(s + (q * L_ + k) * C1, C1)) mtActive_.push_back(uint32_t(q * L_ + k));
        mt1_.step(s, mtActive_, mtParams());
    }
}

// 2D level: lateral interaction within each sheet, a summary from each cell's own
// 1D line, drive from the parent voxel, and the voxel's learned modulation.
void NeuralCellularMatrix::step2D() {
    ScopeTimer timer_(time2D);
    // Divisive fatigue in the sheets (fatigue_divisive2): a tired cell fires more slowly instead
    // of being silenced, so a steady input is never switched off. Otherwise fatigue raises the
    // firing threshold (subtractive).
    const bool divisiveFatigue = cfg_.fatigue_divisive2 > 0.5f;
    const float* s1 = s1_.cur.data();
    const float* s2 = s2_.cur.data();
    const float* s3 = s3_.cur.data();
    float* out = s2_.next.data();
    float* theta = s2_.theta.data();
    const float gd = cfg_.downward_gain;
    const LevelParams lp = cfg_.level2;
    const float rec2 = 1.0f - std::clamp(cfg_.learning.encoding_suppression, 0.0f, 1.0f) * std::clamp(modulator_, 0.0f, 1.0f);
    const float target = cfg_.target_activity;
    const float inh = -cfg_.inhibitory_strength;
    const uint32_t S = S_, L = L_;
    const size_t SS = SS_;

    // Event-driven skipping of whole sheets: a sheet that is silent, whose lines are all
    // quiet and whose parent voxel is silent receives no input at all, so every cell's drive
    // and output are exactly 0; only its threshold and fatigue drift, updated in pass 2.
    const int64_t voxels = int64_t(V_);
#pragma omp parallel for schedule(static)
    for (int64_t vi = 0; vi < voxels; ++vi) {
        const size_t v = size_t(vi);
        bool quiet = sheetQuietCur_[v] && isSilent(s3 + v * C3, C3);
        for (size_t c = 0; quiet && c < SS; ++c) quiet = lineQuietCur_[v * SS + c] != 0;
        if (quiet && cfg_.sheet_continuous > 0.5f) { // the sheets around feed its edges
            const int x = int(v % N_), y = int((v / N_) % N_);
            const size_t rest = v / (size_t(N_) * N_);
            for (int dy = -1; quiet && dy <= 1; ++dy)
                for (int dx = -1; quiet && dx <= 1; ++dx) {
                    const int nx = x + dx, ny = y + dy;
                    if ((dx == 0 && dy == 0) || nx < 0 || ny < 0 || nx >= int(N_) || ny >= int(N_)) continue;
                    quiet = sheetQuietCur_[(rest * N_ + size_t(ny)) * N_ + size_t(nx)] != 0;
                }
        }
        sheetSkip_[v] = quiet ? 1 : 0;
    }

    const int64_t cells = int64_t(Q_);
#pragma omp parallel for schedule(dynamic, 256)
    for (int64_t qi = 0; qi < cells; ++qi) {
        const size_t q = size_t(qi);
        const size_t v = q / SS;
        if (sheetSkip_[v]) {
            if (!sheetQuietNext_[v]) std::fill(out + q * C2, out + (q + 1) * C2, 0.0f);
            drive2_[q] = 0.0f;
            continue;
        }
        const size_t cell = q % SS;
        const int sy = int(cell / S), sx = int(cell % S);

        float in[C2] = {};
        (void)sy, (void)sx;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                const size_t qn = (dy == 0 && dx == 0) ? q : sheetNeighbour(q, dy, dx);
                if (qn == SIZE_MAX) continue;
                const uint32_t o = uint32_t((dy + 1) * 3 + (dx + 1));
                if (isSilent(s2 + qn * C2, C2)) continue; // silent sources contribute nothing
                // Self-persistence is not a synapse; lateral inputs carry the sender's sign.
                const float sign = (o == 4 || !inhib2_[qn]) ? 1.0f : inh;
                matvecAdd(W2_.data() + size_t(o) * C2 * C2, s2 + qn * C2, in, C2, C2, sign);
                // Learned part (sheet_learn): excitatory neighbours only, muted while encoding.
                if (!L2_.empty() && o != 4 && !inhib2_[qn])
                    matvecAdd(L2_.data() + (q * 8 + (o < 4 ? o : o - 1)) * C2 * C2, s2 + qn * C2, in, C2, C2, rec2);
            }
        // Sheet modulation (spec Section 2C): the voxel's learned C2 x C2 map of its sheet cells' state.
        if (!isSilent(s2 + q * C2, C2)) matvecAdd(M2_.data() + v * C2 * C2, s2 + q * C2, in, C2, C2, 1.0f);
        // Upward summary from the cell's own line: each active line cell through its position
        // weight, weighted by recency (line_recency), scaled by line_upward_gain.
        {
            float up[C2] = {};
            bool anyActive = false;
            // A quiet line contributes nothing: its flag spares reading it.
            for (uint32_t k = 0; k < (lineQuietCur_[q] ? 0u : L); ++k) {
                const float* cell = s1 + (q * L + k) * C1;
                bool active = false;
                for (uint32_t c = 0; c < C1; ++c) active = active || cell[c] != 0.0f;
                if (!active) continue;
                anyActive = true;
                matvecAdd(U1_.data() + size_t(k) * C2 * C1, cell, up, C2, C1, lineWeight_[k]);
            }
            if (anyActive)
                for (uint32_t c = 0; c < C2; ++c) in[c] += cfg_.line_upward_gain * up[c];
        }
        float before = 0.0f;
        if (!parentShare2_.empty())
            for (uint32_t c = 0; c < C2; ++c) before += std::max(0.0f, in[c]);
        if (!isSilent(s3 + v * C3, C3)) {
            matvecAdd(D2_.data() + cell * C2 * C3, s3 + v * C3, in, C2, C3, gd);
            if (innerDown_) // learned downward path (muted while encoding when inner_rules is on)
                if (const LinkStore::View ch = inner_.view(v, uint32_t(q - v * SS)); ch.n) // not yet learned: adds nothing
                    innerDownAdd(ch, s3 + v * C3, in, gd * cfg_.learning.inner_down * (cfg_.inner_rules > 0.5f ? rec2 : 1.0f));
        }
        if (!parentShare2_.empty()) { // how much of this cell's drive its own voxel gave it
            float after = 0.0f;
            for (uint32_t c = 0; c < C2; ++c) after += std::max(0.0f, in[c]);
            parentShare2_[q] = after > 0.0f ? std::clamp((after - before) / after, 0.0f, 1.0f) : 0.0f;
        }

        if (!motorIOR_.empty() && motorLineOf_[q] >= 0) { // speak_ior: a letter just said is held back
            const float k = motorIOR_[size_t(motorLineOf_[q])];
            if (k > 0.0f)
                for (uint32_t c = 0; c < C2; ++c) in[c] -= k;
        }
        if (mt2_.on()) mt2_.addPush(q, in, cfg_.mt_decay);
        drive2_[q] = activateCell<C2>(in, out + q * C2,
                                      theta[q] + (divisiveFatigue ? 0.0f : lp.fatigue_gain * fatigue2_[q]),
                                      cfg_.channel_winners2);
    }

    // Pass 2: local competition within each sheet (3 x 3 neighbourhood), then homeostasis.
    const float* drive = drive2_.data();
#pragma omp parallel for schedule(dynamic, 256)
    for (int64_t qi = 0; qi < cells; ++qi) {
        const size_t q = size_t(qi);
        const size_t v = q / SS;
        if (sheetSkip_[v]) { // exactly what the full path gives a cell with no drive
            adaptThreshold(theta[q], homeoAvg(homeo2_, q, 0.0f), lp, target);
            fatigue2_[q] += (0.0f - fatigue2_[q]) / std::max(1.0f, lp.fatigue_tau);
            continue;
        }
        const size_t cell = q % SS;
        const int sy = int(cell / S), sx = int(cell % S);
        size_t rivals[8];
        uint32_t n = 0;
        (void)sy, (void)sx;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                if (dy == 0 && dx == 0) continue;
                const size_t qn = sheetNeighbour(q, dy, dx);
                if (qn != SIZE_MAX) rivals[n++] = qn;
            }
        float final = competeCell<C2>(out + q * C2, drive[q], q, rivals, n, drive, cfg_.winners2, cfg_.fire_threshold2,
                                         cfg_.fire_gain2);
        if (divisiveFatigue && final > 0.0f) final = scaleCell<C2>(out + q * C2, 1.0f / (1.0f + lp.fatigue_gain * fatigue2_[q]));
        adaptThreshold(theta[q], homeoAvg(homeo2_, q, final), lp, target);
        // Fatigue follows the activity of the channels that fire (the mean over all channels
        // understates it by C / channel_winners, so fatigue could never build up).
        const float firing2 = final * float(C2) / float(std::clamp<uint32_t>(cfg_.channel_winners2, 1, C2));
        fatigue2_[q] += (firing2 - fatigue2_[q]) / std::max(1.0f, lp.fatigue_tau);
    }
#pragma omp parallel for schedule(static)
    for (int64_t vi = 0; vi < voxels; ++vi) {
        const size_t v = size_t(vi);
        sheetQuietNext_[v] = sheetSkip_[v] ? 1 : (isSilent(out + v * SS * C2, SS * C2) ? 1 : 0);
    }
    if (motorSheetOn_) { // imitation: the mouth's sheet cells show the letter being heard
        for (size_t s = 0; s < motorQ_.size(); ++s) {
            float* cell = out + size_t(motorQ_[s]) * C2;
            const float v = motorSheetDrive_[s] ? 1.0f : 0.0f;
            if (cfg_.speak_soft > 0.5f && v == 0.0f) continue; // soft: only switch on, never off
            for (uint32_t c = 0; c < C2; ++c) cell[c] = v;
            if (v > 0.0f) sheetQuietNext_[motorQ_[s] / SS] = 0;
        }
    }
    if (innerSheetOn_) { // inner sense: the inner face's sheet cells show the brain's own state
        for (size_t s = 0; s < innerQ_.size(); ++s) {
            float* cell = out + size_t(innerQ_[s]) * C2;
            const float v = innerSheetDrive_[s] ? 1.0f : 0.0f;
            for (uint32_t c = 0; c < C2; ++c) cell[c] = v;
            if (v > 0.0f) sheetQuietNext_[innerQ_[s] / SS] = 0;
        }
    }
    s2_.swap();
    sheetQuietCur_.swap(sheetQuietNext_);
    if (mt2_.on()) { // microtubules of the sheet cells, on the 2D clock
        mtActive_.clear();
        const float* s = s2_.cur.data();
        for (size_t v = 0; v < V_; ++v)
            if (!sheetQuietCur_[v])
                for (size_t c = 0; c < SS_; ++c)
                    if (!isSilent(s + (v * SS_ + c) * C2, C2)) mtActive_.push_back(uint32_t(v * SS_ + c));
        mt2_.step(s, mtActive_, mtParams());
    }
}

// 3D level: learned neighbourhood, long-range links, the 4D link to the other
// three fields, and a summary from each voxel's own 2D sheet.
void NeuralCellularMatrix::step3D() {
    ScopeTimer timer_(time3D);
    ++steps3D_;
    // Fatigue raises a voxel's firing threshold (it ends activity that outlasts its input).
    const float* s2 = s2_.cur.data();
    const float* s3 = s3_.cur.data();
    float* out = s3_.next.data();
    float* theta = s3_.theta.data();
    const float gu = cfg_.upward_gain;
    const LevelParams lp = cfg_.level3;
    const float target = cfg_.target_activity;
    const float inh = -cfg_.inhibitory_strength;
    const float avgTau = std::max(1.0f, cfg_.learning.average_tau);
    const float orderTau = cfg_.learning.order_tau > 0.0f ? std::max(1.0f, cfg_.learning.order_tau) : 0.0f;
    // Learned excitatory connections transmit less in encoding mode (high modulator).
    const float rec = 1.0f - std::clamp(cfg_.learning.encoding_suppression, 0.0f, 1.0f) *
                                 std::clamp(modulator_, 0.0f, 1.0f);
    // The learned part of the 4D link is an association too; its scaffold is the input path.
    const float rec4 = 1.0f - std::clamp(cfg_.learning.encoding_suppression_4d, 0.0f, 1.0f) *
                                  std::clamp(modulator_, 0.0f, 1.0f);
    const bool split4 = !hold4Out_.empty();
    const float rec4o = split4 ? 1.0f - std::clamp(cfg_.learning.encoding_suppression_4d_out, 0.0f, 1.0f) *
                                            std::clamp(modulator_, 0.0f, 1.0f)
                               : rec4;
    const StartingRule& r = cfg_.rule;
    const uint32_t N = N_;
    const uint32_t K = cfg_.long_range_links;
    const size_t SS = SS_;
    if (!ctx3_.empty()) { // a pause ends what is held: input after a pause starts with no held clues
        if (sensoryOn_) {
            if (cfg_.learning.context_reset > 0.0f && quietSteps_ >= uint32_t(cfg_.learning.context_reset)) {
                std::fill(ctx3_.begin(), ctx3_.end(), 0.0f);
                std::fill(hold4Ctx_.begin(), hold4Ctx_.end(), 0.0f);
            }
            quietSteps_ = 0;
        } else {
            ++quietSteps_;
        }
    }

    const int64_t voxels = int64_t(V_);
    // Front-to-back sweep (field_sweep): one field at a time, earlier fields' new states feed
    // the later ones within the same step. Otherwise one pass over all fields.
    // Pharmakon: lattice_sweep = the w-slices update in order (the input enters at w = 0), each
    // reading the new state of the slices before it; otherwise all cells at once.
    const bool sweep = lattice_ ? cfg_.lattice_sweep > 0.5f : cfg_.field_sweep > 0.5f;
    const bool fourDNow = lattice_ && (tick4_ || cfg_.lattice_hold < 0.5f);
    const float* drive = drive3_.data();
    const float traceFloor = std::max(0.0f, cfg_.learning.trace_floor);
    // Loop guard: what source u sends through learned links is its firing x its resource.
    const float* res = linkRes_.empty() ? nullptr : linkRes_.data();
    auto spent = [res](size_t u, const float* src, float* buf) -> const float* {
        if (!res) return src;
        for (uint32_t c = 0; c < C3; ++c) buf[c] = src[c] * res[u * C3 + c];
        return buf;
    };
    const int R = int(std::min<uint32_t>(cfg_.inhibition_radius3, 3));
    // Pharmakon: on a 4D step, every voxel gathers its 80 counterparts in the neighbouring 4D
    // cells (content to content); the drive is held until the next 4D step.
    for (uint32_t fs = 0; fs < (sweep ? kFields : 1u); ++fs) {
    const int64_t vBegin = sweep ? int64_t(fs) * int64_t(Vf_) : 0;
    const int64_t vEnd = sweep ? int64_t(fs + 1) * int64_t(Vf_) : voxels;
    if (fourDNow) {
        const uint32_t KH = hBlocks_;
        // Predictive coding / vigilance: the predictions as they stand (the loop below rewrites them).
        const bool pcOn = !pred4_.empty();
        if (pcOn) std::copy(hold4Learned_.begin(), hold4Learned_.end(), pred4_.begin());
        const float pcK = std::clamp(cfg_.learning.pc_error, 0.0f, 1.0f);
        // Predictions on the brain's own scale: a typical prediction (the mean over voxels that
        // have one of their strongest predicted channel) counts as 1 x pc_gain.
        float pcG = 0.0f;
        if (pcOn && pcK > 0.0f) {
            double sum = 0.0;
            size_t n = 0;
            for (size_t u = 0; u < V_; ++u) {
                float m = 0.0f;
                for (uint32_t c = 0; c < C3; ++c) m = std::max(m, pred4_[u * C3 + c]);
                if (m > 0.0f) sum += m, ++n;
            }
            pcG = n && sum > 0.0 ? std::max(0.0f, cfg_.learning.pc_gain) * float(double(n) / sum) : 0.0f;
        }
        const bool artOn = !mismatch3_.empty() && sensoryOn_;
        double pSent = 0.0, pPred = 0.0, pResets = 0.0;
#pragma omp parallel for schedule(dynamic, 256) reduction(+ : pSent, pPred, pResets)
        for (int64_t vi = vBegin; vi < vEnd; ++vi) {
            const size_t v = size_t(vi);
            const uint32_t x = uint32_t(v % N), y = uint32_t((v / N) % N), z = uint32_t((v / (size_t(N) * N)) % N);
            const uint32_t w = uint32_t(v / Vf_);
            float fx[C3] = {}, lx[C3] = {}, ox[C3] = {};
            float pexc = 0.0f, pinh = 0.0f;
            float misSum = 0.0f;
            uint32_t misN = 0;
            for (uint32_t k = 0; k < KH; ++k) {
                const size_t vg = lattice4Partner(x, y, z, w, k);
                if (vg == SIZE_MAX) continue;
                if (inhib3_[vg] && cfg_.lattice_exc_only > 0.5f) continue; // inhibition stays local
                const float* src = (sweep && vg / Vf_ < w ? out : s3) + vg * C3; // sweep: earlier slices' new state
                if (isSilent(src, C3)) continue;
                float errBuf[C3];
                if (vg / Vf_ < w && !inhib3_[vg]) { // from the slice nearer the senses
                    if (artOn && mismatch3_[vg] >= 0.0f) misSum += mismatch3_[vg], ++misN; // only partners that had an expectation
                    if (pcG > 0.0f) { // send inward only what was not predicted
                        const float* pr = pred4_.data() + vg * C3;
                        for (uint32_t c = 0; c < C3; ++c) {
                            const float p = std::min(1.0f, pcG * std::max(0.0f, pr[c]));
                            errBuf[c] = std::max(0.0f, src[c] - pcK * p);
                            pSent += src[c], pPred += src[c] - errBuf[c];
                        }
                        src = errBuf;
                        if (isSilent(src, C3)) continue;
                    }
                }
                if (probe_) {
                    float s = 0.0f;
                    for (uint32_t c = 0; c < C3; ++c) s += src[c];
                    if (inhib3_[vg]) pinh += -inh * r.lattice_link * latScale_[k] * s;
                    else pexc += r.lattice_link * latScale_[k] * s;
                }
                if (inhib3_[vg]) {
                    addScaled(src, fx, C3, inh * r.lattice_link * latScale_[k]);
                } else {
                    addScaled(src, fx, C3, r.lattice_link * latScale_[k]);
                    float* to = split4 && vg / Vf_ < w ? ox : lx; // outward: from the slice nearer the senses
                    { // an empty block adds nothing
                        float sb[C3];
                        addLinks(links_.view(v, h4B_ + k), spent(vg, src, sb), to, latDir_[k]);
                    }
                }
            }
            if (cfg_.lattice_edge_norm > 0.5f) { // edge cells: scale to the full or the average set of links
                float have = 0.0f, all = 0.0f;
                for (uint32_t k = 0; k < KH; ++k) {
                    all += latScale_[k];
                    if (lattice4Partner(x, y, z, w, k) != SIZE_MAX) have += latScale_[k];
                }
                const float ref = cfg_.lattice_edge_norm > 1.5f ? latAvgHave_ : all;
                const float f = have > 0.0f ? ref / have : 1.0f;
                for (uint32_t c = 0; c < C3; ++c) fx[c] *= f, lx[c] *= f, ox[c] *= f;
            }
            std::copy(fx, fx + C3, hold4Fixed_.data() + v * C3);
            std::copy(lx, lx + C3, hold4Learned_.data() + v * C3);
            // Vigilance: a firing voxel whose partners below report a wrong expectation is reset.
            if (artOn && misN && misSum / float(misN) > cfg_.learning.art_vigilance && !isSilent(s3 + v * C3, C3) &&
                reset3_[v] <= 0.0f) {
                reset3_[v] = std::max(1.0f, cfg_.learning.art_reset);
                pResets += 1.0;
            }
            if (split4) std::copy(ox, ox + C3, hold4Out_.data() + v * C3);
            if (!ctx3_.empty()) { // held clues reach through the same learned 4D links
                float cx[C3] = {};
                for (uint32_t k = 0; k < KH; ++k) {
                    const size_t vg = lattice4Partner(x, y, z, w, k);
                    if (vg == SIZE_MAX || inhib3_[vg]) continue;
                    const float* cs = ctx3_.data() + vg * C3;
                    if (isFaint(cs)) continue;
                    addLinks(links_.view(v, h4B_ + k), cs, cx, latDir_[k]);
                }
                std::copy(cx, cx + C3, hold4Ctx_.data() + v * C3);
            }
            if (probe_) probeExc_[v] = pexc, probeInh_[v] = pinh;
        }
        if (sensoryOn_) theory_.sent += pSent, theory_.predicted += pPred;
        theory_.resets += pResets;
    }
#pragma omp parallel for schedule(dynamic, 256)
    for (int64_t vi = vBegin; vi < vEnd; ++vi) {
        const size_t v = size_t(vi);
        const uint32_t x = uint32_t(v % N);
        const uint32_t y = uint32_t((v / N) % N);
        const uint32_t z = uint32_t((v / (size_t(N) * N)) % N);
        const uint32_t f = uint32_t(v / Vf_);

        float in[C3] = {};
        float pl[C3] = {};  // learned recurrent part of the input (within the field)
        float pl4[C3] = {}; // learned part of the 4D link (between fields)
        auto sumIn = [&]() {
            float t = 0.0f;
            for (uint32_t c = 0; c < C3; ++c) t += in[c];
            return t;
        };
        // Gain control scales incoming signals only (per field).
        const float afferentGain = lattice_ ? cellGain_[gainOf(v)] : fieldGain_[f];
        // Acetylcholine (ach): each area sets its own level from how new its input is (what its learned
        // links did not predict, last 3D step). Where it is high (new): the learned loops (own echo, links
        // back and around) are turned down, the incoming signal is boosted and tiring is eased - the area
        // takes in and learns. Where it is low (familiar): the loops are fully on - recall and completion.
        // Without ach the brain-wide mode (modulator_) does this, set by the lesson or the cue.
        const float achV = achArea_.empty() ? std::clamp(modulator_, 0.0f, 1.0f) : achArea_[lattice_ ? cell4Of(v) : v / Vf_];
        const float recL = achArea_.empty() ? rec : 1.0f - std::clamp(cfg_.learning.encoding_suppression, 0.0f, 1.0f) * achV;
        const float rec4L = achArea_.empty() ? rec4 : 1.0f - std::clamp(cfg_.learning.encoding_suppression_4d, 0.0f, 1.0f) * achV;
        const float rec4oL = achArea_.empty() ? rec4o
                           : split4 ? 1.0f - std::clamp(cfg_.learning.encoding_suppression_4d_out, 0.0f, 1.0f) * achV : rec4L;
        const float achBoost = achArea_.empty() ? 1.0f : 1.0f + cfg_.ach_boost * achV;
        const float achTire = achArea_.empty() ? 1.0f : 1.0f - std::clamp(cfg_.ach_tire, 0.0f, 1.0f) * achV;
        for (int dz = -1; dz <= 1; ++dz)
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    const int nx = int(x) + dx, ny = int(y) + dy, nz = int(z) + dz;
                    if (nx < 0 || ny < 0 || nz < 0 || nx >= int(N) || ny >= int(N) || nz >= int(N)) continue;
                    const size_t vn = voxelIndex(f, uint32_t(nx), uint32_t(ny), uint32_t(nz));
                    const uint32_t o = uint32_t((dz + 1) * 9 + (dy + 1) * 3 + (dx + 1));
                    const float* src = s3 + vn * C3;
                    if (isSilent(src, C3)) continue; // silent sources contribute nothing
                    if (o == 13) {
                        addScaled(src, in, C3, r.voxel_self); // self-persistence: fixed
                    } else if (inhib3_[vn]) {
                        addScaled(src, in, C3, inh * r.voxel_neighbour); // inhibitory: fixed scaffold only
                    } else {
                        addScaled(src, in, C3, r.voxel_neighbour);                 // scaffold
                        float sb[C3];
                        addLinks(links_.view(v, o), spent(vn, src, sb), pl, recL); // plastic memory part
                    }
                }

        const float cLocal = sumIn();
        for (uint32_t l = 0; l < K; ++l) {
            const size_t t = lrTarget_[v * K + l];
            const float* src = s3 + t * C3;
            if (isSilent(src, C3)) continue;
            // Learned competition between memories: an active partner of a different memory inhibits.
            if (!asmInh_.empty() && asmInh_[v * K + l] > 0.0f) {
                float strongest = 0.0f;
                for (uint32_t c = 0; c < C3; ++c) strongest = std::max(strongest, src[c]);
                const float inhibit = asmInh_[v * K + l] * strongest * recL;
                for (uint32_t c = 0; c < C3; ++c) in[c] -= inhibit;
            }
            if (inhib3_[t]) {
                addScaled(src, in, C3, inh * r.long_range);
            } else {
                addScaled(src, in, C3, r.long_range);
                float sb[C3];
                addLinks(links_.view(v, longB_ + l), spent(t, src, sb), pl, recL);
            }
        }

        const float cLong = sumIn();
        // Held clues: the same learned links, driven by each source's slow trace (a few words back).
        float plc[C3] = {};
        if (!ctx3_.empty()) {
            for (int dz = -1; dz <= 1; ++dz)
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = int(x) + dx, ny = int(y) + dy, nz = int(z) + dz;
                        if (nx < 0 || ny < 0 || nz < 0 || nx >= int(N) || ny >= int(N) || nz >= int(N)) continue;
                        const uint32_t o = uint32_t((dz + 1) * 9 + (dy + 1) * 3 + (dx + 1));
                        const size_t vn = voxelIndex(f, uint32_t(nx), uint32_t(ny), uint32_t(nz));
                        if (o == 13 || inhib3_[vn]) continue;
                        const float* cs = ctx3_.data() + vn * C3;
                        if (isFaint(cs)) continue;
                        addLinks(links_.view(v, o), cs, plc, recL);
                    }
            for (uint32_t l = 0; l < K; ++l) {
                const size_t t = lrTarget_[v * K + l];
                if (inhib3_[t]) continue;
                const float* cs = ctx3_.data() + t * C3;
                if (isFaint(cs)) continue;
                addLinks(links_.view(v, longB_ + l), cs, plc, recL);
            }
        }
        // The 4D link is the path input takes between fields, so encoding mode does not
        // suppress it: acetylcholine turns down a region's internal loops, not its input.
        if (lattice_) {
            const float* hf = hold4Fixed_.data() + v * C3;
            const float* hl = hold4Learned_.data() + v * C3;
            for (uint32_t c = 0; c < C3; ++c) {
                in[c] += afferentGain * achBoost * hf[c];
                pl4[c] += afferentGain * rec4L * hl[c];
            }
            if (split4) {
                const float* ho = hold4Out_.data() + v * C3;
                for (uint32_t c = 0; c < C3; ++c) pl4[c] += afferentGain * rec4oL * ho[c];
            }
        }
        uint32_t gi = 0;
        for (uint32_t g = 0; g < (lattice_ ? 0u : kFields); ++g) {
            if (g == f) continue;
            const size_t vg = voxelIndex(g, x, y, z);
            const float* src = (sweep && g < f ? out : s3) + vg * C3; // sweep: earlier fields' new state
            if (isSilent(src, C3)) {
                ++gi;
                continue;
            }
            const uint32_t S4 = spreadK_;
            const float spreadShare = (g < f && S4 > 0) ? std::clamp(r.link4d_spread_share, 0.0f, 1.0f) : 0.0f;
            const float link = g < f ? r.link4d * (1.0f - spreadShare) : r.link4d_backward; // feedforward vs feedback
            // The learned part keeps the same asymmetry: feedback transmits at the
            // backward/forward ratio, or learned feedback would rebuild the loops.
            const float plasticScale =
                g < f ? 1.0f : (r.link4d > 0.0f ? std::min(1.0f, r.link4d_backward / r.link4d) : 0.0f);
            // Gain control boosts feedforward input only. Feedback from later fields is never
            // amplified: the fields also form loops through the 4D link, and amplifying the
            // feedback side made them sustain each other.
            const float gain = g < f ? afferentGain : 1.0f;
            if (inhib3_[vg]) {
                addScaled(src, in, C3, gain * inh * link);
            } else {
                addScaled(src, in, C3, gain * link);
                float sb[C3];
                addLinks(links_.view(v, h4B_ + gi), spent(vg, src, sb), pl4, gain * plasticScale * rec4L);
            }
            ++gi;
        }
        const float c4D = sumIn();
        // Input-field depth: interior voxels hear random voxels of the sensory face (feedforward).
        // Pharmakon: the senses' face of the 4D lattice is the whole w = 0 slice (a 3D face of the
        // 4D lattice); the sensory input spreads over it the same way (wordoverlap: without this
        // spread words overlap 0.13-0.14 instead of 0.09, in Prime too).
        if (f == 0 && x > 0 && cfg_.input_depth_spread > 0) {
            const uint32_t KD = cfg_.input_depth_spread;
            const float each = r.input_depth_gain;
            for (uint32_t l = 0; l < KD; ++l) {
                const uint32_t yz = inputDepthPos_[v * KD + l];
                const size_t vs = voxelIndex(0, 0, yz % N, yz / N);
                const float* src = s3 + vs * C3;
                if (isSilent(src, C3)) continue;
                addScaled(src, in, C3, inhib3_[vs] ? inh * each : each);
            }
        }
        const float cDepth = sumIn();
        // Pattern-separating feedforward sources (scaffold only), from every earlier field.
        if (spreadK_ > 0 && (f > 0 || lattice_)) {
            const uint32_t S4 = spreadK_;
            // Weight per source is set by the reference count, so the expected drive (active
            // sources x weight) is the same at every size when the count is scaled.
            const float each = afferentGain * r.link4d * std::clamp(r.link4d_spread_share, 0.0f, 1.0f) *
                               r.link4d_spread_gain / float(std::max<uint32_t>(1, cfg_.link4d_spread));
            if (lattice_)
                for (uint32_t l = 0; l < S4; ++l) {
                    const size_t vs = spreadPos_[v * S4 + l];
                    if (vs >= V_) continue; // no source
                    const float* src = (sweep && vs / Vf_ < f ? out : s3) + vs * C3;
                    if (isSilent(src, C3)) continue;
                    addScaled(src, in, C3, inhib3_[vs] ? inh * each : each);
                    if (wsLinks_ && !inhib3_[vs])
                        addLinksFast(links_.view(v, wsB_ + l), src, pl4, afferentGain * rec4L * cfg_.spread_plastic);
                }
            for (uint32_t g = 0; g < (lattice_ ? 0u : f); ++g)
                // Only the Input field's activity is a thin slab whose active share falls with
                // size; fields fed by the projection fill their volume at a constant share, so
                // sources from them use the reference count (keeps density size-invariant).
                for (uint32_t l = 0; l < (g == 0 ? S4 : std::min<uint32_t>(S4, cfg_.link4d_spread)); ++l) {
                    const size_t vs = size_t(g) * Vf_ + spreadPos_[v * S4 + l];
                    const float* src = (sweep ? out : s3) + vs * C3; // g < f here
                    if (isSilent(src, C3)) continue;
                    addScaled(src, in, C3, inhib3_[vs] ? inh * each : each);
                    // Learned cue route: this source's learned block (excitatory sources only).
                    if (!WS_.empty() && !inhib3_[vs])
                        matvecAdd(WS_.data() + spreadBlock(v, g, l) * C3 * C3, src, pl4, C3, C3,
                                  afferentGain * rec4L * cfg_.spread_plastic);
                }
        }

        const float cSpread = sumIn();
        // Upward summary from the voxel's sheet: each active sheet cell through its position
        // weight, scaled by upward_gain. Not scaled by gain control: a voxel's sheet is driven by
        // the voxel itself, so voxel -> sheet -> voxel is a loop, and amplifying it made activity
        // self-sustain.
        float upLearned[C3] = {}; // learned upward path (inner_up), when it follows the learned-link rules
        {
            float up[C3] = {};
            bool anyActive = false;
            const bool innerRules = cfg_.inner_rules > 0.5f;
            for (size_t cell = 0; cell < SS; ++cell) {
                const float* sc = s2 + (v * SS + cell) * C2;
                bool active = false;
                for (uint32_t c = 0; c < C2; ++c) active = active || sc[c] != 0.0f;
                if (!active) continue;
                anyActive = true;
                // Evidence only: what the voxel itself put into this sheet cell does not come back.
                const float own = parentShare2_.empty()
                                      ? 1.0f
                                      : 1.0f - std::clamp(cfg_.up_evidence, 0.0f, 1.0f) * parentShare2_[v * SS + cell];
                if (own <= 0.0f) continue;
                float scw[C2];
                for (uint32_t c = 0; c < C2; ++c) scw[c] = own * sc[c];
                sc = scw;
                matvecAdd(U2_.data() + cell * C3 * C2, sc, up, C3, C2, 1.0f);
                const LinkStore::View wl = innerUp_ ? inner_.view(v, uint32_t(cell)) : LinkStore::View{};
                if (wl.n) { // not yet learned: adds nothing
                    const float k = cfg_.learning.inner_up;
                    float dots[C3];
                    innerUpDots(wl, sc, dots);
                    for (uint32_t c = 0; c < C3; ++c) {
                        if (innerRules) upLearned[c] += k * dots[c];
                        else up[c] += k * dots[c];
                    }
                }
            }
            if (anyActive)
                for (uint32_t c = 0; c < C3; ++c) in[c] += gu * achBoost * up[c];
        }

        {
            // Gain control turning the field down also turns down its learned recurrent input.
            const float plScale = cfg_.agc_plastic > 0.5f ? std::min(1.0f, afferentGain) : 1.0f;
            const float cUp = sumIn();
            float* ds = diagSource3_.data() + v * kSources;
            ds[kFixedLocal] = cLocal;
            ds[kFixedLongRange] = cLong - cLocal;
            ds[kFixed4D] = c4D - cLong;
            ds[kInputDepth] = cDepth - c4D;
            ds[kFixedSpread] = cSpread - cDepth;
            ds[kUpward] = cUp - cSpread;
            ds[kLearnedWithin] = 0.0f;
            ds[kLearned4D] = 0.0f;
            for (uint32_t c = 0; c < C3; ++c) {
                ds[kLearnedWithin] += plScale * pl[c];
                ds[kLearned4D] += pl4[c];
            }
            if (cfg_.inner_rules > 0.5f) // learned upward path: muted while encoding, like other learned links
                for (uint32_t c = 0; c < C3; ++c) pl[c] += gu * recL * upLearned[c];
            if (!mismatch3_.empty()) { // vigilance: what the deeper partners expect vs what comes in from below
                const float* tl = hold4Learned_.data() + v * C3;
                float sT = 0.0f, sI = 0.0f;
                for (uint32_t c = 0; c < C3; ++c) sT += std::max(0.0f, tl[c]), sI += std::max(0.0f, in[c]);
                float mis = -1.0f; // no expectation: nothing to compare
                if (sI > 0.0f && sT >= cfg_.learning.art_floor * sI) {
                    float overlap = 0.0f;
                    for (uint32_t c = 0; c < C3; ++c)
                        overlap += std::min(std::max(0.0f, tl[c]) / sT, std::max(0.0f, in[c]) / sI);
                    mis = 1.0f - overlap;
                }
                mismatch3_[v] = mis;
            }
            float plSum = 0.0f, inSum = 0.0f;
            // Quiet ears: without input, the fixed paths (the echo of what was heard) turn down.
            const float quiet = sensoryOn_ ? 1.0f : 1.0f - std::clamp(cfg_.learning.silence_gate, 0.0f, 1.0f);
            const float recallK = sensoryOn_ ? 1.0f : cfg_.learning.recall_gain; // recall strength in silence
            float learnedC[C3];
            const float holdK = sensoryOn_ ? 0.0f : cfg_.settle_hold; // settling: in silence a cell keeps itself on
            for (uint32_t c = 0; c < C3; ++c) {
                in[c] *= quiet;
                const float learned = recallK * (plScale * pl[c] + pl4[c]);
                // Holding with a brake: a cell keeps itself on only as far as its learned links still
                // back it up (settle_fit 1), so a stray cell nothing supports fades. settle_fit 0 = plain hold.
                // settle_fair 1 (audit-01 finding 2): every cell, firing or not, gets holdK x its learned
                // support, so a missing cell the word's links call for is driven as hard as an incumbent.
                if (holdK > 0.0f && cfg_.settle_fair > 0.5f) {
                    in[c] += holdK * std::max(0.0f, learned);
                } else if (holdK > 0.0f) {
                    const float own = s3[v * C3 + c];
                    in[c] += holdK * (cfg_.settle_fit > 0.5f ? std::min(own, std::max(0.0f, learned)) : own);
                }
                learnedC[c] = learned;
                in[c] += learned;
                plSum += learned;
                inSum += std::max(0.0f, in[c]);
            }
            if (!ctx3_.empty()) {
                // Held clues drive at context_gain; a channel both clues and the present point to
                // gets the geometric mean of the two on top (joining two clues, join_gain).
                const float* hc = hold4Ctx_.data() + v * C3;
                const float kg = cfg_.learning.context_gain, kj = cfg_.learning.join_gain;
                for (uint32_t c = 0; c < C3; ++c) {
                    const float held = plScale * plc[c] + (lattice_ ? afferentGain * rec4L * hc[c] : 0.0f);
                    const float now = plScale * pl[c] + pl4[c];
                    float add = kg * held;
                    if (kj > 0.0f && held > 0.0f && now > 0.0f) add += kj * std::sqrt(held * now);
                    in[c] += add;
                    plSum += add;
                }
            }
            // Microtubules: the pattern of the last objective reduction pushes the channels.
            if (mt3_.on()) mt3_.addPush(v, in, cfg_.mt_decay);
            // The somatic network: the different part of this cell's firing up, the usual part down.
            if (soma_.on()) {
                if (cfg_.soma_ref > 0.5f) soma_.addPushRef(v, s3, in, learnedC, somaParams());
                else soma_.addPush(v, s3, in, somaParams());
            }
            diagPlastic3_[v] = plSum;
            diagInput3_[v] = inSum;
        }
        // Pattern separation: while encoding, channels already loaded with memories are harder to recruit.
        if (!usage3_.empty() && (f > 0 || (lattice_ && cfg_.lattice_sep0 > 0.5f)) && modulator_ > 0.0f) {
            const float k = cfg_.separation * std::clamp(modulator_, 0.0f, 1.0f);
            const float* u = usage3_.data() + v * C3;
            // separation_soft 1: a nudge that never shuts a channel out (1 / (1 + k x load)): a full cell is
            // harder to recruit but can always join, so a well-used field keeps learning new words.
            if (cfg_.separation_soft > 0.5f)
                for (uint32_t c = 0; c < C3; ++c) in[c] /= 1.0f + k * u[c];
            else
                for (uint32_t c = 0; c < C3; ++c) in[c] *= std::max(0.0f, 1.0f - k * u[c]);
        }
        // Channel balance: each channel's own threshold offset (channels that always win are held back).
        if (!chanTheta3_.empty())
            for (uint32_t c = 0; c < C3; ++c) in[c] -= chanTheta3_[v * C3 + c];
        if (noiseLevel_ > 0.0f) { // sleep: a faint random nudge
            const uint64_t key = noiseStep_ * uint64_t(V_) + v;
            if (hashUniform(cfg_.seed, kStreamSleep, key) < noiseProb_) {
                const uint32_t ch = std::min<uint32_t>(C3 - 1, uint32_t(hashUniform(cfg_.seed, kStreamSleep, key + (uint64_t(1) << 50)) * C3));
                in[ch] += noiseLevel_;
            }
        }
        if (probe_) {
            float m = 0.0f;
            for (uint32_t c = 0; c < C3; ++c) m = std::max(m, in[c]);
            probeMax_[v] = m;
            probeThr_[v] = theta[v] + lp.fatigue_gain * fatigue3_[v];
        }
        float allocTheta = 0.0f; // engram allocation: a used cell is harder to excite for a while
        if (!excit3_.empty()) {
            allocTheta = cfg_.learning.alloc_gain * (1.0f - excit3_[v]);
            if (cfg_.learning.alloc_jitter > 0.0f) {
                const uint64_t epoch = allocStep_ / uint64_t(std::max(1.0f, cfg_.learning.alloc_period));
                allocTheta += cfg_.learning.alloc_jitter * float(2.0 * hashUniform(cfg_.seed, kStreamAlloc, epoch * uint64_t(V_) + v) - 1.0);
            }
        }
        if (!reset3_.empty() && reset3_[v] > 0.0f) { // vigilance reset: silent for now
            reset3_[v] -= 1.0f;
            for (uint32_t c = 0; c < C3; ++c) in[c] = -1.0f;
        }
        drive3_[v] = activateCell<C3>(in, out + v * C3, theta[v] + achTire * lp.fatigue_gain * fatigue3_[v] + allocTheta, cfg_.channel_winners3);
    }

    // Pass 2: competition within each field over the inhibition radius, then homeostasis.
    // area_cap (memory fix, skills/solo-assembly-calculus.md + deep-small-brains.md): one contest per area (field /
    // w-slice) instead of top winners3 in every small neighbourhood - the k = area_cap x area strongest voxels anywhere
    // in the area win (Assembly Calculus k-cap; the fly's one global inhibition neuron), and only if their drive
    // reaches area_floor x the area's strongest drive, so fewer fire when the evidence is weak (Willshaw threshold).
    std::array<float, kFields> areaKth{}, areaMax{};
    const bool areaCap = cfg_.area_cap > 0.0f;
    if (areaCap) {
        for (uint32_t af = uint32_t(size_t(vBegin) / Vf_); af < kFields && size_t(af) * Vf_ < size_t(vEnd); ++af) {
            std::vector<float> d;
            d.reserve(4096);
            for (size_t v = size_t(af) * Vf_; v < size_t(af + 1) * Vf_; ++v)
                if (drive[v] > 0.0f) d.push_back(drive[v]);
            const size_t k = std::max<size_t>(1, size_t(cfg_.area_cap * float(Vf_) + 0.5f));
            if (d.empty()) { areaKth[af] = 1e30f; areaMax[af] = 1e30f; continue; }
            const size_t kk = std::min(k, d.size());
            std::nth_element(d.begin(), d.begin() + long(kk - 1), d.end(), std::greater<float>());
            areaKth[af] = d[kk - 1];
            areaMax[af] = *std::max_element(d.begin(), d.end());
        }
    }
    auto compete = [&](size_t v) -> float { // one voxel's competition; writes its output, returns its mean
        if (areaCap) {
            const uint32_t af = uint32_t(v / Vf_);
            const bool wins = drive[v] > 0.0f && drive[v] >= areaKth[af] && drive[v] >= cfg_.area_floor * areaMax[af];
            if (!wins) {
                for (uint32_t c = 0; c < C3; ++c) out[v * C3 + c] = 0.0f;
                return 0.0f;
            }
            return competeCell<C3>(out + v * C3, drive[v], v, nullptr, 0, drive, cfg_.winners3, cfg_.fire_threshold3,
                                   cfg_.fire_gain3); // no rivals: the winner's own firing curve only
        }
        const uint32_t x = uint32_t(v % N);
        const uint32_t y = uint32_t((v / N) % N);
        const uint32_t z = uint32_t((v / (size_t(N) * N)) % N);
        const uint32_t f = uint32_t(v / Vf_);
        size_t rivals[342]; // (2*3+1)^3 - 1 at the maximum radius of 3
        uint32_t n = 0;
        for (int dz = -R; dz <= R; ++dz)
            for (int dy = -R; dy <= R; ++dy)
                for (int dx = -R; dx <= R; ++dx) {
                    const int nx = int(x) + dx, ny = int(y) + dy, nz = int(z) + dz;
                    if ((dx == 0 && dy == 0 && dz == 0) || nx < 0 || ny < 0 || nz < 0 || nx >= int(N) ||
                        ny >= int(N) || nz >= int(N))
                        continue;
                    rivals[n++] = voxelIndex(f, uint32_t(nx), uint32_t(ny), uint32_t(nz));
                }
        return competeCell<C3>(out + v * C3, drive[v], v, rivals, n, drive, cfg_.winners3, cfg_.fire_threshold3,
                               cfg_.fire_gain3);
    };
    // settle_fix (audit-01 bug note): the silence cap runs between the competition and the bookkeeping
    // (fatigue, homeostasis, averages, traces), so they count only the cells that stay on. The
    // competition reads only the drives, so running it first in its own pass gives the same outputs.
    const bool capFirst = cfg_.settle_cap > 0.0f && cfg_.settle_fix > 0.5f;
    if (capFirst) {
#pragma omp parallel for schedule(dynamic, 256)
        for (int64_t vi = vBegin; vi < vEnd; ++vi) compete(size_t(vi));
        settleCap(out, size_t(vBegin), size_t(vEnd));
    }
#pragma omp parallel for schedule(dynamic, 256)
    for (int64_t vi = vBegin; vi < vEnd; ++vi) {
        const size_t v = size_t(vi);
        float final;
        if (capFirst) { // already competed (and capped): the cell's mean, as competeCell returns it
            float sum = 0.0f;
            for (uint32_t c = 0; c < C3; ++c) sum += out[v * C3 + c];
            final = sum / float(C3);
        } else {
            final = compete(v);
        }
        adaptThreshold(theta[v], homeoAvg(homeo3_, v, final), lp, target);
        const float firing3 = final * float(C3) / float(std::clamp<uint32_t>(cfg_.channel_winners3, 1, C3));
        fatigue3_[v] += (firing3 - fatigue3_[v]) / std::max(1.0f, lp.fatigue_tau);
        if (!excit3_.empty()) { // engram allocation: firing while hearing uses excitability up; rest restores it
            float& e = excit3_[v];
            e += (1.0f - e) / std::max(1.0f, cfg_.learning.alloc_recovery);
            if (sensoryOn_) e -= cfg_.learning.alloc_use * std::min(1.0f, firing3);
            e = std::clamp(e, 0.0f, 1.0f);
        }
        average3_[v] += (final - average3_[v]) / avgTau;
        // settling: what this cell fired during the word. The mouth (the Output field's far face) stays
        // out of the word's binding while it is taught (speak_learn), so it is not tied to every letter.
        const bool mouthVoxel = cfg_.speak_learn > 0.5f && v / Vf_ == size_t(Field::Output) && v % N_ == N_ - 1;
        const bool innerVoxel = cfg_.inner_sense > 0.0f && v / Vf_ == size_t(std::clamp(cfg_.inner_field, 0.0f, 3.0f) + 0.5f) && v % N_ == (cfg_.inner_face > 0.5f ? N_ - 1 : 0);
        // bind_clean (audit-01 finding 3a): the word-end (space) step stays out of the word's trace.
        const bool spaceStep = cfg_.bind_clean > 0.5f && wordEndStep_;
        if (!wordTrace_.empty() && sensoryOn_ && !mouthVoxel && !innerVoxel && !spaceStep) {
            float* wt = wordTrace_.data() + v * C3;
            const float* cell = out + v * C3;
            for (uint32_t c = 0; c < C3; ++c) wt[c] = std::max(wt[c], cell[c]);
        }
        if (!chanTheta3_.empty() && final > 0.0f) {
            const float* cell = out + v * C3;
            float mean = 0.0f;
            for (uint32_t c = 0; c < C3; ++c) mean += cell[c] / float(C3);
            float* ct = chanTheta3_.data() + v * C3;
            for (uint32_t c = 0; c < C3; ++c) ct[c] += cfg_.learning.channel_balance * (cell[c] - mean);
        }
        if (orderTau > 0.0f) {
            float* tr = orderTrace3_.data() + v * C3;
            const float* cell = out + v * C3;
            for (uint32_t c = 0; c < C3; ++c) {
                tr[c] += (cell[c] - tr[c]) / orderTau;
                if (tr[c] < traceFloor) tr[c] = 0.0f; // a trace this faint has ended
            }
        }
        if (!ctx3_.empty()) {
            float* cx = ctx3_.data() + v * C3;
            const float* cell = out + v * C3;
            const float tau = std::max(1.0f, cfg_.learning.context_tau);
            for (uint32_t c = 0; c < C3; ++c) cx[c] += (cell[c] - cx[c]) / tau;
        }
        if (!fbTrace_.empty()) {
            float* fb = fbTrace_.data() + v * C3;
            const float* cell = out + v * C3;
            const float tau = std::max(1.0f, cfg_.learning.feedback_tau);
            for (uint32_t c = 0; c < C3; ++c) fb[c] += (cell[c] - fb[c]) / tau;
        }
    }
        if (cfg_.settle_cap > 0.0f && !capFirst) settleCap(out, size_t(vBegin), size_t(vEnd));
    } // fields (front-to-back sweep)

    if (cfg_.workspace > 0.0f) { // shared stage: the brain-wide strongest voxels win, the rest are dimmed
        std::vector<std::pair<float, size_t>> on;
        on.reserve(4096);
        std::array<double, kFields> fsum{};
        std::array<size_t, kFields> fn{};
        for (size_t v = 0; v < V_; ++v) {
            float a = 0.0f;
            for (uint32_t c = 0; c < C3; ++c) a += out[v * C3 + c];
            if (a > 0.0f) on.emplace_back(a, v), fsum[v / Vf_] += a, ++fn[v / Vf_];
        }
        if (cfg_.workspace_norm > 0.5f) // each area competes against its own loudness
            for (auto& p : on) p.first /= float(fsum[p.second / Vf_] / double(std::max<size_t>(1, fn[p.second / Vf_])));
        const size_t win = std::max<size_t>(1, size_t(double(cfg_.workspace_top) * double(V_)));
        if (on.size() > win) {
            std::nth_element(on.begin(), on.begin() + win, on.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
            const float keep = 1.0f - std::clamp(cfg_.workspace, 0.0f, 1.0f);
            for (size_t k = win; k < on.size(); ++k)
                for (uint32_t c = 0; c < C3; ++c) out[on[k].second * C3 + c] *= keep;
        }
    }

    // Gain control: each field nudges the gain on its incoming signals toward the target
    // share of clearly firing voxels (strongest channel at or above the active level;
    // faint traces do not count). Multiplicative and bounded. With no input the field stays
    // silent whatever its gain, because only incoming signals are scaled.
    if (cfg_.agc_rate > 0.0f && lattice_) {
        // Pharmakon: each 4D cell nudges its own gain (same rule as a Prime field).
        const float level = lp.active_level;
        const size_t cells = cellGain_.size();
        std::vector<uint32_t> active(cells, 0);
        std::vector<uint8_t> anything(cells, 0);
        for (size_t v = 0; v < V_; ++v) {
            const float* cell = out + v * C3;
            float strongest = 0.0f;
            for (uint32_t c = 0; c < C3; ++c) strongest = std::max(strongest, cell[c]);
            if (strongest <= 0.0f) continue;
            const size_t k = gainOf(v);
            anything[k] = 1;
            if (strongest >= level) ++active[k];
        }
        const int grain = int(cfg_.lattice_agc + 0.5f);
        const size_t regions = grain == 2 ? 1 : grain == 1 ? kFields : cells;
        const float inside = grain == 2 ? float(V_) : grain == 1 ? float(Vf_) : float(size_t(R_) * R_ * R_);
        for (size_t k = 0; k < regions; ++k) {
            float& g = cellGain_[k];
            if (!anything[k] && sensoryOn_ && cfg_.agc_wake > 0.5f) { // hearing, yet silent: turn it up
                g = std::clamp(g * std::exp(cfg_.agc_rate), cfg_.agc_min, cfg_.agc_max);
                continue;
            }
            if (!anything[k] || (cfg_.agc_input_only > 0.5f && !sensoryOn_)) {
                g += (1.0f - g) * std::clamp(cfg_.agc_relax_field, 0.0f, 1.0f);
                continue;
            }
            const float error = (target - float(active[k]) / inside) / std::max(target, 1e-6f);
            g = std::clamp(g * std::exp(cfg_.agc_rate * std::clamp(error, -1.0f, 1.0f)), cfg_.agc_min, cfg_.agc_max);
        }
    } else if (cfg_.agc_rate > 0.0f) {
        const float level = lp.active_level;
        for (uint32_t f = 0; f < kFields; ++f) {
            size_t active = 0;
            bool anything = false;
            for (size_t v = size_t(f) * Vf_; v < size_t(f + 1) * Vf_; ++v) {
                const float* cell = out + v * C3;
                float strongest = 0.0f;
                for (uint32_t c = 0; c < C3; ++c) strongest = std::max(strongest, cell[c]);
                if (strongest > 0.0f) anything = true;
                if (strongest >= level) ++active;
            }
            // Adjust only while there is something to hear. A silent field either holds its gain
            // (agc_relax_field 0; raising it through silence over-amplified the next input) or
            // relaxes it toward 1, so every input starts from the same state (repeatability).
            if (!anything && sensoryOn_ && cfg_.agc_wake > 0.5f) { // hearing, yet silent: turn it up
                fieldGain_[f] = std::clamp(fieldGain_[f] * std::exp(cfg_.agc_rate), cfg_.agc_min, cfg_.agc_max);
                continue;
            }
            if (!anything || (cfg_.agc_input_only > 0.5f && !sensoryOn_)) {
                fieldGain_[f] += (1.0f - fieldGain_[f]) * std::clamp(cfg_.agc_relax_field, 0.0f, 1.0f);
                continue;
            }
            const float share = float(active) / float(Vf_);
            const float error = (target - share) / std::max(target, 1e-6f);
            fieldGain_[f] = std::clamp(fieldGain_[f] * std::exp(cfg_.agc_rate * std::clamp(error, -1.0f, 1.0f)),
                                       cfg_.agc_min, cfg_.agc_max);
        }
    }
    if (probe_) {
        const int snd = sensoryOn_ ? 0 : 1;
        const float* ds = diagSource3_.data();
        for (size_t v = 0; v < V_; ++v) {
            ProbeSums& p = probeSums_[v / Vf_][snd];
            const float* cell = out + v * C3;
            float strongest = 0.0f;
            for (uint32_t c = 0; c < C3; ++c) strongest = std::max(strongest, cell[c]);
            p.voxels += 1;
            p.with4D += (probeExc_[v] > 0.0f || probeInh_[v] > 0.0f) ? 1 : 0;
            p.exc += probeExc_[v];
            p.inh += probeInh_[v];
            p.learned4D += ds[v * kSources + kLearned4D];
            p.input += diagInput3_[v];
            p.maxIn += probeMax_[v];
            p.thr += probeThr_[v];
            p.above += probeMax_[v] - probeThr_[v] > cfg_.fire_threshold3 ? 1 : 0;
            p.active += drive3_[v] > 0.0f ? 1 : 0;
            p.fired += strongest > 0.0f ? 1 : 0;
            p.strength += strongest; // firing strength (only fired voxels add)
            p.strong += strongest >= cfg_.level3.active_level ? 1 : 0;
            p.gain += lattice_ ? cellGain_[gainOf(v)] : fieldGain_[v / Vf_];
            for (uint32_t s = 0; s < kSources && s < 8; ++s) p.sources[s] += ds[v * kSources + s];
        }
        for (uint32_t f = 0; f < kFields; ++f) probeSums_[f][snd].steps += 1;
    }
    if (noiseLevel_ > 0.0f) ++noiseStep_;
    if (!excit3_.empty()) ++allocStep_;
    if (!mismatch3_.empty() && sensoryOn_)
        for (size_t v = 0; v < V_; ++v)
            if (mismatch3_[v] >= 0.0f) theory_.mismatchN += 1.0, theory_.mismatchSum += mismatch3_[v];
    s3_.swap();
    if (!linkRes_.empty()) { // loop guard: firing tires the learned links, rest restores them
        const float use = cfg_.learning.link_use, back = 1.0f / std::max(1.0f, cfg_.learning.link_recovery);
        const float* a = s3_.cur.data();
        const int64_t n = int64_t(linkRes_.size());
#pragma omp parallel for schedule(static)
        for (int64_t i = 0; i < n; ++i) {
            float& rr = linkRes_[size_t(i)];
            rr = std::clamp(rr + back * (1.0f - rr) - use * rr * a[i], 0.0f, 1.0f);
        }
    }
    if (mt3_.on()) { // microtubules of the voxels, on the 3D clock
        mtActive_.clear();
        const float* s = s3_.cur.data();
        for (size_t v = 0; v < V_; ++v)
            if (!isSilent(s + v * C3, C3)) mtActive_.push_back(uint32_t(v));
        mt3_.step(s, mtActive_, mtParams());
    }
    if (soma_.on()) soma_.step(s3_.cur.data(), somaParams(), sensoryOn_); // the somatic network senses the new state
}

template <class Fn>
void NeuralCellularMatrix::forEachLearnedBlock(size_t v, Fn&& fn, bool with4D) {
    const uint32_t N = N_;
    const uint32_t K = cfg_.long_range_links;
    const uint32_t x = uint32_t(v % N);
    const uint32_t y = uint32_t((v / N) % N);
    const uint32_t z = uint32_t((v / (size_t(N) * N)) % N);
    const uint32_t f = uint32_t(v / Vf_);
    auto call = [&](float* block, size_t src, int kind) {
        if constexpr (std::is_invocable_v<Fn, float*, size_t, int>) fn(block, src, kind);
        else fn(block, src);
    };
    // The voxel's blocks unpacked (LinkStore workspace); packed back afterwards (only the non-zero
    // links are kept), or just dropped when fn only reads. Inside a LinkStore::Hold (the learning
    // step) the voxel stays open for the next pass.
    constexpr bool readOnly = std::is_invocable_v<Fn, const float*, size_t> ||
                              std::is_invocable_v<Fn, const float*, size_t, int>;
    float* ws = links_.open(v);
    struct Closer {
        LinkStore& s;
        bool keep;
        ~Closer() {
            if (!LinkStore::holding()) s.close(keep);
        }
    } closer{links_, !readOnly};
    auto visit = [&](uint32_t b, size_t src, int kind) { call(ws + size_t(b) * 2 * LinkStore::kBlock, src, kind); };

    for (int dz = -1; dz <= 1; ++dz)
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                const int nx = int(x) + dx, ny = int(y) + dy, nz = int(z) + dz;
                if (nx < 0 || ny < 0 || nz < 0 || nx >= int(N) || ny >= int(N) || nz >= int(N)) continue;
                const uint32_t o = uint32_t((dz + 1) * 9 + (dy + 1) * 3 + (dx + 1));
                if (o == 13) continue; // self-persistence is not a synapse
                const size_t vn = voxelIndex(f, uint32_t(nx), uint32_t(ny), uint32_t(nz));
                if (!inhib3_[vn]) visit(o, vn, 0);
            }
    for (uint32_t l = 0; l < K; ++l) {
        const size_t t = lrTarget_[v * K + l];
        if (!inhib3_[t]) visit(longB_ + l, t, 1);
    }
    if (lattice_) {
        if (with4D)
            for (uint32_t k = 0; k < hBlocks_; ++k) {
                const size_t vg = lattice4Partner(x, y, z, f, k);
                if (vg != SIZE_MAX && !inhib3_[vg]) visit(h4B_ + k, vg, 2);
            }
        if (wsLinks_)
            for (uint32_t l = 0; l < spreadK_; ++l) {
                const size_t vs = spreadPos_[v * spreadK_ + l];
                if (vs < V_ && !inhib3_[vs]) visit(wsB_ + l, vs, 3);
            }
        return;
    }
    uint32_t gi = 0;
    for (uint32_t g = 0; g < kFields; ++g) {
        if (g == f) continue;
        const size_t vg = voxelIndex(g, x, y, z);
        if (!inhib3_[vg]) visit(h4B_ + gi, vg, 2);
        ++gi;
    }
    if (!WS_.empty() && f > 0) {
        const uint32_t S4 = spreadK_;
        for (uint32_t g = 0; g < f; ++g)
            for (uint32_t l = 0; l < spreadCount(g); ++l) {
                const size_t vs = size_t(g) * Vf_ + spreadPos_[v * S4 + l];
                if (!inhib3_[vs]) call(WS_.data() + spreadBlock(v, g, l) * C3 * C3, vs, 3);
            }
    }
}

void NeuralCellularMatrix::wordBoundary() {
    if (soma_.on()) soma_.onset(); // local somatic decisions start fresh with every word
    std::fill(wordTrace_.begin(), wordTrace_.end(), 0.0f); // settling: a new word, a new trace
    if (cfg_.learning.field_roles <= 0.0f) return;
    std::fill(orderTrace3_.begin() + Vf_ * C3, orderTrace3_.begin() + 2 * Vf_ * C3, 0.0f);
    memoryPause_ = uint32_t(cfg_.learning.field_roles);
}

std::string NeuralCellularMatrix::probeReport() const {
    if (!probe_) return "";
    std::string s = "Firing probe: per w-slice (w = 0 is where the senses plug in), mean per voxel per 3D step\n"
                    "  slice  when     4D signal: from excitatory  from inhibitory  net   | learned 4D | all input | strongest channel vs threshold | above firing level | through own channels | fired (won the neighbourhood) | gain | firing strength of fired voxels | fired strongly (counts as lit)\n";
    char line[512];
    for (uint32_t f = 0; f < kFields; ++f)
        for (int k = 0; k < 2; ++k) {
            const ProbeSums& p = probeSums_[f][k];
            if (p.voxels <= 0) continue;
            const double n = p.voxels;
            std::snprintf(line, sizeof line,
                          "  w=%u    %-7s  %8.4f  %8.4f  %8.4f  |  %8.4f  | %8.4f  |   %7.4f vs %7.4f   | %6.2f%% | %6.2f%% | %6.2f%% | %5.2f | %6.3f | %6.3f%%\n",
                          f, k == 0 ? "sound" : "silence", p.exc / n, p.inh / n, (p.exc - p.inh) / n, p.learned4D / n,
                          p.input / n, p.maxIn / n, p.thr / n, 100.0 * p.above / n, 100.0 * p.active / n, 100.0 * p.fired / n,
                          p.gain / n, p.fired > 0 ? p.strength / p.fired : 0.0, 100.0 * p.strong / n);
            s += line;
        }
    s += "  sources (sum per voxel per step, sound): learned-within learned-4D fixed-local fixed-long fixed-4D input-depth fixed-spread upward\n";
    for (uint32_t f = 0; f < kFields; ++f) {
        const ProbeSums& p = probeSums_[f][0];
        if (p.voxels <= 0) continue;
        std::snprintf(line, sizeof line, "  w=%u   ", f);
        s += line;
        for (uint32_t k = 0; k < 8; ++k) {
            std::snprintf(line, sizeof line, " %9.5f", p.sources[k] / p.voxels);
            s += line;
        }
        s += "\n";
    }
    return s;
}

SomaticNetwork::Params NeuralCellularMatrix::somaParams() const {
    SomaticNetwork::Params p;
    p.gain = cfg_.soma_gain, p.quiet = cfg_.soma_quiet, p.tau = cfg_.soma_tau, p.drive = cfg_.soma_drive;
    p.couple = cfg_.soma_couple, p.bias = cfg_.soma_bias, p.threshold = cfg_.soma_threshold, p.decay = cfg_.soma_decay;
    p.mode = int(cfg_.soma_mode + 0.5f), p.stream = uint64_t(cfg_.mt_stream + 0.5f);
    p.compare = cfg_.compare, p.compareTau = cfg_.compare_tau, p.compareGain = cfg_.compare_gain;
    p.usualRef = cfg_.soma_usual * cfg_.target_activity;
    p.local = cfg_.soma_local > 0.5f;
    p.referee = cfg_.soma_ref > 0.5f, p.referee2 = cfg_.soma_ref > 1.5f, p.hub = cfg_.soma_hub, p.target = cfg_.target_activity;
    return p;
}

MicrotubuleLayer::Params NeuralCellularMatrix::mtParams() const {
    MicrotubuleLayer::Params p;
    p.couple = cfg_.mt_couple, p.drive = cfg_.mt_drive, p.bias = cfg_.mt_bias;
    p.threshold = cfg_.mt_threshold, p.gain = cfg_.mt_gain, p.decay = cfg_.mt_decay;
    p.mode = int(cfg_.mt_mode + 0.5f), p.stream = uint64_t(cfg_.mt_stream + 0.5f);
    p.orch = cfg_.mt_orch > 0.5f, p.orchCouple = cfg_.mt_orch_couple, p.orchThreshold = cfg_.mt_orch_threshold;
    return p;
}

void NeuralCellularMatrix::learnSleep(float eta) {
    if (eta <= 0.0f) return;
    const float* post = s3_.cur.data();
    const int64_t voxels = int64_t(V_);
#pragma omp parallel for schedule(dynamic, 64)
    for (int64_t vi = 0; vi < voxels; ++vi) {
        const size_t v = size_t(vi);
        const float* pi = post + v * C3;
        if (isSilent(pi, C3)) continue;
        forEachLearnedBlock(v, [&](float* block, size_t src) {
            const float* sp = post + src * C3;
            if (isSilent(sp, C3)) return;
            for (uint32_t a = 0; a < C3; ++a) {
                if (pi[a] == 0.0f) continue;
                for (uint32_t b = 0; b < C3; ++b)
                    if (sp[b] != 0.0f) block[size_t(a) * C3 + b] = std::max(0.0f, block[size_t(a) * C3 + b] - eta * pi[a] * sp[b]);
            }
        });
    }
}

void NeuralCellularMatrix::lesion(float p) {
    if (p <= 0.0f) return;
    const int64_t voxels = int64_t(V_);
#pragma omp parallel for schedule(dynamic, 64)
    for (int64_t vi = 0; vi < voxels; ++vi) {
        LinkStore::Hold hold(links_);
        uint64_t k = 0;
        forEachLearnedBlock(size_t(vi), [&](float* block, size_t) {
            for (size_t i = 0; i < size_t(C3) * C3; ++i, ++k)
                if (block[i] != 0.0f && hashUniform(cfg_.seed, 0x1E5, uint64_t(vi) * 1000003ull + k) < p) block[i] = 0.0f;
            if (float* sl = slowOf(block))
                for (size_t i = 0; i < size_t(C3) * C3; ++i) sl[i] = block[i] == 0.0f ? 0.0f : sl[i];
        });
    }
}

void NeuralCellularMatrix::feedback(float signal) {
    if (fbTrace_.empty() || signal == 0.0f) return;
    const float k = cfg_.learning.feedback_rate * signal;
    const float linkMax = std::max(0.0f, cfg_.learning.link_bound);
    const float* tr = fbTrace_.data();
    const int64_t voxels = int64_t(V_);
#pragma omp parallel for schedule(dynamic, 64)
    for (int64_t vi = 0; vi < voxels; ++vi) {
        const size_t v = size_t(vi);
        const float* pi = tr + v * C3;
        if (isFaint(pi)) continue;
        forEachLearnedBlock(v, [&](float* block, size_t src) {
            const float* sp = tr + src * C3;
            if (isFaint(sp)) return;
            for (uint32_t a = 0; a < C3; ++a)
                for (uint32_t b = 0; b < C3; ++b) {
                    float& w = block[size_t(a) * C3 + b];
                    w = std::max(0.0f, w + k * pi[a] * sp[b]);
                    if (linkMax > 0.0f) w = std::min(w, linkMax);
                }
        });
    }
}

void NeuralCellularMatrix::updateAch(bool hearing) {
    // Per area: how much of its firing its learned links predicted (from the activity one step
    // before), unmuted - the weights themselves, so an area in encoding mode still knows what is
    // familiar. Novel = 1 - that share. The level follows it over ach_tau 3D steps; an area with
    // nothing firing drifts to the level of silence (ach_rest).
    if (achArea_.empty()) return;
    const float* post = s3_.cur.data();
    const float* prev = s3_.next.data();
    const bool useOrderTrace = cfg_.learning.order_tau > 0.0f;
    std::fill(achExplained_.begin(), achExplained_.end(), 0.0);
    std::fill(achFired_.begin(), achFired_.end(), 0.0);
    std::vector<double> ex(V_, 0.0), fi(V_, 0.0);
    const int64_t voxels = int64_t(V_);
#pragma omp parallel for schedule(dynamic, 64)
    for (int64_t vi = 0; vi < voxels; ++vi) {
        const size_t v = size_t(vi);
        const float* pi = post + v * C3;
        if (isSilent(pi, C3)) continue;
        float pred[C3] = {};
        forEachLearnedBlock(v, [&](const float* block, size_t src) {
            const float* sq = useOrderTrace ? orderTrace3_.data() + src * C3 : prev + src * C3;
            for (uint32_t a = 0; a < C3; ++a)
                for (uint32_t b = 0; b < C3; ++b) pred[a] += block[size_t(a) * C3 + b] * sq[b];
        });
        for (uint32_t a = 0; a < C3; ++a) fi[v] += pi[a], ex[v] += std::min(pi[a], pred[a]);
    }
    for (size_t v = 0; v < V_; ++v) { // in order, so the sums are the same every run
        const size_t m = lattice_ ? cell4Of(v) : v / Vf_;
        achExplained_[m] += ex[v], achFired_[m] += fi[v];
    }
    const float k = 1.0f / std::max(1.0f, cfg_.ach_tau);
    for (size_t m = 0; m < achArea_.size(); ++m) {
        const float target = achFired_[m] > 0.0 ? float(std::clamp(1.0 - achExplained_[m] / achFired_[m], 0.0, 1.0))
                                                : (hearing ? 1.0f : std::clamp(cfg_.ach_rest, 0.0f, 1.0f));
        achArea_[m] += k * (target - achArea_[m]);
    }
}

float NeuralCellularMatrix::predictSurprise() {
    // After step3D() swapped the buffers, `cur` holds the new state and `next` the previous one.
    const float* post = s3_.cur.data();
    const float* prev = s3_.next.data();
    const bool useOrderTrace = cfg_.learning.order_tau > 0.0f;
    const float kc = cfg_.learning.context_gain;
    const int64_t voxels = int64_t(V_);
    double fired = 0.0, explained = 0.0;
    const bool shape = cfg_.predict_shape > 0.5f; // familiarity by pattern: how well the guess's shape matches
#pragma omp parallel for schedule(dynamic, 64) reduction(+ : fired, explained)
    for (int64_t vi = 0; vi < voxels; ++vi) {
        const size_t v = size_t(vi);
        const float* pi = post + v * C3;
        if (isSilent(pi, C3)) continue;
        float pred[C3] = {};
        forEachLearnedBlock(v, [&](const float* block, size_t src) {
            const float* sq = useOrderTrace ? orderTrace3_.data() + src * C3 : prev + src * C3;
            for (uint32_t a = 0; a < C3; ++a)
                for (uint32_t b = 0; b < C3; ++b) pred[a] += block[size_t(a) * C3 + b] * sq[b];
            if (!ctx3_.empty()) { // what is held predicts too, through the same links
                const float* cs = ctx3_.data() + src * C3;
                if (isFaint(cs)) return;
                for (uint32_t a = 0; a < C3; ++a)
                    for (uint32_t b = 0; b < C3; ++b) pred[a] += kc * block[size_t(a) * C3 + b] * cs[b];
            }
        });
        if (shape) {
            // Each firing voxel: how alike its guess and its firing are (cosine of the channel patterns),
            // weighted by how strongly it fires. Independent of how strong the links are.
            double pp = 0.0, ff = 0.0, pf = 0.0, s = 0.0;
            for (uint32_t a = 0; a < C3; ++a) pp += double(pred[a]) * pred[a], ff += double(pi[a]) * pi[a], pf += double(pred[a]) * pi[a], s += pi[a];
            fired += s;
            if (pp > 0.0 && ff > 0.0) explained += s * std::max(0.0, pf / std::sqrt(pp * ff));
            continue;
        }
        for (uint32_t a = 0; a < C3; ++a) {
            fired += pi[a];
            explained += std::min(pi[a], pred[a]);
        }
    }
    lastSurprise_ = fired > 0.0 ? float(std::clamp(1.0 - explained / fired, 0.0, 1.0)) : lastSurprise_;
    return lastSurprise_;
}

void NeuralCellularMatrix::learn2D(float modulator) {
    if (L2_.empty()) return;
    const float rate = cfg_.learning.sheet_learn * std::clamp(modulator, 0.0f, 1.0f);
    if (rate <= 0.0f) return;
    // After step2D() swapped the buffers, `cur` holds the new state and `next` the previous one.
    const float* post = s2_.cur.data();
    const float* prev = s2_.next.data();
    const float lambda = cfg_.learning.order_gain;
    const int ltdMode = int(std::clamp(cfg_.learning.order_ltd, 0.0f, 2.0f) + 0.5f); // order_ltd: same rule as 3D
    const float ltdScale = std::max(0.0f, cfg_.learning.order_ltd_scale);
    const float oja = std::max(0.0f, cfg_.learning.oja);
    const float budget = std::max(0.0f, cfg_.learning.sheet_budget);
    const float linkMax = std::max(0.0f, cfg_.learning.sheet_link_bound);
    const int64_t cells = int64_t(Q_);
#pragma omp parallel for schedule(dynamic, 256)
    for (int64_t qi = 0; qi < cells; ++qi) {
        const size_t q = size_t(qi);
        if (sheetSkip_[q / SS_]) continue;
        const float* pq = post + q * C2;
        const float* rq = prev + q * C2;
        if (!anyActive(pq, rq, C2)) continue;
        float* blocks = L2_.data() + q * 8 * C2 * C2;
        uint32_t oi = 0;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                if (dy == 0 && dx == 0) continue;
                const size_t qn = sheetNeighbour(q, dy, dx);
                float* block = blocks + size_t(oi++) * C2 * C2;
                if (qn == SIZE_MAX || inhib2_[qn]) continue;
                hebbianBlock<C2>(block, pq, rq, post + qn * C2, prev + qn * C2, 0.0f, 0.0f, rate, lambda, oja, 0.0f,
                                 nullptr, linkMax, ltdMode, ltdScale);
            }
        // Each output channel's total learned input stays within the budget.
        for (uint32_t a = 0; a < C2; ++a) {
            float total = 0.0f;
            for (uint32_t k = 0; k < 8; ++k)
                for (uint32_t b = 0; b < C2; ++b) total += blocks[(size_t(k) * C2 + a) * C2 + b];
            if (total > budget)
                for (uint32_t k = 0; k < 8; ++k)
                    for (uint32_t b = 0; b < C2; ++b) blocks[(size_t(k) * C2 + a) * C2 + b] *= budget / total;
        }
    }
}

// Holding with a brake (settle_cap > 0): while hearing, each field notes how many of its voxels fire;
// in silence it may keep at most settle_cap x that many on, the strongest. A new voxel that joins
// pushes the weakest out, so a recalled word replaces its rivals instead of piling up on them.
void NeuralCellularMatrix::settleCap(float* out, size_t b, size_t e) {
    for (size_t f = b / Vf_; f < kFields && f * Vf_ < e; ++f) {
        const size_t s = std::max(b, f * Vf_), t = std::min(e, (f + 1) * Vf_);
        std::vector<std::pair<float, size_t>> on;
        for (size_t v = s; v < t; ++v) {
            float a = 0.0f;
            for (uint32_t c = 0; c < C3; ++c) a += out[v * C3 + c];
            if (a > 0.0f) on.emplace_back(a, v);
        }
        // settle_fair (review-02): the long-run mean of the heard counts, starting at the target share.
        if (heardMean_[f] <= 0.0) heardMean_[f] = double(std::max(0.0f, cfg_.target_activity)) * double(Vf_);
        if (sensoryOn_) {
            heardActive_[f] = on.size();
            heardMean_[f] += (double(on.size()) - heardMean_[f]) / double(std::max(1.0f, cfg_.learning.average_tau));
            continue;
        }
        // settle_fair 1 (audit-01 finding 2, review-02): the cap follows the brain's usual heard sparsity
        // (settle_cap x the long-run mean of the heard counts), the same for every cue, not the count at
        // the last heard step, so cells the links recruit are not cut because the cue was small.
        const bool fair = cfg_.settle_fair > 0.5f;
        if (!fair && heardActive_[f] == 0) continue; // nothing heard yet: no measure
        const double ref = fair ? heardMean_[f] : double(heardActive_[f]);
        const size_t cap = std::max<size_t>(1, size_t(std::ceil(cfg_.settle_cap * ref)));
        if (on.size() <= cap) continue;
        std::nth_element(on.begin(), on.begin() + cap, on.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
        for (size_t k = cap; k < on.size(); ++k) std::fill(out + on[k].second * C3, out + (on[k].second + 1) * C3, 0.0f);
    }
}

void NeuralCellularMatrix::learnWord(float modulator) {
    if (wordTrace_.empty() || cfg_.settle_bind <= 0.0f) return;
    learnFrom_ = wordTrace_.data();
    learnScale_ = cfg_.settle_bind;
    learn(modulator);
    learnFrom_ = nullptr;
    learnScale_ = 1.0f;
}

void NeuralCellularMatrix::learn(float modulator) {
    ScopeTimer timer_(timeLearn);
    const float rate = cfg_.learning.rate * std::clamp(modulator, 0.0f, 1.0f) * learnScale_;
    if (rate <= 0.0f) return;
    const float lambda = cfg_.learning.order_gain;
    // order_ltd (I-01g, audit-01 finding 3b): 0 = the order term as before; 1/2 = its weakening side x order_ltd_scale.
    const int ltdMode = int(std::clamp(cfg_.learning.order_ltd, 0.0f, 2.0f) + 0.5f);
    const float ltdScale = std::max(0.0f, cfg_.learning.order_ltd_scale);
    // After step3D() swapped the buffers, `cur` holds the new state and `next` the previous one.
    // learnWord: both sides are the word traces, so the whole word is learnt as one moment.
    const float* post = learnFrom_ ? learnFrom_ : s3_.cur.data();
    const float* prev = learnFrom_ ? learnFrom_ : s3_.next.data();
    const float cov = std::clamp(cfg_.learning.covariance, 0.0f, 1.0f);
    const float budget = std::max(0.0f, cfg_.learning.plastic_budget);
    const float oja = std::max(0.0f, cfg_.learning.oja);
    const float hetero = std::clamp(cfg_.learning.hetero_ltd, 0.0f, 1.0f);
    const float consolidate = !links_.hasSlow() ? 0.0f : std::clamp(cfg_.learning.consolidation_rate, 0.0f, 1.0f);
    const float slowBudget = std::max(0.0f, cfg_.learning.consolidated_budget);
    const float linkMax = std::max(0.0f, cfg_.learning.link_bound);
    // Presynaptic budget: each source channel's total outgoing plastic strength, refreshed
    // every 20 learning steps (it changes slowly). A cell already wired strongly into stored
    // memories forms new outgoing links slowly, so new memories recruit fresh cells instead
    // of the cells they share with old ones (pattern separation).
    const float preSoft = std::clamp(cfg_.learning.presynaptic_bound, 0.0f, 1.0f);
    if (preSoft > 0.0f && (preRoom_.size() != V_ * C3 || learnStats_.calls % 20 == 0)) {
        std::vector<double> out(V_ * C3, 0.0);
        for (size_t t = 0; t < V_; ++t)
            forEachLearnedBlock(t, [&](const float* block, size_t src, int kind) {
                if (cfg_.learning.budget_split > 0.5f && kind == 2) return; // split budgets: 4D links leave a cell's outgoing room for words
                double* o = out.data() + src * C3;
                for (uint32_t a = 0; a < C3; ++a)
                    for (uint32_t b = 0; b < C3; ++b) o[b] += block[size_t(a) * C3 + b];
            });
        preRoom_.resize(V_ * C3);
        const float outBudget = std::max(1e-6f, cfg_.learning.plastic_budget);
        for (size_t i = 0; i < V_ * C3; ++i) {
            const float usedShare = std::clamp(float(out[i]) / outBudget, 0.0f, 1.0f);
            preRoom_[i] = 1.0f - preSoft * usedShare;
        }
    }
    // Order with a timing window (STDP): "earlier" is each cell's decaying recent activity
    // instead of only the previous step, so j -> i also forms when i starts a few steps
    // after j. The antisymmetric form cancels the shared current step.
    const bool useOrderTrace = cfg_.learning.order_tau > 0.0f && !learnFrom_;
    auto avgOf = [&](size_t cell) { return cov * average3_[cell]; };
    // Learning at each cell's own level: per 4D cell, how much louder the brain fires than it.
    std::vector<float> levelK;
    const float levelMax = cfg_.learning.level_learn;
    if (levelMax > 0.0f && lattice_) {
        const size_t cells = cellGain_.size();
        std::vector<double> sum(cells, 0.0);
        std::vector<uint32_t> cnt(cells, 0);
        double all = 0.0;
        uint64_t allN = 0;
        for (size_t u = 0; u < V_; ++u) {
            const float* c = post + u * C3;
            float m = 0.0f;
            for (uint32_t k = 0; k < C3; ++k) m = std::max(m, c[k]);
            if (m <= 0.0f) continue;
            sum[gainOf(u)] += m;
            ++cnt[gainOf(u)];
            all += m;
            ++allN;
        }
        const double brain = allN ? all / double(allN) : 0.0;
        levelK.assign(cells, 1.0f);
        for (size_t k = 0; k < cells; ++k)
            if (cnt[k] && brain > 0.0) levelK[k] = float(std::max(1.0, brain / (sum[k] / cnt[k])));
    }
    auto levelOf = [&](size_t a, size_t b) {
        return levelK.empty() ? 1.0f : std::min(levelMax, std::max(1.0f, levelK[gainOf(a)] * levelK[gainOf(b)]));
    };

    const int64_t voxels = int64_t(V_);
    double change = 0.0, scaled = 0.0;
    uint64_t learners = 0;
    const float pruneK = std::max(0.0f, cfg_.learning.prune);
    double pruned = 0.0;
#pragma omp parallel for schedule(dynamic, 64) reduction(+ : change, scaled, learners, pruned)
    for (int64_t vi = 0; vi < voxels; ++vi) {
        const size_t v = size_t(vi);
        LinkStore::Hold hold(links_); // the voxel's blocks stay unpacked through all passes of this step
        const float* pi = post + v * C3;
        const float* qi = useOrderTrace ? orderTrace3_.data() + v * C3 : prev + v * C3;
        const bool predictive = cfg_.learning.predictive > 0.0f;
        // Hebbian: only active cells change their incoming connections. Predictive: a silent cell
        // learns too when its links predicted firing that did not come.
        float err[C3] = {};
        if (predictive) {
            const bool learn4DNow = !lattice_ || tick4_ || cfg_.lattice_hold < 0.5f;
            float pred[C3] = {};
            bool any = false;
            forEachLearnedBlock(v, [&](float* block, size_t src) {
                const float* sq = useOrderTrace ? orderTrace3_.data() + src * C3 : prev + src * C3;
                if (isSilent(sq, C3)) return;
                any = true;
                for (uint32_t a = 0; a < C3; ++a)
                    for (uint32_t b = 0; b < C3; ++b) pred[a] += block[size_t(a) * C3 + b] * sq[b];
            }, learn4DNow);
            const float g = cfg_.learning.predictive_gain;
            bool wrong = false;
            for (uint32_t a = 0; a < C3; ++a) {
                err[a] = pi[a] - g * pred[a];
                wrong = wrong || std::fabs(err[a]) > 1e-6f;
            }
            if (!any || !wrong) continue; // nothing to learn from: no earlier input, or all predicted
        } else if (!anyActive(pi, qi, C3)) {
            continue;
        }
        if (memoryPause_ && v / Vf_ == 1) continue; // field roles: the Memory field pauses across a word boundary
        ++learners;

        // Each output channel's memory load (share of its learned-input budget in use), for
        // pattern separation at storage.
        if (!usage3_.empty()) {
            float used[C3] = {};
            forEachLearnedBlock(v, [&](float* block, size_t) {
                for (uint32_t a = 0; a < C3; ++a)
                    for (uint32_t b = 0; b < C3; ++b) used[a] += block[size_t(a) * C3 + b];
            });
            for (uint32_t a = 0; a < C3; ++a) {
                const float freeShare = budget > 0.0f ? std::clamp(1.0f - used[a] / budget, 0.0f, 1.0f) : 0.0f;
                usage3_[v * C3 + a] = 1.0f - freeShare;
            }
        }

        // Familiarity: how much of this voxel's firing its learned links already predict.
        float vrate = rate;
        // Acetylcholine raises learning where the input is new; familiar areas learn less (ach_learn).
        if (!achArea_.empty()) vrate *= 1.0f - std::clamp(cfg_.ach_learn, 0.0f, 1.0f) * (1.0f - achArea_[lattice_ ? cell4Of(v) : v / Vf_]);
        if (cfg_.familiarity > 0.0f) {
            float pred[C3] = {};
            forEachLearnedBlock(v, [&](float* block, size_t src) {
                const float* sq = useOrderTrace ? orderTrace3_.data() + src * C3 : prev + src * C3;
                for (uint32_t a = 0; a < C3; ++a)
                    for (uint32_t b = 0; b < C3; ++b) pred[a] += block[size_t(a) * C3 + b] * sq[b];
            });
            float fired = 0.0f, explained = 0.0f;
            for (uint32_t a = 0; a < C3; ++a) {
                fired += pi[a];
                explained += std::min(pi[a], pred[a]);
            }
            const float f = fired > 0.0f ? std::clamp(explained / fired, 0.0f, 1.0f) : 0.0f;
            vrate = rate * std::max(0.0f, 1.0f - cfg_.familiarity * f);
        }
        // One pass over the learned blocks does what used to be separate passes (each block's
        // update depends only on itself, so the result is the same, number for number):
        //   Hebbian learning (inhibitory connections and self-persistence are not visited: they stay
        //   fixed; the 4D-lattice links learn on 4D steps), then held clues through the same links
        //   (what a source fired a few words ago, its slow trace above its present firing, before
        //   what this voxel fires now), then the row totals for synaptic scaling and the
        //   consolidated share that protection keeps.
        const bool learn4D = !lattice_ || tick4_ || cfg_.lattice_hold < 0.5f;
        const bool ctxOn = !ctx3_.empty() && cfg_.learning.context_learn > 0.0f;
        const float kc = vrate * cfg_.learning.context_learn;
        const float prot = consolidate > 0.0f ? std::clamp(cfg_.learning.protect, 0.0f, 1.0f) : 0.0f;
        // Budgets (budget_split): each kind of link (near 3D, long-range, 4D, cue route) has its own
        // budget per output channel, so one kind cannot squeeze out another; otherwise one budget for all.
        // With budget_grow a channel's budget grows where its links keep asking for more (use), up to budget_max.
        const bool splitB = cfg_.learning.budget_split > 0.5f;
        constexpr int KB = 4;
        float totalK[KB][C3] = {};
        float keptK[KB][C3] = {};
        forEachLearnedBlock(v, [&](float* block, size_t src, int kind) {
            const int kb = splitB ? std::clamp(kind, 0, KB - 1) : 0;
            const bool is4D = lattice_ && kind == 2;
            if (!is4D || learn4D) {
                const float lv = levelOf(v, src);
                const float* sp = post + src * C3;
                const float* sq = useOrderTrace ? orderTrace3_.data() + src * C3 : prev + src * C3;
                if (predictive)
                    change += predictiveBlock<C3>(block, err, sq, vrate * cfg_.learning.predictive,
                                                  preSoft > 0.0f ? preRoom_.data() + src * C3 : nullptr, linkMax);
                else
                    change += hebbianBlock<C3>(block, pi, qi, sp, sq, avgOf(v), avgOf(src), vrate * lv, lambda,
                                                oja, hetero, preSoft > 0.0f ? preRoom_.data() + src * C3 : nullptr, linkMax,
                                                ltdMode, ltdScale);
                const float* cs = ctxOn ? ctx3_.data() + src * C3 : nullptr;
                if (cs && !isFaint(cs)) {
                    for (uint32_t a = 0; a < C3; ++a) {
                        if (pi[a] <= 0.0f) continue;
                        for (uint32_t b = 0; b < C3; ++b) {
                            const float d = cs[b] - sp[b];
                            if (d <= 0.0f) continue;
                            float& wv = block[size_t(a) * C3 + b];
                            const float room = linkMax > 0.0f ? std::max(0.0f, 1.0f - wv / linkMax) : 1.0f;
                            wv += kc * lv * pi[a] * d * room;
                        }
                    }
                }
            }
            // Synaptic scaling caps each output channel's total learned excitatory input (Oja's term
            // alone cannot bound a cell whose output saturates and competes); protecting what is
            // learned keeps the consolidated share of each link out of the scaling.
            for (uint32_t a = 0; a < C3; ++a)
                for (uint32_t b = 0; b < C3; ++b) totalK[kb][a] += block[size_t(a) * C3 + b];
            if (prot > 0.0f)
                if (const float* sl = slowOf(block))
                    for (size_t i = 0; i < size_t(C3) * C3; ++i) keptK[kb][i / C3] += prot * std::min(block[i], sl[i]);
        });
        float factorK[KB][C3];
        bool scale = false, keepK[KB][C3];
        for (int kb = 0; kb < KB; ++kb)
            for (uint32_t a = 0; a < C3; ++a) factorK[kb][a] = 1.0f, keepK[kb][a] = false;
        for (int kb = 0; kb < (splitB ? KB : 1); ++kb)
            for (uint32_t a = 0; a < C3; ++a) {
                float bud = budget * (splitB && kb == 2 ? cfg_.learning.budget_4d_share : 1.0f);
                if (!budgetGrow_.empty()) { // grown with use: where links keep asking for more than they have
                    float& g = budgetGrow_[(v * C3 + a) * KB + size_t(kb)];
                    if (totalK[kb][a] > bud * g)
                        g = std::min(std::max(1.0f, cfg_.learning.budget_max), g + cfg_.learning.budget_grow * (totalK[kb][a] / (bud * g) - 1.0f));
                    bud *= g;
                }
                const float t = totalK[kb][a], kp = keptK[kb][a];
                keepK[kb][a] = prot > 0.0f && t > bud && kp < bud && t > kp;
                factorK[kb][a] = t > bud ? (keepK[kb][a] ? (bud - kp) / (t - kp) : bud / t) : 1.0f;
                scale = scale || factorK[kb][a] < 1.0f;
                scaled += double(t) * (1.0 - double(factorK[kb][a]));
            }
        // Scaling, then consolidation (the slow part follows the fast part upward), in one pass.
        if (scale || consolidate > 0.0f) {
            float slowTotal[C3] = {};
            forEachLearnedBlock(v, [&](float* block, size_t, int kind) {
                const int kb = splitB ? std::clamp(kind, 0, KB - 1) : 0;
                const float* factor = factorK[kb];
                const bool* keep = keepK[kb];
                if (scale) {
                    if (prot > 0.0f) {
                        const float* sl = slowOf(block);
                        for (size_t i = 0; i < size_t(C3) * C3; ++i) {
                            const uint32_t a = uint32_t(i / C3);
                            if (factor[a] >= 1.0f) continue;
                            const float k = keep[a] && sl ? prot * std::min(block[i], sl[i]) : 0.0f;
                            block[i] = k + (block[i] - k) * factor[a];
                        }
                    } else {
                        for (uint32_t a = 0; a < C3; ++a)
                            if (factor[a] < 1.0f)
                                for (uint32_t b = 0; b < C3; ++b) block[size_t(a) * C3 + b] *= factor[a];
                    }
                }
                if (consolidate > 0.0f) {
                    float* slow = slowOf(block);
                    if (!slow) return; // blocks without a slow part (learned cue route)
                    for (size_t i = 0; i < size_t(C3) * C3; ++i) {
                        if (block[i] > slow[i]) slow[i] += consolidate * (block[i] - slow[i]);
                        slowTotal[i / C3] += slow[i];
                    }
                }
            });
            if (consolidate > 0.0f) {
                float slowFactor[C3];
                bool slowScale = false;
                for (uint32_t a = 0; a < C3; ++a) {
                    slowFactor[a] = slowTotal[a] > slowBudget ? slowBudget / slowTotal[a] : 1.0f;
                    slowScale = slowScale || slowFactor[a] < 1.0f;
                }
                if (slowScale)
                    forEachLearnedBlock(v, [&](float* block, size_t) {
                        if (float* sb = slowOf(block))
                            for (uint32_t a = 0; a < C3; ++a)
                                if (slowFactor[a] < 1.0f)
                                    for (uint32_t b = 0; b < C3; ++b) sb[size_t(a) * C3 + b] *= slowFactor[a];
                    });
            }
        }
        // Pruning: links far below the channel's typical link are background noise, not memory.
        if (pruneK > 0.0f)
            forEachLearnedBlock(v, [&](float* block, size_t) {
                float* sl = slowOf(block);
                for (size_t i = 0; i < size_t(C3) * C3; ++i) {
                    const float w = block[i] + (sl ? sl[i] : 0.0f);
                    if (w > 0.0f && w < pruneK) {
                        block[i] = 0.0f;
                        if (sl) sl[i] = 0.0f;
                        pruned += 1.0;
                    }
                }
            });
    }
    pruned_ += pruned;
    // Assembly inhibition: for every voxel (silent ones too) and long-range partner: a partner
    // firing while the voxel is silent strengthens the inhibitory weight, firing together weakens it.
    if (!asmInh_.empty()) {
        const float eta = cfg_.learning.assembly_inhibition * std::clamp(modulator, 0.0f, 1.0f);
        const float wMax = std::max(0.0f, cfg_.learning.assembly_max);
        const uint32_t KL = cfg_.long_range_links;
        auto strongestOf = [&](size_t u) {
            float m = 0.0f;
            for (uint32_t c = 0; c < C3; ++c) m = std::max(m, post[u * C3 + c]);
            return m;
        };
#pragma omp parallel for schedule(static)
        for (int64_t vi = 0; vi < voxels; ++vi) {
            const size_t v = size_t(vi);
            const float self = strongestOf(v);
            for (uint32_t l = 0; l < KL; ++l) {
                const size_t t = lrTarget_[v * KL + l];
                if (inhib3_[t]) continue;
                const float pre = strongestOf(t);
                if (pre <= 0.0f) continue;
                float& w = asmInh_[v * KL + l];
                w = std::clamp(self > 0.0f ? w - eta * pre * self : w + eta * pre, 0.0f, wMax);
            }
        }
    }
    // Inner-level learning (paths 1 and 2), in every voxel that fires.
    if (!innerLearned_.empty()) {
        const float* s2 = s2_.cur.data();
        const size_t SS = SS_, J = SS * C2;
        const float baseRate = std::max(0.0f, cfg_.learning.inner_rate) * std::clamp(modulator, 0.0f, 1.0f);
        const float period = cfg_.learning.inner_period;
        const float downBudget = std::max(0.0f, cfg_.learning.inner_down_budget);
#pragma omp parallel for schedule(dynamic, 64)
        for (int64_t vi = 0; vi < voxels; ++vi) {
            const size_t v = size_t(vi);
            const float* a = post + v * C3;
            if (isSilent(a, C3) || baseRate <= 0.0f) continue;
            const float r = period > 0.0f ? baseRate / (1.0f + innerLearned_[v] / period) : baseRate;
            const float* x = s2 + v * J;
            float firing = 0.0f;
            for (uint32_t c = 0; c < C3; ++c) firing += a[c];
            innerLearned_[v] += firing;
            // Each weight's change depends only on itself, so chunk by chunk is the same, number for
            // number; a chunk not yet learned whose sheet cell is silent stays exactly zero.
            float xs = 0.0f;
            if (innerUp_)
                for (size_t j = 0; j < J; ++j) xs += x[j];
            float* chunks = inner_.open(v); // the voxel's chunks unpacked; packed back below
            for (size_t cell = 0; cell < SS; ++cell) {
                const float* xc = x + cell * C2;
                float* ch = chunks + cell * 2 * LinkStore::kBlock;
                if (!inner_.view(v, uint32_t(cell)).n) {
                    bool any = false;
                    for (uint32_t b = 0; b < C2; ++b) any = any || xc[b] != 0.0f;
                    if (!any) continue;
                }
                if (innerUp_ && xs > 0.0f)
                    for (uint32_t c = 0; c < C3; ++c) {
                        if (a[c] <= 0.0f) continue;
                        float* w = ch + size_t(c) * C2;
                        const float k = r * a[c];
                        for (uint32_t b = 0; b < C2; ++b) w[b] += k * (xc[b] / xs - w[b]);
                    }
                if (innerDown_)
                    for (uint32_t b = 0; b < C2; ++b) { // sheet cell's channel b
                        float* w = ch + kInnerDown + size_t(b) * C3;
                        for (uint32_t c = 0; c < C3; ++c)
                            if (a[c] > 0.0f) w[c] += r * a[c] * (xc[b] - w[c]);
                        if (downBudget > 0.0f) { // fair share: the cell's total learned input stays within the budget
                            float total = 0.0f;
                            for (uint32_t c = 0; c < C3; ++c) total += std::max(0.0f, w[c]);
                            if (total > downBudget)
                                for (uint32_t c = 0; c < C3; ++c) w[c] *= downBudget / total;
                        }
                    }
            }
            inner_.close(true);
        }
    }
    learnStats_.calls += 1;
    if (memoryPause_) --memoryPause_;
    learnStats_.learners += learners;
    learnStats_.change += change;
    learnStats_.scaled += scaled;

    // Sheet modulation (spec Section 2C): the voxel's C2 x C2 matrix maps each of its
    // sheet cells' previous state to its next input, so it learns from pairs
    // (previous state -> current state), averaged over the sheet, with Oja's bound and
    // the same synaptic-scaling budget as every other plastic connection. (Uncapped, it
    // grew until the sheets sustained their own activity and pulled memories together.)
    const float modRate = std::max(0.0f, cfg_.learning.modulation_rate);
    if (modRate > 0.0f) {
        const float* s2 = s2_.cur.data();
        const float* s2prev = s2_.next.data();
        const size_t SS = SS_;
        const float sheetRate = rate * modRate / float(SS);
#pragma omp parallel for schedule(dynamic, 64)
        for (int64_t vi = 0; vi < voxels; ++vi) {
            const size_t v = size_t(vi);
            float* M = M2_.data() + v * C2 * C2;
            bool touched = false;
            for (size_t cell = 0; cell < SS; ++cell) {
                const float* post2 = s2 + (v * SS + cell) * C2;
                const float* pre2 = s2prev + (v * SS + cell) * C2;
                for (uint32_t a = 0; a < C2; ++a) {
                    const float pa = post2[a];
                    if (pa == 0.0f) continue;
                    touched = true;
                    float* row = M + size_t(a) * C2;
                    for (uint32_t b = 0; b < C2; ++b)
                        row[b] = std::max(0.0f, row[b] + sheetRate * (pa * pre2[b] - oja * pa * pa * row[b]));
                }
            }
            if (!touched) continue;
            for (uint32_t a = 0; a < C2; ++a) {
                float* row = M + size_t(a) * C2;
                float total = 0.0f;
                for (uint32_t b = 0; b < C2; ++b) total += row[b];
                if (total > budget)
                    for (uint32_t b = 0; b < C2; ++b) row[b] *= budget / total;
            }
        }
    }
}

double NeuralCellularMatrix::plasticFlow(const std::vector<double>& from, const std::vector<double>& to) {
    if (from.size() != V_ * C3 || to.size() != V_ * C3) return 0.0;
    double nf = 0.0, nt = 0.0;
    for (size_t i = 0; i < from.size(); ++i) {
        nf += from[i] * from[i];
        nt += to[i] * to[i];
    }
    if (nf <= 0.0 || nt <= 0.0) return 0.0;
    double flow = 0.0;
    for (size_t v = 0; v < V_; ++v) {
        const double* ti = to.data() + v * C3;
        bool any = false;
        for (uint32_t a = 0; a < C3; ++a) any = any || ti[a] != 0.0;
        if (!any) continue;
        forEachLearnedBlock(v, [&](const float* block, size_t src) {
            const double* fj = from.data() + src * C3;
            for (uint32_t a = 0; a < C3; ++a) {
                if (ti[a] == 0.0) continue;
                for (uint32_t b = 0; b < C3; ++b) flow += ti[a] * double(block[size_t(a) * C3 + b]) * fj[b];
            }
        });
    }
    return flow / std::sqrt(nf * nt);
}

double NeuralCellularMatrix::totalPlasticStrength() const {
    double total = 0.0;
    // In the old order (near, long-range, 4D; voxel by voxel; link by link); a link not stored adds nothing.
    const uint32_t from[3] = {0, longB_, h4B_}, to[3] = {longB_, h4B_, h4B_ + hBlocks_};
    for (int k = 0; k < 3; ++k)
        for (size_t v = 0; v < V_; ++v)
            for (uint32_t b = from[k]; b < to[k]; ++b) {
                const LinkStore::View x = links_.view(v, b);
                for (uint32_t q = 0; q < x.n; ++q) total += x.fast[q];
            }
    return total;
}

void NeuralCellularMatrix::clearActivity() {
    for (LevelState* s : {&s1_, &s2_, &s3_}) {
        std::fill(s->cur.begin(), s->cur.end(), 0.0f);
        std::fill(s->next.begin(), s->next.end(), 0.0f);
    }
    std::fill(fatigue2_.begin(), fatigue2_.end(), 0.0f);
    std::fill(fatigue3_.begin(), fatigue3_.end(), 0.0f);
    std::fill(linkRes_.begin(), linkRes_.end(), 1.0f);
    std::fill(mismatch3_.begin(), mismatch3_.end(), -1.0f);
    std::fill(reset3_.begin(), reset3_.end(), 0.0f);
    std::fill(orderTrace3_.begin(), orderTrace3_.end(), 0.0f);
    std::fill(ctx3_.begin(), ctx3_.end(), 0.0f);
    std::fill(fbTrace_.begin(), fbTrace_.end(), 0.0f);
    std::fill(hold4Ctx_.begin(), hold4Ctx_.end(), 0.0f);
    std::fill(lineQuietCur_.begin(), lineQuietCur_.end(), uint8_t(1));
    std::fill(lineQuietNext_.begin(), lineQuietNext_.end(), uint8_t(1));
    std::fill(sheetQuietCur_.begin(), sheetQuietCur_.end(), uint8_t(1));
    std::fill(sheetQuietNext_.begin(), sheetQuietNext_.end(), uint8_t(1));
}

double NeuralCellularMatrix::motorOverlap(const std::vector<uint32_t>& fingerprint) const {
    if (fingerprint.empty()) return 0.0;
    const float level = cfg_.level1.active_level;
    size_t hits = 0;
    for (uint32_t s : fingerprint) {
        if (s >= motorQ_.size()) continue;
        const float* cell = s1_.cur.data() + (size_t(motorQ_[s]) * L_ + (L_ - 1)) * C1;
        float sum = 0.0f;
        for (uint32_t c = 0; c < C1; ++c) sum += cell[c];
        if (sum / float(C1) >= level) ++hits;
    }
    return double(hits) / double(fingerprint.size());
}

MatrixStats NeuralCellularMatrix::computeStats(bool voxelOnly) const {
    MatrixStats st;
    auto levelStats = [](const AVec<float>& state, size_t cellsPerField, uint32_t channels, float level) {
        LevelStats ls;
        for (uint32_t f = 0; f < kFields; ++f) {
            double active = 0.0, total = 0.0;
            const int64_t begin = int64_t(size_t(f) * cellsPerField);
            const int64_t end = begin + int64_t(cellsPerField);
#pragma omp parallel for reduction(+ : active, total) schedule(dynamic, 256)
            for (int64_t i = begin; i < end; ++i) {
                const float* cell = state.data() + size_t(i) * channels;
                float sum = 0.0f, strongest = 0.0f;
                for (uint32_t c = 0; c < channels; ++c) {
                    sum += cell[c];
                    strongest = std::max(strongest, cell[c]);
                }
                total += sum;
                // A cell counts as active when its strongest channel is: with competition
                // inside the cell only a few channels fire, so the mean over all is always low.
                if (strongest >= level) active += 1.0;
            }
            ls.active_fraction[f] = active / double(cellsPerField);
            ls.mean[f] = total / (double(cellsPerField) * channels);
        }
        return ls;
    };
    st.voxel = levelStats(s3_.cur, V_ / kFields, C3, cfg_.level3.active_level);
    if (voxelOnly) return st;
    st.line = levelStats(s1_.cur, P_ / kFields, C1, cfg_.level1.active_level);
    st.sheet = levelStats(s2_.cur, Q_ / kFields, C2, cfg_.level2.active_level);
    return st;
}

void NeuralCellularMatrix::state(StateFile& st) {
    // Layout and fixed wiring must match: sizes, seed and a fingerprint of the random weights.
    uint64_t layout[6] = {V_, Q_, P_, cfg_.seed, cfg_.long_range_links, SS_};
    uint64_t saved[6] = {layout[0], layout[1], layout[2], layout[3], layout[4], layout[5]};
    st.value(saved);
    double fp = 0.0;
    for (float x : U2_) fp += double(x);
    for (uint32_t t : lrTarget_) fp += double(t) * 1e-9;
    double savedFp = fp;
    st.value(savedFp);
    if (!st.writing) {
        for (int i = 0; i < 6; ++i)
            if (saved[i] != layout[i]) throw std::runtime_error("state file: brain layout or seed differs");
        if (savedFp != fp) throw std::runtime_error("state file: fixed wiring differs");
    }
    for (LevelState* s : {&s1_, &s2_, &s3_}) {
        st.vec(s->cur, "state");
        st.vec(s->next, "state");
        st.vec(s->theta, "thresholds");
    }
    st.vec(drive2_, "drive2");
    st.vec(drive3_, "drive3");
    st.vec(diagPlastic3_, "diag");
    st.vec(diagInput3_, "diag");
    st.vec(asmInh_, "assembly inhibition");
    st.vec(usage3_, "usage");
    if (wsLinks_) stateCue(st);
    else st.vec(WS_, "cue route");
    st.vec(diagSource3_, "diag sources");
    st.vec(fatigue2_, "fatigue2");
    st.vec(fatigue3_, "fatigue3");
    st.vec(average3_, "average3");
    st.vec(lineQuietCur_, "line flags");
    st.vec(lineQuietNext_, "line flags");
    st.vec(preRoom_, "presynaptic room");
    st.vec(sheetQuietCur_, "sheet flags");
    st.vec(sheetQuietNext_, "sheet flags");
    st.vec(sheetSkip_, "sheet flags");
    st.vec(orderTrace3_, "order trace");
    st.vec(chanTheta3_, "channel thresholds");
    if (!st.hashing) st.value(learnStats_); // a diagnostic total (its summing order varies with threads)
    st.value(modulator_);
    st.value(fieldGain_);
    st.vec(cellGain_, "4D cell gains");
    st.vec(hold4Fixed_, "4D drive");
    st.vec(hold4Learned_, "4D drive");
    if (!hold4Out_.empty()) st.vec(hold4Out_, "4D outward drive"); // only brains that split it
    st.value(tick4_);
    st.value(memoryPause_);
    st.value(noiseStep_);
    const uint32_t K4 = hBlocks_;
    links_.stateKind(st, "W3", 0, 27, false); // the full (dense) layout, as before
    links_.stateKind(st, "WL", longB_, h4B_ - longB_, false);
    links_.stateKind(st, "H", h4B_, K4, false);
    links_.stateKind(st, "S3", 0, 27, true);
    links_.stateKind(st, "SL", longB_, h4B_ - longB_, true);
    links_.stateKind(st, "SH", h4B_, K4, true);
    if (!st.writing) {
        links_.finishLoad();
        if (wsLinks_) { // the cue route read earlier joins its voxels now
            for (size_t v = 0; v < wsLoad_.size(); ++v) {
                if (wsLoad_[v].empty()) continue;
                float* ws = links_.open(v);
                for (const auto& [i, x] : wsLoad_[v])
                    ws[size_t(wsB_ + i / LinkStore::kBlock) * 2 * LinkStore::kBlock + i % LinkStore::kBlock] = x;
                links_.close(true);
            }
            wsLoad_.clear();
            wsLoad_.shrink_to_fit();
        }
    }
    st.vec(M2_, "M2");
    stateInner(st, false);
    stateInner(st, true);
    st.vec(innerLearned_, "inner learned");
    st.vec(L2_, "sheet links");
    st.vec(parentShare2_, "parent share");
    mt1_.state(st);
    mt2_.state(st);
    mt3_.state(st);
    st.vec(sensoryDrive_, "sensory drive");
    st.vec(motorDrive_, "motor drive");
    st.value(sensoryOn_);
    st.value(motorOn_);
    if (!ctx3_.empty()) { // only brains that hold clues (older brains load unchanged)
        st.vec(ctx3_, "held clues");
        st.vec(hold4Ctx_, "held clues 4D");
    }
    if (soma_.on()) soma_.state(st); // only brains with the somatic network
    if (!fbTrace_.empty()) st.vec(fbTrace_, "right/wrong trace"); // only brains that learn from right and wrong
    // Parts added later (loop guard, vigilance, engram allocation): each with its own tag, so a
    // brain saved with or without any of them loads under settings that have or lack them (a part
    // the file lacks starts fresh; a part the settings lack is read past). Brains without them
    // save nothing here, as before.
    enum : uint32_t { kTagLinkRes = 0x4C524553, kTagVigil = 0x56494731, kTagAlloc = 0x414C4C31, kTagBudget = 0x42554431, kTagHomeo = 0x484F4D31, kTagAch = 0x41434831 };
    if (st.writing) {
        uint32_t tag;
        if (!linkRes_.empty()) tag = kTagLinkRes, st.value(tag), st.vec(linkRes_, "link resources");
        if (!mismatch3_.empty()) tag = kTagVigil, st.value(tag), st.vec(mismatch3_, "mismatch"), st.vec(reset3_, "resets");
        if (!excit3_.empty()) tag = kTagAlloc, st.value(tag), st.vec(excit3_, "excitability"), st.value(allocStep_);
        if (!budgetGrow_.empty()) tag = kTagBudget, st.value(tag), st.vec(budgetGrow_, "grown budgets");
        if (!homeo3_.empty()) tag = kTagHomeo, st.value(tag), st.vec(homeo2_, "slow activity 2D"), st.vec(homeo3_, "slow activity 3D");
        if (!achArea_.empty()) tag = kTagAch, st.value(tag), st.vec(achArea_, "acetylcholine");
    } else {
        for (;;) {
            const uint32_t next = st.peekTag();
            if (next != kTagLinkRes && next != kTagVigil && next != kTagAlloc && next != kTagBudget && next != kTagHomeo && next != kTagAch) break; // not one of these parts
            uint32_t tag = 0;
            st.value(tag);
            AVec<float> skip;
            uint64_t skipStep = 0;
            if (tag == kTagLinkRes) st.vec(linkRes_.empty() ? skip : linkRes_, "link resources");
            else if (tag == kTagVigil) {
                st.vec(mismatch3_.empty() ? skip : mismatch3_, "mismatch");
                skip.clear();
                st.vec(reset3_.empty() ? skip : reset3_, "resets");
            } else if (tag == kTagAlloc) {
                st.vec(excit3_.empty() ? skip : excit3_, "excitability");
                st.value(excit3_.empty() ? skipStep : allocStep_);
            }
            std::vector<float> skipV;
            if (tag == kTagBudget) st.vec(budgetGrow_.empty() ? skipV : budgetGrow_, "grown budgets");
            else if (tag == kTagHomeo) {
                st.vec(homeo2_.empty() ? skipV : homeo2_, "slow activity 2D");
                skipV.clear();
                st.vec(homeo3_.empty() ? skipV : homeo3_, "slow activity 3D");
            } else if (tag == kTagAch) st.vec(achArea_.empty() ? skipV : achArea_, "acetylcholine");
        }
    }
}

// The learned cue route (Pharmakon, in links_) in the dense layout of the old array: per voxel, its
// spreadK_ blocks. Loading keeps the non-zero links aside until links_ is loaded (it comes later).
void NeuralCellularMatrix::stateCue(StateFile& st) {
    const size_t K = size_t(spreadK_) * LinkStore::kBlock;
    uint64_t n = uint64_t(V_) * K;
    st.value(n);
    if (!st.writing && n != uint64_t(V_) * K) throw std::runtime_error("state file: size of cue route differs");
    std::vector<float> buf(K);
    if (!st.writing) wsLoad_.assign(V_, {});
    for (size_t v = 0; v < V_; ++v) {
        if (st.writing) {
            std::fill(buf.begin(), buf.end(), 0.0f);
            for (uint32_t l = 0; l < spreadK_; ++l) {
                const LinkStore::View x = links_.view(v, wsB_ + l);
                float* b = buf.data() + size_t(l) * LinkStore::kBlock;
                if (x.n && !x.pos) std::memcpy(b, x.fast, LinkStore::kBlock * sizeof(float));
                else
                    for (uint32_t q = 0; q < x.n; ++q) b[x.pos[q]] = x.fast[q];
            }
            st.bytes(buf.data(), K * sizeof(float));
        } else {
            st.bytes(buf.data(), K * sizeof(float));
            for (size_t i = 0; i < K; ++i) {
                uint32_t u;
                std::memcpy(&u, &buf[i], 4);
                if (u) wsLoad_[v].emplace_back(uint32_t(i), buf[i]);
            }
        }
    }
}

// The inner chunks in the dense layout of the old arrays (an empty vector when that path is off):
// up [v][c][cell][b], down [v][cell][b][c].
void NeuralCellularMatrix::stateInner(StateFile& st, bool down) {
    const bool on = down ? innerDown_ : innerUp_;
    const size_t J = SS_ * C2, per = size_t(C3) * J;
    uint64_t n = on ? uint64_t(V_) * per : 0;
    st.value(n);
    const char* what = down ? "inner down" : "inner up";
    std::vector<float> buf(per);
    if (!on) {
        if (!st.writing && n != 0) { // saved by a brain with this path on: read past it
            for (uint64_t left = n; left;) {
                const size_t m = size_t(std::min<uint64_t>(left, per));
                st.bytes(buf.data(), m * sizeof(float));
                left -= m;
            }
        }
        return;
    }
    if (!st.writing && n != uint64_t(V_) * per) throw std::runtime_error(std::string("state file: size of ") + what + " differs");
    auto at = [&](size_t cell, uint32_t c, uint32_t b) { // place in the voxel's dense layout
        return down ? (cell * C2 + b) * C3 + c : size_t(c) * J + cell * C2 + b;
    };
    for (size_t v = 0; v < V_; ++v) {
        float* chunks = inner_.open(v); // the voxel's chunks unpacked
        if (st.writing) {
            for (size_t cell = 0; cell < SS_; ++cell) {
                const float* ch = chunks + cell * 2 * LinkStore::kBlock;
                for (uint32_t c = 0; c < C3; ++c)
                    for (uint32_t b = 0; b < C2; ++b)
                        buf[at(cell, c, b)] = down ? ch[kInnerDown + size_t(b) * C3 + c] : ch[size_t(c) * C2 + b];
            }
            st.bytes(buf.data(), per * sizeof(float));
            inner_.close(false);
        } else {
            st.bytes(buf.data(), per * sizeof(float));
            for (size_t cell = 0; cell < SS_; ++cell) {
                float* ch = chunks + cell * 2 * LinkStore::kBlock;
                for (uint32_t c = 0; c < C3; ++c)
                    for (uint32_t b = 0; b < C2; ++b)
                        (down ? ch[kInnerDown + size_t(b) * C3 + c] : ch[size_t(c) * C2 + b]) = buf[at(cell, c, b)];
            }
            inner_.close(true);
        }
    }
}

std::string NeuralCellularMatrix::driveReport() {
    // Where each field's input comes from, now: for the voxels that fire, the input arriving through each
    // kind of link (fixed 4D scaffold and learned links, split by direction: sideways = same field,
    // forward = from the field nearer the senses, back = from the field further away; learned 3D near
    // and long-range links). Summed over channels, per field.
    enum { kSideF, kFwdF, kBackF, kSideL, kFwdL, kBackL, kNearL, kLongL, kParts };
    std::vector<std::array<double, kParts>> acc(kFields);
    for (auto& a : acc) a.fill(0.0);
    std::vector<double> nfire(kFields, 0.0);
    const float* s3 = s3_.cur.data();
    const uint32_t N = N_;
    for (size_t v = 0; v < V_; ++v) {
        if (isSilent(s3 + v * C3, C3)) continue;
        const uint32_t f = uint32_t(v / Vf_);
        nfire[f] += 1.0;
        auto& a = acc[f];
        if (lattice_) {
            const uint32_t x = uint32_t(v % N), y = uint32_t((v / N) % N), z = uint32_t((v / (size_t(N) * N)) % N);
            for (uint32_t k = 0; k < hBlocks_; ++k) {
                const size_t vg = lattice4Partner(x, y, z, f, k);
                if (vg == SIZE_MAX || inhib3_[vg]) continue;
                double t = 0.0;
                for (uint32_t c = 0; c < C3; ++c) t += s3[vg * C3 + c];
                const uint32_t g = uint32_t(vg / Vf_);
                a[g == f ? kSideF : g < f ? kFwdF : kBackF] += cfg_.rule.lattice_link * latScale_[k] * t;
            }
        }
        forEachLearnedBlock(v, [&](const float* block, size_t src, int kind) {
            const float* q = s3 + src * C3;
            double t = 0.0;
            for (uint32_t r = 0; r < C3; ++r)
                for (uint32_t c = 0; c < C3; ++c) t += double(block[size_t(r) * C3 + c]) * q[c];
            const uint32_t g = uint32_t(src / Vf_);
            if (kind == 2) a[g == f ? kSideL : g < f ? kFwdL : kBackL] += t * (g > f ? cfg_.lattice_back : g == f ? cfg_.lattice_side : 1.0);
            else if (kind == 0) a[kNearL] += t;
            else if (kind == 1) a[kLongL] += t;
        });
    }
    static const char* names[kParts] = {"side_fixed", "fwd_fixed", "back_fixed", "side_learned", "fwd_learned", "back_learned", "near3d_learned", "long_learned"};
    std::string j = "{\"fields\":[";
    for (uint32_t f = 0; f < kFields; ++f) {
        j += (f ? ",{" : "{") + std::string("\"firing\":") + std::to_string(int(nfire[f]));
        for (int p = 0; p < kParts; ++p) {
            char b[64];
            std::snprintf(b, sizeof b, ",\"%s\":%.3f", names[p], nfire[f] > 0 ? acc[f][p] / nfire[f] : 0.0);
            j += b;
        }
        j += "}";
    }
    return j + "]}";
}

std::string NeuralCellularMatrix::blockReport() const {
    const char* names[4] = {"near", "long", "4d", "cue"};
    const uint32_t from[4] = {0, longB_, h4B_, h4B_ + hBlocks_}, to[4] = {longB_, h4B_, h4B_ + hBlocks_, links_.blocksPerVoxel()};
    const int kinds = wsLinks_ ? 4 : 3;
    std::string s = "BLOCKS {";
    double links = 0.0, dense = 0.0;
    for (int k = 0; k < kinds; ++k) {
        std::array<size_t, kFields> byField{};
        size_t n = 0, whole = 0, kept = 0, nz = 0;
        for (size_t v = 0; v < V_; ++v)
            for (uint32_t b = from[k]; b < to[k]; ++b) {
                const LinkStore::View x = links_.view(v, b);
                if (!x.n) continue;
                ++n, ++byField[std::min<size_t>(kFields - 1, v / Vf_)];
                whole += x.pos ? 0 : 1;
                kept += x.n;
                for (uint32_t q = 0; q < x.n; ++q) nz += x.fast[q] != 0.0f || (x.slow && x.slow[q] != 0.0f);
            }
        const size_t slots = V_ * (to[k] - from[k]);
        links += double(kept);
        dense += double(slots) * double(LinkStore::kBlock) * sizeof(float) * (links_.hasSlow() ? 2 : 1);
        // stored = blocks holding links; whole = kept whole; nonzero_in_stored = share of the links of
        // stored blocks that are not zero (the rest are zeros inside whole blocks).
        s += std::string(k ? "," : "") + "\"" + names[k] + "\":{\"slots\":" + std::to_string(slots) +
             ",\"stored\":" + std::to_string(n) + ",\"whole\":" + std::to_string(whole) +
             ",\"links_kept\":" + std::to_string(kept) + ",\"nonzero_in_stored\":" +
             std::to_string(n ? double(nz) / double(n * LinkStore::kBlock) : 0.0) + ",\"fields\":[";
        for (uint32_t f = 0; f < kFields; ++f) s += (f ? "," : "") + std::to_string(byField[f]);
        s += "]}";
    }
    { // I-01i: learned link blocks per voxel with any non-zero weight, by kind, mean per field
        const auto lb = linkBlocks();
        s += ",\"nonzero_blocks_per_voxel\":{";
        for (int k = 0; k < 4; ++k) {
            s += std::string(k ? "," : "") + "\"" + names[k] + "\":[";
            for (uint32_t f = 0; f < kFields; ++f) {
                char b[32];
                std::snprintf(b, sizeof b, "%s%.3f", f ? "," : "", lb[f][size_t(k)]);
                s += b;
            }
            s += "]";
        }
        s += "}";
    }
    const double stored = double(links_.bytes());
    // The inner (voxel <-> sheet) learned weights: chunks stored, and how much of them is non-zero.
    double innerN = 0.0, innerNZ = 0.0;
    size_t innerChunks = 0;
    if (inner_.voxels()) {
        innerN = double(V_) * SS_ * C3 * C2 * ((innerUp_ ? 1 : 0) + (innerDown_ ? 1 : 0));
        for (size_t v = 0; v < V_; ++v)
            for (uint32_t c = 0; c < SS_; ++c) {
                const LinkStore::View ch = inner_.view(v, c);
                if (!ch.n) continue;
                ++innerChunks;
                for (uint32_t i = 0; i < ch.n; ++i) innerNZ += ch.fast[i] != 0.0f;
            }
    }
    s += ",\"inner_chunks\":[" + std::to_string(innerChunks) + "," + std::to_string(V_ * (inner_.voxels() ? SS_ : 0)) + "]";
    // Pruning check: per output channel, the mean of its non-zero incoming weights (fast + slow);
    // for each cut c, the share of weights under c x that mean and the share of strength they hold.
    const float cuts[6] = {0.02f, 0.05f, 0.1f, 0.2f, 0.3f, 0.5f};
    double below[6] = {}, belowS[6] = {}, allW = 0.0, allS = 0.0;
    auto& self = const_cast<NeuralCellularMatrix&>(*this);
    for (size_t v = 0; v < V_; ++v) {
        double sum[C3] = {};
        uint32_t cnt[C3] = {};
        self.forEachLearnedBlock(v, [&](const float* block, size_t) {
            const float* sl = self.slowOf(block);
            for (size_t i = 0; i < size_t(C3) * C3; ++i) {
                const float w = block[i] + (sl ? sl[i] : 0.0f);
                if (w > 0.0f) sum[i / C3] += w, ++cnt[i / C3];
            }
        });
        self.forEachLearnedBlock(v, [&](const float* block, size_t) {
            const float* sl = self.slowOf(block);
            for (size_t i = 0; i < size_t(C3) * C3; ++i) {
                const float w = block[i] + (sl ? sl[i] : 0.0f);
                if (w <= 0.0f) continue;
                const double m = sum[i / C3] / double(cnt[i / C3]);
                allW += 1.0, allS += w;
                for (int c = 0; c < 6; ++c)
                    if (w < cuts[c] * m) below[c] += 1.0, belowS[c] += w;
            }
        });
    }
    s += ",\"prune_check\":[";
    for (int c = 0; c < 6; ++c) {
        char b[120];
        std::snprintf(b, sizeof b, "%s[%.2f,%.4f,%.4f]", c ? "," : "", cuts[c], allW > 0 ? below[c] / allW : 0.0,
                      allS > 0 ? belowS[c] / allS : 0.0);
        s += b;
    }
    s += "],\"pruned\":" + std::to_string(pruned_);
    // Weight strengths (fast + slow) in powers of ten, 1e-12 .. 1e+1: [count share, strength share].
    double hist[14] = {}, histS[14] = {};
    for (size_t v = 0; v < V_; ++v)
        self.forEachLearnedBlock(v, [&](const float* block, size_t) {
            const float* sl = self.slowOf(block);
            for (size_t i = 0; i < size_t(C3) * C3; ++i) {
                const float w = block[i] + (sl ? sl[i] : 0.0f);
                if (w <= 0.0f) continue;
                const int bin = std::clamp(int(std::floor(std::log10(double(w)))) + 12, 0, 13);
                hist[bin] += 1.0, histS[bin] += w;
            }
        });
    s += ",\"strength_hist\":[";
    for (int k = 0; k < 14; ++k) {
        char b[100];
        std::snprintf(b, sizeof b, "%s[%d,%.4f,%.4f]", k ? "," : "", k - 12, allW > 0 ? hist[k] / allW : 0.0,
                      allS > 0 ? histS[k] / allS : 0.0);
        s += b;
    }
    s += "]";
    char tail[300];
    std::snprintf(tail, sizeof tail,
                  ",\"links\":%.0f,\"blocks_gb\":%.3f,\"blocks_dense_gb\":%.3f,\"inner_gb\":%.3f,\"inner_dense_gb\":%.3f,"
                  "\"inner_nonzero\":%.4f,\"total_gb\":%.3f}",
                  links, stored / 1e9, dense / 1e9, double(inner_.bytes()) / 1e9, innerN * 4 / 1e9,
                  innerN > 0 ? innerNZ / innerN : 0.0, double(memoryBytes()) / 1e9);
    return s + tail;
}

// Where the memory goes: the matrix's parts, largest first (MB).
std::string NeuralCellularMatrix::memoryReport() const {
    std::vector<std::pair<std::string, double>> parts;
    auto add = [&](const char* name, double bytes) { if (bytes > 0) parts.emplace_back(name, bytes / 1e6); };
    auto b = [](const auto& vec) { return double(vec.size() * sizeof(vec[0])); };
    add("lines (state)", b(s1_.cur) + b(s1_.next) + b(s1_.theta));
    add("sheets (state)", b(s2_.cur) + b(s2_.next) + b(s2_.theta));
    add("voxels (state)", b(s3_.cur) + b(s3_.next) + b(s3_.theta));
    add("learned links", double(links_.bytes()));
    add("inner chunks", double(inner_.bytes()));
    add("sheet links L2", b(L2_));
    add("cue route WS", b(WS_));
    add("sheet modulation M2", b(M2_));
    add("fixed weights W1 W2 U1 D1 U2 D2", b(W1_) + b(W2_) + b(U1_) + b(D1_) + b(U2_) + b(D2_));
    add("wiring (long-range, spread, depth, 4D perm)", b(lrTarget_) + b(spreadPos_) + b(inputDepthPos_) + b(latPerm_));
    add("sheet extras (drive, fatigue, quiet, parent share)", b(drive2_) + b(fatigue2_) + b(inhib2_) + b(sheetQuietCur_) +
                                                             b(sheetQuietNext_) + b(sheetSkip_) + b(parentShare2_));
    add("line extras (quiet)", b(lineQuietCur_) + b(lineQuietNext_));
    add("voxel extras (traces, gains, diagnostics, 4D holds)",
        b(drive3_) + b(diagPlastic3_) + b(diagInput3_) + b(asmInh_) + b(usage3_) + b(diagSource3_) + b(fatigue3_) +
            b(average3_) + b(preRoom_) + b(orderTrace3_) + b(ctx3_) + b(fbTrace_) + b(hold4Ctx_) + b(chanTheta3_) +
            b(hold4Fixed_) + b(hold4Learned_) + b(hold4Out_) + b(probeExc_) + b(probeInh_) + b(probeMax_) + b(probeThr_) +
            b(innerLearned_) + b(linkRes_) + b(pred4_) + b(mismatch3_) + b(reset3_) + b(excit3_) + b(inhib3_));
    add("senses and motor", b(sensoryQ_) + b(motorQ_) + b(sensoryDrive_) + b(motorDrive_));
    std::sort(parts.begin(), parts.end(), [](const auto& x, const auto& y) { return x.second > y.second; });
    double total = 0.0;
    std::string s = "MEMORY {\"parts_mb\":{";
    for (size_t i = 0; i < parts.size(); ++i) {
        char buf[160];
        std::snprintf(buf, sizeof buf, "%s\"%s\":%.1f", i ? "," : "", parts[i].first.c_str(), parts[i].second);
        s += buf;
        total += parts[i].second;
    }
    char tail[200];
    std::snprintf(tail, sizeof tail, "},\"counted_mb\":%.1f,\"voxels\":%zu,\"sheet_cells\":%zu,\"line_cells\":%zu}", total, V_, Q_, P_);
    return s + tail;
}

size_t NeuralCellularMatrix::memoryBytes() const {
    auto bytes = [](const auto& vec) { return vec.size() * sizeof(vec[0]); };
    auto level = [&](const LevelState& s) { return bytes(s.cur) + bytes(s.next) + bytes(s.theta); };
    return level(s1_) + level(s2_) + level(s3_) + bytes(inhib2_) + bytes(inhib3_) + bytes(drive2_) +
           bytes(drive3_) + bytes(fatigue2_) + bytes(fatigue3_) + bytes(average3_) + bytes(orderTrace3_) + bytes(W1_) + bytes(W2_) +
           bytes(U1_) + bytes(D1_) + bytes(U2_) + bytes(D2_) + links_.bytes() + bytes(lrTarget_) +
           inner_.bytes() + bytes(L2_) + bytes(WS_) + bytes(M2_) + bytes(sensoryQ_) + bytes(motorQ_) + bytes(sensoryDrive_) + bytes(motorDrive_);
}

} // namespace ncm

namespace ncm {

std::array<DriveBreakdown, kFields> NeuralCellularMatrix::driveBreakdown() const {
    std::array<DriveBreakdown, kFields> out{};
    for (size_t v = 0; v < V_; ++v) {
        DriveBreakdown& d = out[v / Vf_];
        d.plastic += diagPlastic3_[v];
        d.total += diagInput3_[v];
        if (s3_.cur[v * C3] != 0.0f || !isSilent(s3_.cur.data() + v * C3, C3)) {
            d.activeVoxels += 1.0;
            d.plasticActive += diagPlastic3_[v];
            d.totalActive += diagInput3_[v];
        }
    }
    return out;
}

std::array<WeightHealth, kFields> NeuralCellularMatrix::weightHealth() {
    std::array<WeightHealth, kFields> out{};
    const float budget = std::max(1e-6f, cfg_.learning.plastic_budget);
    std::vector<double> outgoing(V_ * C3, 0.0);
    std::array<std::vector<double>, kFields> fills;
    for (size_t v = 0; v < V_; ++v) {
        float used[C3] = {};
        forEachLearnedBlock(v, [&](const float* block, size_t src) {
            for (uint32_t a = 0; a < C3; ++a)
                for (uint32_t b = 0; b < C3; ++b) {
                    used[a] += block[size_t(a) * C3 + b];
                    outgoing[src * C3 + b] += block[size_t(a) * C3 + b];
                }
        });
        for (uint32_t a = 0; a < C3; ++a) fills[v / Vf_].push_back(used[a] / budget);
    }
    for (uint32_t f = 0; f < kFields; ++f) {
        WeightHealth& h = out[f];
        const auto& fl = fills[f];
        double sum = 0.0;
        size_t full = 0, used = 0;
        for (double x : fl) {
            sum += x;
            full += x > 0.9;
            used += x > 0.01;
        }
        h.meanFill = fl.empty() ? 0.0 : sum / double(fl.size());
        h.shareFull = fl.empty() ? 0.0 : double(full) / double(fl.size());
        h.shareUsed = fl.empty() ? 0.0 : double(used) / double(fl.size());
        std::vector<double> o(outgoing.begin() + size_t(f) * Vf_ * C3, outgoing.begin() + size_t(f + 1) * Vf_ * C3);
        double total = 0.0;
        for (double x : o) total += x;
        std::sort(o.begin(), o.end(), std::greater<double>());
        double top = 0.0;
        for (size_t i = 0; i < std::max<size_t>(1, o.size() / 100); ++i) top += o[i];
        h.topSourceShare = total > 0.0 ? top / total : 0.0;
    }
    return out;
}

std::array<DriveSources, kFields> NeuralCellularMatrix::driveSources() const {
    std::array<DriveSources, kFields> out{};
    for (size_t v = 0; v < V_; ++v) {
        if (isSilent(s3_.cur.data() + v * C3, C3)) continue;
        DriveSources& d = out[v / Vf_];
        d.firing += 1.0;
        for (uint32_t k = 0; k < kSources; ++k) d.net[k] += diagSource3_[v * kSources + k];
    }
    return out;
}

std::array<std::array<double, 4>, kFields> NeuralCellularMatrix::linkBlocks(const std::vector<uint8_t>* inside) const {
    // I-01i: learned link blocks with any non-zero weight, per voxel, by kind; mean per field.
    std::array<std::array<double, 4>, kFields> count{}, out{};
    std::array<double, kFields> voxels{};
    auto& self = const_cast<NeuralCellularMatrix&>(*this);
    for (size_t v = 0; v < V_; ++v) {
        if (inside && (v >= inside->size() || !(*inside)[v])) continue;
        const size_t f = std::min<size_t>(kFields - 1, v / Vf_);
        voxels[f] += 1.0;
        self.forEachLearnedBlock(v, [&](const float* block, size_t src, int kind) {
            if (kind < 0 || kind > 3) return;
            if (inside && (src >= inside->size() || !(*inside)[src])) return;
            const float* sl = self.slowOf(block);
            bool nz = false;
            for (size_t i = 0; i < size_t(C3) * C3 && !nz; ++i) nz = block[i] != 0.0f || (sl && sl[i] != 0.0f);
            if (nz) count[f][size_t(kind)] += 1.0;
        });
    }
    for (size_t f = 0; f < kFields; ++f)
        for (size_t k = 0; k < 4; ++k) out[f][k] = voxels[f] > 0.0 ? count[f][k] / voxels[f] : 0.0;
    return out;
}

std::vector<NeuralCellularMatrix::DriveGroup> NeuralCellularMatrix::driveGroups(const std::vector<uint8_t>& group,
                                                                                uint32_t groups) const {
    // I-01h: fixed vs learned drive on the last 3D step, per field and group (diagSource3_, diagPlastic3_,
    // diagInput3_ are written on every 3D step). The fixed parts are recorded before the silence gate, so
    // they are scaled by it here (sensoryOn_ is the state the last step ran under).
    std::vector<DriveGroup> out(size_t(kFields) * groups);
    const float quiet = sensoryOn_ ? 1.0f : 1.0f - std::clamp(cfg_.learning.silence_gate, 0.0f, 1.0f);
    const float* s3 = s3_.cur.data();
    for (size_t v = 0; v < V_ && v < group.size(); ++v) {
        if (group[v] >= groups) continue;
        DriveGroup& d = out[std::min<size_t>(kFields - 1, v / Vf_) * groups + group[v]];
        const float* ds = diagSource3_.data() + v * kSources;
        double fixed = 0.0;
        for (uint32_t k = kFixedLocal; k <= kUpward; ++k) fixed += ds[k];
        d.voxels += 1.0;
        d.firing += isSilent(s3 + v * C3, C3) ? 0.0 : 1.0;
        d.fixed += double(quiet) * fixed;
        d.learned += diagPlastic3_[v];
        d.total += diagInput3_[v];
    }
    return out;
}

} // namespace ncm
