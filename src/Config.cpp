#include "ncm/Config.hpp"

#include <cstdio>
#include <map>
#include <vector>
#include <stdexcept>

namespace ncm {

Config makePreset(const std::string& name) {
    Config cfg;
    if (name == "tiny") {
        cfg.field_dim = 8;
        cfg.sheet_dim = 8;
        cfg.line_len = 16;
    } else if (name == "small") {
        cfg.field_dim = 12;
        cfg.sheet_dim = 8;
        cfg.line_len = 16;
    } else if (name == "dev") {
        cfg.field_dim = 16;
        cfg.sheet_dim = 8;
        cfg.line_len = 16;
    } else if (name == "mid") {
        // Middle ground (about 8 GB while learning): twice the voxels of dev, same sheets and lines.
        cfg.field_dim = 20;
        cfg.sheet_dim = 8;
        cfg.line_len = 16;
    } else if (name == "full") {
        cfg.field_dim = 32;
        cfg.sheet_dim = 16;
        cfg.line_len = 16;
    } else {
        throw std::invalid_argument("unknown preset '" + name + "' (use tiny, small, dev, mid or full)");
    }
    return cfg;
}

// The evolved rule (spec Section 5E: rule evolution replaces the hand-set starting rule).
// Adopted 2026-09-27 from the rate-regime search (tools/champion.json): the variant with the
// best mean fitness over its test seeds (small preset). Applied on top of every preset unless
// --rule starting is given; --set still overrides single values.
const std::vector<std::string>& evolvedRule() {
    // Foundation fixes adopted 2026-09-28 (applied after the evolved values): the volume-filling
    // 4D projection (deep fields use their whole volume; count scales with size) and divisive
    // fatigue in the sheets (weak steady input is never silenced).
    static const std::vector<std::string> rule = {
        "link4d_spread=16", "link4d_spread_scaled=1", "link4d_spread_share=0.5", "link4d_spread_gain=3.8069",
        "fatigue_divisive2=1",
        // Per-field gain control: each deep field keeps its activity near the target however
        // strong the input is (weak inputs left the deep fields silent, strong ones overdrove).
        "agc_rate=0.0646", "agc_max=16", "agc_relax_field=0.1264",
        // Competition, gain control and projection strength balanced by a short search
        // (tools/foundation_search.py) for steadiness under held input, volume use, repeatability
        // and recall at small and dev sizes, strong and weak inputs (winners3 retuned 3 -> 5 by
        // evolution 2, 2026-10-04).
        "winners3=5",
        // Input-field depth: interior Input voxels hear random sensory-face voxels, so the Input
        // field uses its whole volume too (helps the bigger matrix most).
        "input_depth_spread=4", "input_depth_gain=0.179",
        // Streamed-word memory (adopted 2026-09-29, "version B"; diagnosed with --test completion,
        // chain, health and hum). Learned links reach 64 random partners per voxel (the fixed part
        // of those links keeps the old total), so sparse, scattered letter patterns can associate.
        // Anti-hub learning (covariance, presynaptic budget). Strong learned links let a
        // word's start reactivate the whole word; they are kept in check by: gain control that
        // adapts only while there is input (no self-amplified echo), gain control also turning
        // down learned input, learned 4D links muted while encoding (no capture of new words onto
        // old cells) and full muting of learned links in silence. (Learned inhibition was part of
        // version B; evolution 2 switched it off and it was removed from the code.)
        "long_range_links=64", "presynaptic_bound=0.89812",
        "agc_input_only=1", "agc_plastic=1", "encoding_suppression_4d=1",
        // Rhythm restart (adopted 2026-10-01): the 2D and 3D clocks restart their cycle after a word
        // gap and when input begins after a pause, so a word is cut into the same chunks every
        // time it is heard (a streamed word was only 25% alike to itself without it; 67-97% with).
        "clock_reset=2", // the end-of-word look (2026-11-13): the top level sees every whole word
        // Front-to-back sweep and recency-weighted lines (adopted 2026-10-01). Each 3D step updates
        // the four fields in order, each reading the new state of the fields before it, so the
        // whole matrix looks at the same moment (no extra step of lag per field). A line's summary
        // weights the newest letters most (weights sum to the line length, so a held letter keeps
        // its full strength); a word then keeps its identity whatever came before it. Honest word
        // memory (true recall of the partner word, dev seeds 22-31): 32 words 68% (was at chance),
        // 16 words 91%; held-letter capacity holds. (line_recency retuned 0.6 -> 0.484 by evolution 2.)
        "field_sweep=1", "line_recency=0.48403",
        // Two-route memory (adopted 2026-10-01): pattern separation at storage (channels already
        // loaded with memories are harder to recruit while encoding) and a learned cue route (the
        // feedforward spread sources learn which input leads to the stored cells). Keeping old
        // memories while learning new: 7/10 -> 9/10, all checks 65/70 -> 67/70 on fresh dev brains
        // 2002-2011 (adopted at separation 3, spread_plastic 0.5; retuned by evolution 2).
        "separation=4.94742", "spread_plastic=0.45398",
        // Evolution 2 winner c332 (adopted 2026-10-04; fair check on fresh dev brains 3000-3009):
        // 64 words truly recalled 37% -> 73%, checks 68/70 -> 68/70. It also set the values below
        // that differ from the earlier search (channel_winners3, covariance, fatigue_gain3,
        // fire_threshold3, hetero_ltd, learning_rate, mode_tau, order_gain, order_tau, plastic_budget).
        "assembly_inhibition=0.00321", "consolidated_budget=0.50842", "consolidation_rate=0.0056",
        "channel_winners3=2",
        "covariance=0.58435",
        "downward_gain=0.0224",
        "encoding_suppression=1",
        "fatigue_gain2=1.0101",
        "fatigue_gain3=0.04569",
        "fatigue_tau3=12.9342",
        "fire_gain2=4.8308",
        "fire_gain3=3.5738",
        "fire_threshold2=0.01",
        "fire_threshold3=0.02107",
        "hetero_ltd=0.9733",
        "homeostasis3=0.0012",
        "learning_rate=0.02222",
        "line_upward_gain=0.5199",
        "link4d=0.2482",
        "link4d_backward=0.0217",
        "long_range=0.00205",
        "mode_tau=13.44333",
        "modulation_rate=0",
        "order_gain=6.23347",
        "order_tau=2.90192",
        "plastic_budget=5.67831",
        "sheet_neighbour=0.0104",
        "sheet_self=0.1184",
        // Per-link bounds (adopted 2026-10-04): each link strengthens by its own room (link_bound
        // 0.3) instead of the earlier channel-wide room, so new memories are written at
        // full strength however full a cell already is. Fresh dev brains 3000-3009: checks 70/70
        // (was 68/70); 32 words truly recalled 100% (was 94%), 64 words 87% (was 71%).
        "link_bound=0.3",
        // Quiet ears (adopted 2026-10-05): without input, fixed paths (the echo of what was heard)
        // turn down by 0.6 while learned links stay full, so the associate comes forward instead
        // of the cue's own echo. Checks 70/70 on dev 3000-3009; 128 words truly recalled 72% vs 61%
        // (fresh dev brains 3004-3007), 67% vs 59% (3000-3003); 64 words about the same.
        "silence_gate=0.6",
        "upward_gain=1.5216",
        "voxel_neighbour=0.0191",
        "voxel_self=0.0165",
        // Cosmos Pharmakon (branch cosmos-pharmakon): one homogeneous 4D lattice of 4D cells in
        // place of four fields with roles (see lattice4d in Config.hpp).
        "lattice4d=1",
        // Pharmakon 0.1: scrambled counterparts (no striped grid; word overlap 0.098, the deep
        // slice nearest the senses 0.053 vs Prime's 0.09).
        "lattice_scramble=1",
        // Pharmakon 0.2: no pattern separation in the slice where the senses arrive (w = 0): it
        // distorted what the brain hears. Dev 3004, 16/32 pairs: recall at the moment 44%/28% ->
        // 100%/91% (Prime 100%/94%), coherence +0.61 -> +0.68 (Prime +0.66).
        "lattice_sep0=0",
        // Pharmakon 0.3: the 4D surface works. Firing probe (dev 3004): far 4D cells fired at
        // 0.08-0.14 strength because inhibitory 4D partners cancelled ~90% of the 4D signal and the
        // rest arrived diluted. Long-range links excitatory only, Prime-strength outward links, weak
        // links back toward the senses, slices updated in order: all 256 4D cells light during input
        // (farthest slice fires at 0.39), activity still ends in silence, apple->river->storm chains.
        // 30% stronger links tip it into humming.
        "lattice_exc_only=1", "lattice_link=0.124", "lattice_back=0.0875", "lattice_sweep=1"};
    return rule;
}

namespace {

std::map<std::string, float*> settingTable(Config& c) {
    return {
        {"target_activity", &c.target_activity},
        {"inhibitory_share", &c.inhibitory_share},
        {"inhibitory_strength", &c.inhibitory_strength},
        {"upward_gain", &c.upward_gain},
        {"line_upward_gain", &c.line_upward_gain},
        {"agc_rate", &c.agc_rate},
        {"agc_min", &c.agc_min},
        {"agc_max", &c.agc_max},
        {"agc_wake", &c.agc_wake},
        {"downward_gain", &c.downward_gain},
        {"homeostasis1", &c.level1.homeostasis_rate},
        {"homeostasis2", &c.level2.homeostasis_rate},
        {"homeostasis3", &c.level3.homeostasis_rate},
        {"active_level1", &c.level1.active_level},
        {"active_level2", &c.level2.active_level},
        {"active_level3", &c.level3.active_level},
        {"line_carry", &c.rule.line_carry},
        {"sheet_self", &c.rule.sheet_self},
        {"sheet_neighbour", &c.rule.sheet_neighbour},
        {"voxel_self", &c.rule.voxel_self},
        {"voxel_neighbour", &c.rule.voxel_neighbour},
        {"long_range", &c.rule.long_range},
        {"link4d", &c.rule.link4d},
        {"link4d_backward", &c.rule.link4d_backward},
        {"link4d_spread_share", &c.rule.link4d_spread_share},
        {"link4d_spread_gain", &c.rule.link4d_spread_gain},
        {"input_depth_gain", &c.rule.input_depth_gain},
        {"lattice_link", &c.rule.lattice_link},
        {"learning_rate", &c.learning.rate},
        {"order_gain", &c.learning.order_gain},
        {"order_ltd", &c.learning.order_ltd},             // I-01g, audit-01 finding 3b
        {"order_ltd_scale", &c.learning.order_ltd_scale}, // I-01g: order_ltd's scale (0 = no order weakening)
        {"oja", &c.learning.oja},
        {"budget_split", &c.learning.budget_split},
        {"budget_4d_share", &c.learning.budget_4d_share},
        {"budget_grow", &c.learning.budget_grow},
        {"budget_max", &c.learning.budget_max},
        {"plastic_budget", &c.learning.plastic_budget},
        {"modulation_rate", &c.learning.modulation_rate},
        {"covariance", &c.learning.covariance},
        {"average_tau", &c.learning.average_tau},
        {"encoding_suppression", &c.learning.encoding_suppression},
        {"encoding_suppression_4d", &c.learning.encoding_suppression_4d},
        {"encoding_suppression_4d_out", &c.learning.encoding_suppression_4d_out},
        {"assembly_inhibition", &c.learning.assembly_inhibition},
        {"assembly_max", &c.learning.assembly_max},
        {"order_tau", &c.learning.order_tau},
        {"mode_tau", &c.learning.mode_tau},
        {"hetero_ltd", &c.learning.hetero_ltd},
        {"presynaptic_bound", &c.learning.presynaptic_bound},
        {"consolidation_rate", &c.learning.consolidation_rate},
        {"consolidated_budget", &c.learning.consolidated_budget},
        {"link_bound", &c.learning.link_bound},
        {"prune", &c.learning.prune},
        {"trace_floor", &c.learning.trace_floor},
        {"recall_gain", &c.learning.recall_gain},
        {"link_use", &c.learning.link_use},
        {"link_recovery", &c.learning.link_recovery},
        {"pc_error", &c.learning.pc_error},
        {"pc_gain", &c.learning.pc_gain},
        {"art_vigilance", &c.learning.art_vigilance},
        {"art_floor", &c.learning.art_floor},
        {"art_reset", &c.learning.art_reset},
        {"alloc_gain", &c.learning.alloc_gain},
        {"alloc_use", &c.learning.alloc_use},
        {"alloc_recovery", &c.learning.alloc_recovery},
        {"alloc_jitter", &c.learning.alloc_jitter},
        {"alloc_period", &c.learning.alloc_period},
        {"silence_gate", &c.learning.silence_gate},
        {"context_tau", &c.learning.context_tau},
        {"context_gain", &c.learning.context_gain},
        {"context_learn", &c.learning.context_learn},
        {"context_reset", &c.learning.context_reset},
        {"join_gain", &c.learning.join_gain},
        {"protect", &c.learning.protect},
        {"feedback_tau", &c.learning.feedback_tau},
        {"predictive", &c.learning.predictive},
        {"level_learn", &c.learning.level_learn},
        {"predictive_gain", &c.learning.predictive_gain},
        {"feedback_rate", &c.learning.feedback_rate},
        {"field_roles", &c.learning.field_roles},
        {"channel_balance", &c.learning.channel_balance},
        {"inner_up", &c.learning.inner_up},
        {"inner_down", &c.learning.inner_down},
        {"inner_rate", &c.learning.inner_rate},
        {"inner_period", &c.learning.inner_period},
        {"inner_down_budget", &c.learning.inner_down_budget},
        {"sheet_learn", &c.learning.sheet_learn},
        {"sheet_budget", &c.learning.sheet_budget},
        {"sheet_link_bound", &c.learning.sheet_link_bound},
        {"fatigue_divisive2", &c.fatigue_divisive2},
        {"link4d_spread_scaled", &c.link4d_spread_scaled},
        {"agc_relax_field", &c.agc_relax_field},
        {"agc_plastic", &c.agc_plastic},
        {"agc_input_only", &c.agc_input_only},
        {"clock_reset", &c.clock_reset},
        {"homeo_tau", &c.homeo_tau},
        {"clock_fast", &c.clock_fast},
        {"ach", &c.ach},
        {"ach_tau", &c.ach_tau},
        {"ach_boost", &c.ach_boost},
        {"ach_tire", &c.ach_tire},
        {"ach_rest", &c.ach_rest},
        {"ach_learn", &c.ach_learn},
        {"settle_bind", &c.settle_bind},
        {"settle_hold", &c.settle_hold},
        {"settle_cap", &c.settle_cap},
        {"settle_fit", &c.settle_fit},
        {"recall_hold", &c.recall_hold}, // I-01c, audit-01 finding 1
        {"recall_window", &c.recall_window}, // recall_hold's length in silent ticks (review-02)
        {"area_cap", &c.area_cap},
        {"area_floor", &c.area_floor},
        {"recall_noise", &c.recall_noise},
        {"recall_noise_prob", &c.recall_noise_prob},
        {"bind_clean", &c.bind_clean},   // I-01c, audit-01 finding 3a
        {"settle_fair", &c.settle_fair}, // I-01c, audit-01 finding 2
        {"settle_fix", &c.settle_fix},   // I-01c, audit-01 bug note (settleCap order)
        {"field_sweep", &c.field_sweep},
        {"lattice4d", &c.lattice4d},
        {"lattice_cell", &c.lattice_cell},
        {"lattice_scramble", &c.lattice_scramble},
        {"spread_local", &c.spread_local},
        {"lattice_hold", &c.lattice_hold},
        {"lattice_sweep", &c.lattice_sweep},
        {"lattice_agc", &c.lattice_agc},
        {"lattice_falloff", &c.lattice_falloff},
        {"lattice_back", &c.lattice_back},
        {"lattice_side", &c.lattice_side},
        {"lattice_lr_slice", &c.lattice_lr_slice},
        {"lattice_spread_back", &c.lattice_spread_back},
        {"lattice_sep0", &c.lattice_sep0},
        {"lattice_exc_only", &c.lattice_exc_only},
        {"lattice_edge_norm", &c.lattice_edge_norm},
        {"sheet_continuous", &c.sheet_continuous},
        {"up_evidence", &c.up_evidence},
        {"inner_rules", &c.inner_rules},
        {"familiarity", &c.familiarity},
        {"predict_surprise", &c.predict_surprise},
        {"predict_watch", &c.predict_watch},
        {"predict_shape", &c.predict_shape},
        {"familiar_rate_only", &c.familiar_rate_only},
        {"familiar_floor", &c.familiar_floor},
        {"speak_learn", &c.speak_learn},
        {"speak_ahead", &c.speak_ahead},
        {"self_voice", &c.self_voice},
        {"workspace_norm", &c.workspace_norm},
        {"self_sense_end", &c.self_sense_end},
        {"inner_sense", &c.inner_sense},
        {"inner_field", &c.inner_field},
        {"inner_lines", &c.inner_lines},
        {"inner_face", &c.inner_face},
        {"inner_tau", &c.inner_tau},
        {"inner_states", &c.inner_states},
        {"inner_relative", &c.inner_relative},
        {"speak_practice", &c.speak_practice},
        {"speak_onset", &c.speak_onset},
        {"speak_gapless", &c.speak_gapless},
        {"speak_plan", &c.speak_plan},
        {"speak_plan_chain", &c.speak_plan_chain},
        {"speak_plan_whole", &c.speak_plan_whole},
        {"speak_soft", &c.speak_soft},
        {"word_shape", &c.word_shape},
        {"word_hold", &c.word_hold},
        {"word_say_min", &c.word_say_min},
        {"word_say_margin", &c.word_say_margin},
        {"word_mouth_from", &c.word_mouth_from},
        {"spell_hold", &c.spell_hold},
        {"spell_gap", &c.spell_gap},
        {"speak_ior", &c.speak_ior},
        {"spell_plan", &c.spell_plan},
        {"spellout_gap", &c.spellout_gap},
        {"speak_ior_tau", &c.speak_ior_tau},
        {"word_repeat_letters", &c.word_repeat_letters},
        {"read_mouth", &c.read_mouth},
        {"read_gap", &c.read_gap},
        {"workspace", &c.workspace},
        {"workspace_top", &c.workspace_top},
        {"self_sense", &c.self_sense},
        {"valence", &c.valence},
        {"microtubule", &c.microtubule},
        {"mt_len", &c.mt_len},
        {"mt_couple", &c.mt_couple},
        {"mt_drive", &c.mt_drive},
        {"mt_bias", &c.mt_bias},
        {"mt_threshold", &c.mt_threshold},
        {"mt_gain", &c.mt_gain},
        {"mt_decay", &c.mt_decay},
        {"mt_levels", &c.mt_levels},
        {"mt_mode", &c.mt_mode},
        {"mt_stream", &c.mt_stream},
        {"mt_orch", &c.mt_orch},
        {"mt_orch_couple", &c.mt_orch_couple},
        {"mt_orch_threshold", &c.mt_orch_threshold},
        {"soma", &c.soma},
        {"compare", &c.compare},
        {"compare_tau", &c.compare_tau},
        {"compare_gain", &c.compare_gain},
        {"soma_gain", &c.soma_gain},
        {"soma_quiet", &c.soma_quiet},
        {"soma_tau", &c.soma_tau},
        {"soma_drive", &c.soma_drive},
        {"soma_couple", &c.soma_couple},
        {"soma_bias", &c.soma_bias},
        {"soma_threshold", &c.soma_threshold},
        {"soma_decay", &c.soma_decay},
        {"soma_usual", &c.soma_usual},
        {"soma_local", &c.soma_local},
        {"soma_ref", &c.soma_ref},
        {"soma_hub", &c.soma_hub},
        {"soma_mode", &c.soma_mode},
        {"separation", &c.separation},
        {"separation_soft", &c.separation_soft},
        {"spread_plastic", &c.spread_plastic},
        {"line_recency", &c.line_recency},
        {"fire_threshold2", &c.fire_threshold2},
        {"fire_threshold3", &c.fire_threshold3},
        {"fire_gain2", &c.fire_gain2},
        {"fire_gain3", &c.fire_gain3},
        {"fatigue_gain2", &c.level2.fatigue_gain},
        {"fatigue_gain3", &c.level3.fatigue_gain},
        {"fatigue_tau2", &c.level2.fatigue_tau},
        {"fatigue_tau3", &c.level3.fatigue_tau},
    };
}

std::map<std::string, uint32_t*> countTable(Config& c) {
    return {
        // Geometry: any size can be set, not only the presets (scale invariance, spec Section 8A).
        {"field_dim", &c.field_dim},
        {"sheet_dim", &c.sheet_dim},
        {"line_len", &c.line_len},
        {"long_range_links", &c.long_range_links},
        {"codebook_seed", &c.codebook_seed},
        {"link4d_spread", &c.link4d_spread},
        {"input_depth_spread", &c.input_depth_spread},
        {"winners2", &c.winners2},
        {"winners3", &c.winners3},
        {"inhibition_radius3", &c.inhibition_radius3},
        {"channel_winners2", &c.channel_winners2},
        {"channel_winners3", &c.channel_winners3},
    };
}

} // namespace

void applySetting(Config& cfg, const std::string& assignment) {
    const auto eq = assignment.find('=');
    if (eq == std::string::npos) throw std::invalid_argument("expected name=value, got '" + assignment + "'");
    const std::string name = assignment.substr(0, eq);
    const std::string value = assignment.substr(eq + 1);
    auto table = settingTable(cfg);
    if (const auto it = table.find(name); it != table.end()) {
        *it->second = std::stof(value);
        return;
    }
    auto counts = countTable(cfg);
    if (const auto it = counts.find(name); it != counts.end()) {
        *it->second = uint32_t(std::stoul(value));
        return;
    }
    throw std::invalid_argument("unknown setting '" + name + "'");
}

std::string settingNames() {
    Config c;
    std::string names;
    for (const auto& [name, ptr] : settingTable(c)) names += (names.empty() ? "" : ", ") + name;
    for (const auto& [name, ptr] : countTable(c)) names += ", " + name;
    return names;
}

std::string settingValues(Config c) {
    std::string s = "{";
    char buf[96];
    for (const auto& [name, ptr] : settingTable(c)) {
        std::snprintf(buf, sizeof buf, "%s\"%s\":%.9g", s.size() > 1 ? "," : "", name.c_str(), double(*ptr));
        s += buf;
    }
    for (const auto& [name, ptr] : countTable(c)) {
        std::snprintf(buf, sizeof buf, ",\"%s\":%u", name.c_str(), unsigned(*ptr));
        s += buf;
    }
    return s + "}";
}

std::string settingLines(Config c) {
    std::string s;
    char buf[128];
    for (const auto& [name, ptr] : settingTable(c)) {
        std::snprintf(buf, sizeof buf, "CONFIG %s=%.9g\n", name.c_str(), double(*ptr));
        s += buf;
    }
    for (const auto& [name, ptr] : countTable(c)) {
        std::snprintf(buf, sizeof buf, "CONFIG %s=%u\n", name.c_str(), unsigned(*ptr));
        s += buf;
    }
    return s;
}

void applyEvolvedRule(Config& cfg) {
    for (const auto& a : evolvedRule()) applySetting(cfg, a);
}

// Named Pharmakon variants (Greek letters), applied on top of the default rule. Each letter adds to
// the one before; the default rule itself is Delta. Alpha-Gamma restore the earlier builds as far as
// settings allow (code that changed between them, e.g. the sensory spread over the w = 0 slice in
// Beta, cannot be switched back exactly, so Alpha keeps it off with input_depth_spread=0).
const std::vector<std::pair<std::string, std::vector<std::string>>>& variants() {
    static const std::vector<std::pair<std::string, std::vector<std::string>>> v = {
        {"alpha", {"lattice4d=1", "lattice_scramble=0", "input_depth_spread=0", "lattice_sep0=1", "lattice_exc_only=0",
                   "lattice_link=0.0276", "lattice_back=1", "lattice_sweep=0"}},                 // 4D lattice, first build
        {"beta", {"lattice4d=1", "lattice_scramble=1", "lattice_sep0=1", "lattice_exc_only=0", "lattice_link=0.0276",
                  "lattice_back=1", "lattice_sweep=0"}},                                        // + senses spread, shuffled links
        {"gamma", {"lattice4d=1", "lattice_scramble=1", "lattice_sep0=0", "lattice_exc_only=0", "lattice_link=0.0276",
                   "lattice_back=1", "lattice_sweep=0"}},                                       // + no separation at the senses
        {"delta", {}},                                                                          // + working 4D surface (default)
        {"epsilon", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1"}}, // + roots, one rule
        {"zeta", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "microtubule=1",
                  "mt_orch=1", "mt_gain=1"}},                                                   // + microtubules, tubular inception
        {"eta", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "microtubule=1",
                 "mt_orch=1", "mt_gain=1", "predict_surprise=1", "familiarity=1"}},              // + learning by predicting
        // Playground lanes: the same parts mixed differently (quality-diversity, not one tuned line).
        {"theta", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                   "familiarity=1"}},                                                           // Epsilon + familiar input learned less
        {"iota", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                  "predict_surprise=1", "familiarity=1"}},                                      // Eta without microtubules
        {"kappa", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "microtubule=1",
                   "mt_gain=1"}},                                                               // Zeta, tubes each on their own
        {"lambda", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                    "learning_rate=0.01111"}},                                                  // Epsilon, slow learner
        {"mu", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                "learning_rate=0.04444"}},                                                      // Epsilon, fast learner
        {"nu", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                "consolidation_rate=0.0112"}},                                                  // Epsilon, stronger long-term store
        {"xi", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                "plastic_budget=11.3566"}},                                                     // Epsilon, more room per cell
        {"omicron", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                     "order_gain=12.4669"}},                                                    // Epsilon, stronger sense of order
        {"pi", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                "assembly_inhibition=0.00642"}},                                                // Epsilon, shapes kept further apart
        {"rho", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "microtubule=1",
                 "mt_orch=1", "mt_gain=1", "mt_orch_couple=0.6"}},                              // Zeta, tubes tied more tightly
        {"sigma", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "microtubule=1",
                   "mt_orch=1", "mt_gain=1", "predict_surprise=1", "familiarity=1", "learning_rate=0.01111",
                   "consolidation_rate=0.0112"}},                                               // Eta, slow and consolidating
        {"tau", {"predict_surprise=1", "familiarity=1"}},                                       // Delta + learning by predicting
        {"upsilon", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "microtubule=1",
                     "mt_orch=1", "mt_gain=1", "predict_surprise=1", "familiarity=1", "plastic_budget=11.3566",
                     "assembly_inhibition=0.00642"}},                                           // Eta + more room, shapes further apart
        // The three parts the playground showed missing (2026-10-28), on Epsilon.
        {"phi", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                 "context_tau=8", "context_learn=2", "context_gain=4"}},                                        // Epsilon + holding a clue longer
        {"chi", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                 "context_tau=8", "context_learn=2", "context_gain=4", "join_gain=4"}},                         // Phi + joining two clues
        {"psi", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                 "protect=0.8"}},                                                               // Epsilon + protecting what is learned
        {"omega", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                   "context_tau=8", "context_learn=2", "context_gain=4", "join_gain=4", "protect=0.8"}},        // all three
        // The somatic network (one network wired to every cell, quantum decisions), 2026-10-28.
        {"alef", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                  "soma=1"}},                                                                   // Epsilon + somatic network
        {"tet", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                 "soma=1", "soma_mode=2"}},                                                     // Alef, classical somatic (control)
        {"yod", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                 "soma=1", "soma_mode=1"}},                                                     // Alef, expected value, no chance (control)
        {"bet", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                 "context_tau=8", "context_learn=2", "context_gain=4", "join_gain=4", "protect=0.8", "soma=1"}}, // Omega + somatic
        {"gimel", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                   "context_tau=8", "context_learn=2", "context_gain=4", "join_gain=4", "protect=0.8", "soma=1",
                   "soma_mode=2"}},                                                             // Bet, classical somatic (control)
        // Held clues cleared at a pause (2026-10-29): they tie words only inside one sentence.
        {"dalet", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                   "context_tau=8", "context_learn=2", "context_gain=4", "context_reset=8"}},   // Phi + pause reset
        {"he", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                "context_tau=8", "context_learn=2", "context_gain=4", "context_reset=8", "join_gain=4", "protect=0.8"}}, // Omega + pause reset
        {"vav", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                 "context_tau=8", "context_learn=2", "context_gain=4", "context_reset=8", "join_gain=4", "protect=0.8",
                 "soma=1"}},                                                                    // He + somatic network
        {"zayin", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                   "context_tau=8", "context_learn=2", "context_gain=4", "context_reset=8", "join_gain=4", "protect=0.8",
                   "soma=1", "soma_mode=2"}},                                                   // Vav, classical somatic (control)
        // Prediction turned on (2026-10-30): held clues predict too, and what was not predicted is learned harder.
        {"samekh", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                    "context_tau=8", "context_learn=2", "context_gain=4", "context_reset=8", "join_gain=4", "protect=0.8",
                    "soma=1", "predict_surprise=1", "familiarity=1"}},                                 // Vav + prediction
        {"ayin", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                  "context_tau=8", "context_learn=2", "context_gain=4", "context_reset=8",
                  "predict_surprise=1", "familiarity=1"}},                                             // Dalet + prediction
        {"pe", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                "soma=1", "predict_surprise=1", "familiarity=1"}},                                     // Alef + prediction
        // Prediction only watching (2026-11-02): learning stays as it was.
        {"tsadi", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                   "context_tau=8", "context_learn=2", "context_gain=4", "context_reset=8", "join_gain=4", "protect=0.8",
                   "soma=1", "predict_watch=1"}},                                                      // Vav, watching its predictions
        {"qof", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                 "context_tau=8", "context_learn=2", "context_gain=4", "context_reset=8",
                 "predict_watch=1"}},                                                                  // Dalet, watching its predictions
        // Comparing (2026-11-05): the somatic network measures how well what is heard fits what was expected.
        {"resh", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                  "context_tau=8", "context_learn=2", "context_gain=4", "context_reset=8", "join_gain=4", "protect=0.8",
                  "soma=1", "compare=1"}},                                                      // Vav, comparing (measured only)
        {"shin", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                  "context_tau=8", "context_learn=2", "context_gain=4", "context_reset=8", "join_gain=4", "protect=0.8",
                  "soma=1", "compare=1", "compare_gain=2"}},                                    // Resh + attention to what does not fit
        // Learning at each cell's own level (2026-11-06): the faint deep slices learn as much as the loud ones.
        {"vavL", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                    "context_tau=8", "context_learn=2", "context_gain=4", "context_reset=8", "join_gain=4", "protect=0.8",
                    "soma=1", "level_learn=30"}},                                               // Vav, learning at each cell's level
        {"alefL", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                   "soma=1", "level_learn=30"}},                                                // Alef, learning at each cell's level
        // The learned slice-to-slice links not (fully) muted while hearing (2026-11-09): they are the
        // deep slices' main input, so muting them made the deep slices store new words faintly.
        {"alefE5", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                    "soma=1", "encoding_suppression_4d=0.5"}},                                  // Alef, 4D links half muted while hearing
        {"alefE0", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                    "soma=1", "encoding_suppression_4d=0"}},                                    // Alef, 4D links on while hearing
        // Both hummed (silence as loud as sound, every cue fell into the same few words). Only the
        // outward links on while hearing: the deep slices hear, but no learned loop forms.
        // Pruning (2026-11-10): grown 1000-word brains hold 81% of their links below 1e-5 (0.08% of the
        // strength) and 6% above 1e-3 (96%); a fresh brain shows a gap at 1e-4 between noise and memory.
        {"alefP", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                   "soma=1", "prune=0.0001"}},                                                    // Alef, links below 1e-4 pruned
        {"alefP5", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                    "soma=1", "prune=0.00001"}},                                                  // Alef, links below 1e-5 pruned
        // Trace floor (2026-11-11): every voxel kept learning from its never-ending fading trace; with
        // a floor of 1e-6 learning on a grown brain takes 2.9 s instead of 68 s (2264 learners, not 16384).
        {"alefP5F", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                     "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=1"}}, // (kept as it was: the yardstick lanes)                            // alefP5, faint traces end
        // Information-path fixes (2026-11-13): the top level looks at every word's end (clock_reset=2),
        // thresholds follow the long-run activity (homeo_tau), every level steps on every tick
        // (clock_fast), and the 4D links work while a word is taught (encoding_suppression_4d=0).
        {"alefFix", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                     "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "homeo_tau=500",
                     "clock_fast=1", "encoding_suppression_4d=0"}},                                  // alefP5F + the fixes
        // alefFix with one fix taken out each (which fix does what):
        {"alefFixNoFast", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "homeo_tau=500", "encoding_suppression_4d=0"}},
        {"alefFixNo4D", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "homeo_tau=500", "clock_fast=1"}},
        {"alefFixNoHomeo", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "clock_fast=1", "encoding_suppression_4d=0"}},
        {"alefFixNoLook", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=1", "homeo_tau=500", "clock_fast=1", "encoding_suppression_4d=0"}},
        // alefFix with the fast clock keeping per-tick timing (clockScaled), under its own name (lane titles must differ).
        {"alefFixT", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "homeo_tau=500", "clock_fast=1", "encoding_suppression_4d=0"}},
        // 4D links on while learning, the brain's way (Hasselmo): forward links (from the senses toward
        // the higher fields) fully on while a word is taught, the links back and around damped (no
        // runaway loop that turns every word into one pattern); all on at recall.
        {"alefFwd", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "homeo_tau=500", "encoding_suppression_4d_out=0"}},
        {"alefFwdFast", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "homeo_tau=500", "encoding_suppression_4d_out=0", "clock_fast=1"}},
        {"alefFwdS0", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "homeo_tau=500", "encoding_suppression_4d_out=0", "soma=0"}},
        // Acetylcholine (2026-11-13): every area sets its own learning/recall level from how new its input
        // is; new: loops down, input boosted, tiring eased, learning up; familiar: loops on (recall).
        {"alefAch", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "homeo_tau=500", "encoding_suppression_4d_out=0", "ach=1"}},
        {"alefAchS0", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "homeo_tau=500", "encoding_suppression_4d_out=0", "ach=1", "soma=0"}},
        // Without the somatic network: with every field carrying the word its pushes made the same word
        // come out differently each time (audit 2026-11-13); these show what the fixes do without it.
        {"alefFixS0", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "homeo_tau=500", "clock_fast=1", "encoding_suppression_4d=0", "soma=0"}},
        {"alefFixNoFastS0", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "homeo_tau=500", "encoding_suppression_4d=0", "soma=0"}},
        // Cosmos Prime (2026-11-13): the main version - alefP5F (inner chunks, somatic network, pruning
        // 1e-5, the trace floor) with the end-of-word look. Proven: whole-word recall 34% -> 58%, beginnings
        // 57.5% (100 words, fresh brain). Used when no --variant is given.
        // + settling's whole-word binding (2026-11-12, settle_bind=1): two brains, whole/beginning %:
        //   30 words 73/50 -> 90/82 and 89/75 -> 100/93; 100 words 64/55 -> 82/52 and 68/41 -> 74/48.
        {"prime", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                   "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1",
                   "settle_hold=1", "settle_cap=1", "settle_fit=1", "lattice_cell=16",
                   "speak_learn=2", "speak_ahead=2", "valence=1", "speak_practice=1", "self_voice=0.5"}},
        // 2026-11-19: + speaking (mouth taught 2 letters ahead), a need (valence), practising out loud and
        //   hearing its own voice thinner. Two brains, 100 words whole/beginning: 91/68, 85/49 (memory same);
        //   says the right next letter ~1 in 5 (chance ~1 in 27); field integration .75 -> .78 on all 4 runs.
        // Prime before speaking (yardstick).
        {"prime3", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                   "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1",
                   "settle_hold=1", "settle_cap=1", "settle_fit=1", "lattice_cell=16"}},
        // 2026-11-18: + one 4D bridge zone per area (lattice_cell=16): every block reaches the whole next
        //   area. Two brains, whole/beginning % vs before: 30 words 94/89 vs 92/96, 96/100 vs 94/93;
        //   100 words 89/72 vs 87/67, 83/57 vs 83/57; 200 words 77/55 vs 79/55, 74/44 vs 74/46.
        //   Deep-field recall far higher (100 words Reasoning 34 -> 67%, Output 24 -> 74%), ~1/4 the deep links.
        // Tried as Prime 2026-11-16 and reverted: familiarity (Beta) + one 4D zone per area (lattice_cell=16).
        //   Each alone ties Prime, but together they learn far too little (link fill 4-10x lower) and recall
        //   drops: 100 words 87/67 -> 71/57 and 83/57 -> 68/48 (two brains).
        {"primeL16B", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                   "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1",
                   "settle_hold=1", "settle_cap=1", "settle_fit=1", "predict_surprise=1", "predict_shape=1",
                   "familiar_rate_only=1", "familiarity=1", "lattice_cell=16"}},
        // Prime before the big 4D bridge zones (yardstick).
        {"prime2", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                   "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1",
                   "settle_hold=1", "settle_cap=1", "settle_fit=1"}},
        // + holding with brakes (settle_hold=1, cap, fit; 2026-11-12), whole/beginning % vs binding only:
        //   100 words 82/52 -> 87/67 and 74/48 -> 83/58; 200 words 61/33 -> 74/46 and 70/40 -> 79/55.
        {"primeB", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                   "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1"}}, // binding only
        // Prime before binding (yardstick).
        {"prime0", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                   "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2"}},
        // Prime plus the next candidates (2026-11-13, 30 words: Prime 73/50, +slow balance 81/68,
        // +slow balance +forward 4D +growing budgets 85/64, +growing budgets 79/61; whole/beginning %).
        {"primeH", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "homeo_tau=500"}},
        {"primeHFG", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "homeo_tau=500", "encoding_suppression_4d_out=0", "budget_grow=0.05"}},
        // Prime plus settling (2026-11-12): whole-word binding at the word's end, and holding in silence.
        {"primeS", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1"}},
        {"primeSH", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "settle_hold=0.5"}},
        {"primeSH2", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "settle_hold=1"}},
        {"primeS3H", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=3", "settle_hold=0.5"}},
        // Holding with brakes (fixed activity per field, hold only what the links support), on top of binding.
        {"primeSB", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "settle_hold=0.5", "settle_cap=1", "settle_fit=1"}},
        {"primeSBcap", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "settle_hold=0.5", "settle_cap=1"}},
        {"primeSBfit", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "settle_hold=0.5", "settle_fit=1"}},
        {"primeSB2", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "settle_hold=1", "settle_cap=1", "settle_fit=1"}},
        {"primeSC", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "settle_cap=1"}},
        // Familiarity (2026-11-12): surprise = how badly the brain's own guess matches what fires, by pattern
        // (predict_shape), so known words learn less and are heard in recall mode; per voxel too (familiarity).
        {"primeF", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "predict_surprise=1", "predict_shape=1"}},
        {"primeFv", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "predict_surprise=1", "predict_shape=1", "familiarity=1"}},
        {"primeSB2F", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "settle_hold=1", "settle_cap=1", "settle_fit=1", "predict_surprise=1", "predict_shape=1"}},
        // Fix 1 (2026-11-12): deep fields shut out of lessons. Soft separation and/or gain control that wakes silent fields.
        {"primeDs", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "separation_soft=1"}},
        {"primeDa", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "agc_wake=1"}},
        {"primeD", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "separation_soft=1", "agc_wake=1"}},
        // On the new Prime (with holding): familiarity for the learning rate only; soft separation at lower strength.
        {"pFr", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "settle_hold=1", "settle_cap=1", "settle_fit=1", "predict_surprise=1", "predict_shape=1", "familiar_rate_only=1"}},
        {"pFrv", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "settle_hold=1", "settle_cap=1", "settle_fit=1", "predict_surprise=1", "predict_shape=1", "familiar_rate_only=1", "familiarity=1"}},
        {"pS1", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "settle_hold=1", "settle_cap=1", "settle_fit=1", "separation=1"}},
        {"pSs", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "settle_hold=1", "settle_cap=1", "settle_fit=1", "separation_soft=1", "separation=1"}},
        // Prime Alpha (fix for problem 1, deep fields shut out of lessons): pattern separation 4.95 -> 1.
        // Prime Beta (fix for problem 2, no familiarity): the brain's own guess sets how strongly it learns,
        // brain-wide and per cell; lessons stay in learning mode. (2026-11-13)
        {"primeAlpha", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "settle_hold=1", "settle_cap=1", "settle_fit=1", "separation=1"}},
        {"primeBeta", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "settle_hold=1", "settle_cap=1", "settle_fit=1", "predict_surprise=1", "predict_shape=1", "familiar_rate_only=1", "familiarity=1"}},
        // Denser 4D lattice: 8x8x8x4 = 2048 lattice cells at dev (lattice_cell=2), or one per voxel (1).
        {"primeL2", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "settle_hold=1", "settle_cap=1", "settle_fit=1", "lattice_cell=2"}},
        {"primeL1", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_bind=1", "settle_hold=1", "settle_cap=1", "settle_fit=1", "lattice_cell=1"}},
        {"primeH0", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "settle_hold=0.5"}},
        {"primeG", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1", "soma=1", "prune=0.00001", "trace_floor=0.000001", "clock_reset=2", "budget_grow=0.05"}},
        {"alefEF", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                    "soma=1", "encoding_suppression_4d_out=0"}},                                // Alef, outward 4D links on while hearing
        // Local loop guard (2026-11-10): grown brains put 95% of each word in the first slice (the
        // twin: 56%) because the 4D links are muted while hearing, the only guard against humming.
        // alefG: the 4D links stay on while hearing, and tiring learned links (short-term
        // depression) guard against echoes where they run. Steady firing at 1 leaves
        // 1 / (1 + use x recovery) of the strength: alefG 1/4, alefG2 1/13, alefG3 1/2.
        // Three parts from theories of learning (2026-11-10), each on alefEF (outward 4D links on
        // while hearing), and all three together: predictive coding (Rao & Ballard, Friston),
        // vigilance and reset (adaptive resonance, Grossberg), engram allocation by excitability
        // (Josselyn & Frankland). Aimed at near-copies (page/pass 0.99 alike) and empty deep slices.
        {"alefPC", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                    "soma=1", "encoding_suppression_4d_out=0", "pc_error=1", "pc_gain=1"}},
        {"alefART", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                     "soma=1", "encoding_suppression_4d_out=0", "art_vigilance=0.6", "art_floor=0.05", "art_reset=20"}},
        {"alefART4", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                      "soma=1", "encoding_suppression_4d_out=0", "art_vigilance=0.35", "art_floor=0.05", "art_reset=20"}},
        {"alefEN", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                    "soma=1", "encoding_suppression_4d_out=0", "alloc_gain=0.15", "alloc_use=0.02",
                    "alloc_recovery=3000", "alloc_jitter=0.03", "alloc_period=400"}},
        {"alefTri", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                     "soma=1", "encoding_suppression_4d_out=0", "pc_error=1", "pc_gain=1", "art_vigilance=0.6",
                     "art_floor=0.05", "art_reset=20", "alloc_gain=0.15", "alloc_use=0.02", "alloc_recovery=3000",
                     "alloc_jitter=0.03", "alloc_period=400"}},
        {"alefG", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                   "soma=1", "encoding_suppression_4d=0", "link_use=0.1", "link_recovery=30"}},
        {"alefG2", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                    "soma=1", "encoding_suppression_4d=0", "link_use=0.2", "link_recovery=60"}},
        {"alefG3", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                    "soma=1", "encoding_suppression_4d=0", "link_use=0.05", "link_recovery=20"}},
        // Predictive learning (2026-11-05): links change by the error of what they predicted.
        {"tav", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                 "context_tau=8", "context_learn=2", "context_gain=4", "context_reset=8", "join_gain=4", "protect=0.8",
                 "soma=1", "predictive=1"}},                                                    // Vav, learning by prediction error
        {"tav2", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                  "context_tau=8", "context_learn=2", "context_gain=4", "context_reset=8", "join_gain=4", "protect=0.8",
                  "soma=1", "predictive=4"}},                                                   // Tav, learning 4x faster
        {"tav3", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                  "context_tau=8", "context_learn=2", "context_gain=4", "context_reset=8", "join_gain=4", "protect=0.8",
                  "soma=1", "predictive=1", "predictive_gain=0.5"}},                            // Tav, predictions counted at half
        // Learning from right and wrong (2026-10-29): a brain-wide good/bad signal after an answer.
        {"chet", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                  "soma=1", "feedback_tau=40"}},                                                // Alef + right and wrong
        {"kaf", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                 "feedback_tau=40"}},                                                           // Epsilon + right and wrong
        {"mem", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                 "feedback_tau=40", "feedback_rate=0.2"}},                                      // Kaf, signal 10x stronger
        {"nun", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                 "feedback_tau=40", "feedback_rate=1"}},                                        // Kaf, signal 50x stronger
        {"lamed", {"downward_gain=0.0672", "inner_up=1", "inner_down=4", "up_evidence=1", "inner_rules=1",
                   "context_tau=8", "context_learn=2", "context_gain=4", "context_reset=8", "feedback_tau=40"}}, // Dalet + right and wrong
    };
    return v;
}

void applyVariant(Config& cfg, const std::string& name) {
    for (const auto& [n, settings] : variants())
        if (n == name) {
            for (const auto& s : settings) applySetting(cfg, s);
            return;
        }
    std::string names;
    for (const auto& [n, s] : variants()) names += (names.empty() ? "" : ", ") + n;
    throw std::invalid_argument("unknown variant '" + name + "' (use " + names + ")");
}

} // namespace ncm
