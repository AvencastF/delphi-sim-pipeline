// hepmc2fadgen — generic HepMC3 -> DELPHI FADGEN (fort.26 LUJETS) converter.
//
// Reads a HepMC3 file (any generator) and writes the same Fortran-unformatted
// LUJETS record that `pythia8_generate.cpp`'s EventWriter produces and that
// DELSIM's SXRDLU reads (delsim36.car): per event an int record_size, an int N,
// then for each of N particles K[5] (int32), P[5] (float32), V[5] (float32),
// then a trailing record_size.
//
// Design notes (see recon in the project memory):
//  * Full LUJETS tree is preserved (status + mother/daughter links). Generator-
//    decayed hadrons and tau leptons that keep a daughter in the record are tagged
//    JETSET-native K(,1)=11. This matters: the DELSIM correction cradle
//    (simcra36.car, SXSHST "No ST banks for K(I,1)=21") never places a decay
//    vertex for a K=21 entry, so with the old 21 tag every B/D/tau daughter
//    started at the primary vertex and the simulated sample carried no lifetime
//    (measured 2026-09-04: 0/1514 b hadrons displaced in production). With 11,
//    SXSHST/SXSDK place the decay vertex. Partons, strings, Z/W, beams and
//    documentation entries stay 21.
//  * V[1..4] = production vertex (mm) and time from the HepMC3 record. DELSIM
//    ignores V by default (beam spot from SXBEAP, decay time redrawn from its own
//    VTAU table = flat 1.6 ps for all b hadrons); with the title card
//    `LUDECV TRUE` (run_delsim_only.sh default) SXSDK takes the decay length of a
//    K=11 hadron from |V(first daughter) - V(hadron)|, i.e. the generator's own
//    per-species lifetimes pass through unchanged (verified event by event).
//  * Status is derived from the GENERIC HepMC3 status (1 final / 2 decayed /
//    4 beam) + PDG-based V0 tagging — NOT from any Pythia-specific status code,
//    so the same tool works for Sherpa/Whizard/etc.
//  * Option --tau-copies-as-documentation (DELSIM v92e, 1992 only; the detector
//    profile passes it). v92e has no LUDECV: SXSDK redraws a flight segment for
//    EVERY K=11 entry with daughters, so the tau -> tau(+gamma) FSR/recoil copies
//    of the generator record each added a segment (1992 mean decay length 1.50x
//    the generator's) and FSR photons started at a copy's displaced vertex. With
//    the option, a tau whose kept daughters include a tau of the same PDG id is
//    written K=21: v92e keeps the K=21 SH bank as a parent link but lifts no ST
//    bank for it (simcra36 SXLUSH C=54, SXSHST C=68), so its daughters hang from
//    the nearest ancestor with a decay vertex (the primary one for Z -> tau tau)
//    and only the last tau of each chain decays. The momenta, mother/daughter
//    links and vertices written are unchanged. Off by default: v93d+ take the
//    decay length from V with LUDECV and must stay byte-identical.
//
// Closure target: for Pythia8 input this should reproduce EventWriter's fort.26
// (final-state set + decay tree), modulo benign intermediate status-code labels.

#include "HepMC3/GenEvent.h"
#include "HepMC3/GenParticle.h"
#include "HepMC3/GenVertex.h"
#include "HepMC3/ReaderFactory.h"   // deduce_reader: auto-detect Asciiv3 vs IO_GenEvent
#include "HepMC3/Units.h"

#include <fstream>
#include <iostream>
#include <map>
#include <unordered_map>
#include <vector>
#include <set>
#include <cmath>
#include <string>
#include <algorithm>

using namespace HepMC3;

// V0 set whose Pythia decay is disabled so DELSIM decays them (status -> 4).
// Matches pythia8_generate.cpp exactly: K0_S, Lambda, Sigma-, Sigma+, Xi-, Xi0.
// (NB: Omega 3334 is intentionally NOT here — mirrors the current converter.)
static const std::set<int> kV0AbsPdg = {310, 3122, 3112, 3222, 3312, 3322};

// Why a particle is not written, or nullptr if it is written. (Was isValidParticle; 2026-11-30 audit.)
// A slightly negative generated mass is NOT a reason any more: KKMCee writes the mass of its ISR/FSR photons from the
// four-vector, so rounding gives -1e-8..-2e-7 GeV for ~40 % of them, and the old `mass < 0` test silently removed those
// photons from the DELSIM input (far-photon-excess-20261130). A mass in [-kMassTolerance, 0) is written as 0. A more
// negative mass is a genuine space-like entry (e.g. the virtual photons of gamma-gamma events, status != 1).
static const double kMassTolerance = 1e-3;   // GeV
static const char* invalidReason(const ConstGenParticlePtr& p) {
    int abs_pdg = std::abs(p->pid());
    if (abs_pdg == 0) return "pdg0";
    if (abs_pdg >= 81 && abs_pdg <= 99) return "pdg81-99";   // JETSET special codes
    if (abs_pdg >= 20000) return "pdg>=20000";               // states unknown to DELSIM's JETSET 7.3 tables

    const FourVector& m = p->momentum();
    const double e = m.e();
    const double mass = p->generated_mass();
    if (!std::isfinite(m.px()) || !std::isfinite(m.py()) ||
        !std::isfinite(m.pz()) || !std::isfinite(e) || !std::isfinite(mass))
        return "nonfinite";
    if (e <= 0.0) return "E<=0";
    // Intermediate (status != 1) entries with any negative mass stay dropped as before (documentation only; keeps
    // the Pythia/BHWIDE FADGEN files byte-identical to production repro-20261129).
    if (mass < 0.0 && (p->status() != 1 || mass < -kMassTolerance)) return "spacelike";
    if (std::abs(m.px()) > 1000.0 || std::abs(m.py()) > 1000.0 ||
        std::abs(m.pz()) > 1000.0 || e > 1000.0) return "p>1TeV";
    return nullptr;
}

// Generic HepMC3-status -> LUJETS K(,1). V0 PDGs that survive as final state
// become status 4 so DELSIM decays them (matches EventWriter's V0 handling).
//   HepMC3 1 (final) -> 1 (V0 set -> 4) ; generator-decayed hadron/tau with a kept
//   daughter -> 11 ; everything else (beam, partons, strings, Z/W, doc) -> 21.
//   documentation_copy (only with --tau-copies-as-documentation): a decayed entry
//   that is a generator copy of its own daughter -> 21.
static int lujetsStatus(int hepmc_status, int pdg, bool has_valid_daughters,
                        bool documentation_copy = false) {
    // Final-state -> K(,1)=1 (DELSIM tracks it); a V0 that survives to final
    // state -> K(,1)=4 (DELSIM decays it).
    //
    // CRITICAL: do NOT map HepMC3's "decayed" (status 2) to LUJETS K=2 -- in
    // JETSET K(,1)=2 means "final particle, last of a colour-singlet system"
    // (a TRACKED code), so marking a decayed Z / parton as 2 makes DELSIM
    // reject the whole event (reads 0 input events). HepMC3 status numbers and
    // JETSET KS numbers are different namespaces.
    if (hepmc_status == 1) {
        if (kV0AbsPdg.count(std::abs(pdg)) > 0) return 4;
        return 1;
    }
    // Generator-decayed hadrons (|pdg| >= 100, not the V0 set) and tau leptons
    // that keep at least one valid daughter -> JETSET-native 11 ("decayed
    // particle"), so that DELSIM's SXSHST/SXSDK place the decay vertex. An
    // entry tagged 11 MUST keep a daughter: DELSIM's cradle check in SXSDK
    // treats a status-11 entry without daughters as a final particle and
    // prints a FATAL. A decayed V0-set particle stays 21 (DELSIM forces MDCY=0
    // for those and would not displace it; the generator should leave V0s
    // undecayed instead). Partons, strings (91-94, filtered anyway), Z/W,
    // beams (HepMC3 status 4) and documentation entries stay 21.
    const int a = std::abs(pdg);
    const bool hadron_or_tau = (a >= 100 && kV0AbsPdg.count(a) == 0) || a == 15;
    if (hepmc_status != 4 && hadron_or_tau && has_valid_daughters && !documentation_copy) return 11;
    return 21;
}

class FadgenWriter {
public:
    FadgenWriter(const std::string& filename, bool tau_copies_as_documentation, double balance_tolerance)
        : tau_copies_as_documentation_(tau_copies_as_documentation),
          events_written_(0), n_k11_(0), n_k11_displaced_(0), n_tau_copies_(0), balance_tolerance_(balance_tolerance) {
        out_.open(filename, std::ios::binary);
        if (!out_) { std::cerr << "Error opening " << filename << std::endl; std::exit(1); }
    }
    ~FadgenWriter() {
        if (out_.is_open()) {
            writeEndMarker();
            out_.close();
            std::cout << "Total events written to file: " << events_written_ << std::endl;
            std::cout << "Decayed hadrons tagged K(,1)=11: " << n_k11_
                      << ", of which with a displaced first daughter in the generator record: "
                      << n_k11_displaced_ << std::endl;
            if (tau_copies_as_documentation_)
                std::cout << "Tau copies (a same-id tau among the daughters) tagged K(,1)=21: "
                          << n_tau_copies_ << std::endl;
            if (n_k11_ > 0 && n_k11_displaced_ == 0)
                std::cerr << "WARNING: the generator record carries NO decay-vertex displacement "
                          << "(all V identical along decay chains). With LUDECV TRUE, DELSIM would "
                          << "place every decay at zero flight distance; run DELSIM with LUDECV=FALSE "
                          << "(its own VTAU lifetimes) for this input." << std::endl;
        }
    }

    // Returns true if the event was written (accepted), false if rejected.
    bool writeEvent(const GenEvent& event, int eventNum) {
        // Stable iteration order = HepMC3 id order (event.particles() is id-sorted).
        const std::vector<ConstGenParticlePtr> all = event.particles();

        // Collect valid particles, then move the incoming BEAM particles
        // (HepMC3 status 4) to the front: DELSIM/JETSET requires the LUJETS
        // record to START with the two incoming beams (e+ e-). The rest keep
        // HepMC3 id order, which is topological (mothers before daughters);
        // since beams have no mother, hoisting them preserves that. Then build
        // the HepMC id -> 1-based output index map over the final order.
        std::vector<ConstGenParticlePtr> valid;
        valid.reserve(all.size());
        // Closure of the generator final state (2026-11-30): every HepMC status-1 particle must be written, and the
        // written final state must balance the beams. A dropped final-state particle is counted and makes the run fail.
        double beam[4] = {0, 0, 0, 0}, fin[4] = {0, 0, 0, 0}; int nBeam = 0;
        for (const auto& p : all) {
            const char* why = invalidReason(p);
            const FourVector& m = p->momentum();
            if (p->status() == 4) { ++nBeam; beam[0] += m.px(); beam[1] += m.py(); beam[2] += m.pz(); beam[3] += m.e(); }
            if (!why) {
                valid.push_back(p);
                if (p->status() == 1) {
                    fin[0] += m.px(); fin[1] += m.py(); fin[2] += m.pz(); fin[3] += m.e();
                    if (p->generated_mass() < 0.0) ++n_mass_clamped_;
                }
                continue;
            }
            ++dropped_[std::to_string(p->pid()) + " status " + std::to_string(p->status()) + " " + why];
            if (p->status() == 1) { ++n_dropped_final_; dropped_final_energy_ += m.e(); }
        }
        if (nBeam == 2) {
            double d = 0;
            for (int i = 0; i < 4; ++i) d = std::max(d, std::abs(beam[i] - fin[i]));
            max_imbalance_ = std::max(max_imbalance_, d);
            if (d > balance_tolerance_) {
                ++n_unbalanced_;
                if (n_unbalanced_ <= 10)
                    std::cerr << "Event " << eventNum << ": written final state does not balance the beams, max |dP| = "
                              << d << " GeV" << std::endl;
            }
        } else ++n_no_beams_;
        std::stable_partition(valid.begin(), valid.end(),
            [](const ConstGenParticlePtr& p) { return p->status() == 4; });
        std::unordered_map<int,int> idToOut;
        idToOut.reserve(valid.size());
        for (size_t i = 0; i < valid.size(); ++i)
            idToOut[valid[i]->id()] = static_cast<int>(i + 1);  // 1-based
        const int n = static_cast<int>(valid.size());

        if (n < 2) {
            std::cout << "Event " << eventNum << " REJECTED: only " << n
                      << " valid particles" << std::endl;
            return false;
        }
        if (n > 4000) {
            // DELSIM LUJETS arrays are dimensioned (4000,5) — refuse to overflow.
            std::cerr << "Event " << eventNum << " REJECTED: " << n
                      << " particles exceeds DELSIM's ~4000 cap" << std::endl;
            return false;
        }

        // Walk up the production chain to the first valid ancestor (its 1-based
        // output index), else 0. Mirrors EventWriter::findValidMother.
        auto findValidMother = [&](const ConstGenParticlePtr& p) -> int {
            ConstGenVertexPtr pv = p->production_vertex();
            while (pv) {
                const auto& ins = pv->particles_in();
                if (ins.empty()) break;
                const ConstGenParticlePtr& mother = ins.front();
                auto it = idToOut.find(mother->id());
                if (it != idToOut.end()) return it->second;
                pv = mother->production_vertex();
            }
            return 0;
        };

        // {first,last} 1-based output indices of valid daughters (0,0 if none).
        // Mirrors EventWriter::findValidDaughters.
        auto findValidDaughters = [&](const ConstGenParticlePtr& p) -> std::pair<int,int> {
            int first = 0, last = 0;
            ConstGenVertexPtr ev = p->end_vertex();
            if (ev) {
                for (const auto& d : ev->particles_out()) {
                    auto it = idToOut.find(d->id());
                    if (it == idToOut.end()) continue;
                    const int oi = it->second;
                    if (first == 0 || oi < first) first = oi;
                    if (oi > last) last = oi;
                }
            }
            return {first, last};
        };

        // A tau whose kept daughters include a tau of the same PDG id is a
        // generator copy (FSR/recoil), not the decaying tau of its chain.
        auto isTauCopy = [&](const ConstGenParticlePtr& p) -> bool {
            if (std::abs(p->pid()) != 15) return false;
            ConstGenVertexPtr ev = p->end_vertex();
            if (!ev) return false;
            for (const auto& d : ev->particles_out())
                if (d->pid() == p->pid() && idToOut.count(d->id()) > 0) return true;
            return false;
        };

        // Require >= 2 final-state (status 1 or 4) particles, like EventWriter.
        int nFinal = 0;
        for (const auto& p : valid) {
            const int k1 = lujetsStatus(p->status(), p->pid(), false);   // 11 vs 21 irrelevant here
            if (k1 == 1 || k1 == 4) ++nFinal;
        }
        if (nFinal < 2) {
            std::cout << "Event " << eventNum << " REJECTED: only " << nFinal
                      << " final-state particles" << std::endl;
            return false;
        }

        // Write the Fortran-unformatted record.
        const int record_size = 4 + n * (5 * 4 + 5 * 4 + 5 * 4);
        out_.write(reinterpret_cast<const char*>(&record_size), 4);
        out_.write(reinterpret_cast<const char*>(&n), 4);

        for (const auto& p : valid) {
            int k[5];
            const std::pair<int,int> kd = findValidDaughters(p);
            const bool tau_copy = tau_copies_as_documentation_ && isTauCopy(p);
            k[0] = lujetsStatus(p->status(), p->pid(), kd.first != 0, tau_copy);
            if (tau_copy) ++n_tau_copies_;
            k[1] = p->pid();
            k[2] = findValidMother(p);
            k[3] = kd.first;
            k[4] = kd.second;
            out_.write(reinterpret_cast<const char*>(k), 5 * 4);

            const FourVector& m = p->momentum();
            float pf[5];
            pf[0] = static_cast<float>(m.px());
            pf[1] = static_cast<float>(m.py());
            pf[2] = static_cast<float>(m.pz());
            pf[3] = static_cast<float>(m.e());
            pf[4] = static_cast<float>(std::max(0.0, p->generated_mass()));   // rounding below 0 -> 0 (see invalidReason)
            out_.write(reinterpret_cast<const char*>(pf), 5 * 4);

            // V[1..3] = production vertex [mm], V[4] = production time [mm/c], V[5] = 0.
            // Consumed by DELSIM only with the title card LUDECV TRUE (see header note):
            // decay length of a K=11 hadron = |V(first daughter) - V(hadron)|.
            float vf[5] = {0.f, 0.f, 0.f, 0.f, 0.f};
            if (const ConstGenVertexPtr pv = p->production_vertex()) {
                const FourVector& x = pv->position();   // event units are set to GEV/MM in main()
                vf[0] = static_cast<float>(x.x());
                vf[1] = static_cast<float>(x.y());
                vf[2] = static_cast<float>(x.z());
                vf[3] = static_cast<float>(x.t());
            }
            out_.write(reinterpret_cast<const char*>(vf), 5 * 4);

            // Self-check for the LUDECV route: does the generator actually carry decay
            // vertices? Count K=11 hadrons whose first daughter is displaced from them.
            if (k[0] == 11 && std::abs(p->pid()) >= 100) {
                ++n_k11_;
                const ConstGenParticlePtr& d = valid[static_cast<size_t>(kd.first - 1)];
                if (p->production_vertex() && d->production_vertex()) {
                    const FourVector& a = p->production_vertex()->position();
                    const FourVector& b = d->production_vertex()->position();
                    const double dl = std::sqrt((a.x()-b.x())*(a.x()-b.x()) + (a.y()-b.y())*(a.y()-b.y()) + (a.z()-b.z())*(a.z()-b.z()));
                    if (dl > 1e-6) ++n_k11_displaced_;
                }
            }
        }

        out_.write(reinterpret_cast<const char*>(&record_size), 4);
        ++events_written_;

        std::cout << "Event " << eventNum << " ACCEPTED: " << n << " particles ("
                  << nFinal << " final)" << std::endl;
        return true;
    }

    // Generator -> FADGEN closure summary; false if any final-state particle was dropped or an event is unbalanced.
    bool closure(std::ostream& os) const {
        os << "Closure: final-state particles dropped " << n_dropped_final_ << " (energy " << dropped_final_energy_
           << " GeV); negative masses within " << kMassTolerance << " GeV written as 0: " << n_mass_clamped_
           << "; events not balancing the beams within " << balance_tolerance_ << " GeV: " << n_unbalanced_
           << " (max " << max_imbalance_ << " GeV); events without two beams: " << n_no_beams_ << std::endl;
        for (const auto& d : dropped_) os << "  not written: pdg " << d.first << " : " << d.second << std::endl;
        return n_dropped_final_ == 0 && n_unbalanced_ == 0;
    }

private:
    void writeEndMarker() {
        const int record_size = 4;
        const int zero = 0;
        out_.write(reinterpret_cast<const char*>(&record_size), 4);
        out_.write(reinterpret_cast<const char*>(&zero), 4);
        out_.write(reinterpret_cast<const char*>(&record_size), 4);
    }

    std::ofstream out_;
    const bool tau_copies_as_documentation_;
    int events_written_;
    long n_k11_;            // decayed hadrons written with K(,1)=11
    long n_k11_displaced_;  // ... whose first daughter's production vertex differs from theirs
    long n_tau_copies_;     // tau copies written K(,1)=21 (option on only)
    const double balance_tolerance_;
    long n_dropped_final_ = 0, n_mass_clamped_ = 0, n_unbalanced_ = 0, n_no_beams_ = 0;
    double dropped_final_energy_ = 0, max_imbalance_ = 0;
    std::map<std::string, long> dropped_;   // "pdg status reason" -> count (intermediate entries included)
};

int main(int argc, char* argv[]) {
    bool tau_copies_as_documentation = false, allow_open = false;
    // GeV. Pythia and BHWIDE records close to 1e-11 GeV; KKMCee + TAUOLA (single-precision decay products) to 8 MeV
    // (max over 3000 events, audit 2026-11-30). The photon loss this guards against was 15 GeV on average.
    double balance_tolerance = 0.05;
    std::vector<std::string> positional;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--tau-copies-as-documentation") tau_copies_as_documentation = true;
        else if (arg == "--allow-unclosed") allow_open = true;   // generators without a closed final state (parton level)
        else if (arg.rfind("--balance-tolerance=", 0) == 0) balance_tolerance = std::stod(arg.substr(20));
        else if (arg.rfind("--", 0) == 0) {
            std::cerr << "Unknown option " << arg << std::endl;
            return 1;
        } else positional.push_back(arg);
    }
    if (positional.empty() || positional.size() > 2) {
        std::cerr << "Usage: " << argv[0]
                  << " [--tau-copies-as-documentation] [--allow-unclosed] [--balance-tolerance=GEV] <input.hepmc> [output=fort.26]\n";
        return 1;
    }
    const std::string infile = positional[0];
    const std::string outfile = (positional.size() > 1) ? positional[1] : "fort.26";

    // deduce_reader auto-detects the HepMC3 ASCII variant so the converter stays
    // generator-agnostic: Asciiv3 (Pythia8, Sherpa) and IO_GenEvent/HepMC2 (Herwig)
    // are both handled without the caller knowing which generator produced the file.
    auto reader = deduce_reader(infile);
    if (!reader || reader->failed()) {
        std::cerr << "Error: cannot open/parse HepMC3 input " << infile << std::endl;
        return 1;
    }

    FadgenWriter writer(outfile, tau_copies_as_documentation, balance_tolerance);

    int read = 0, accepted = 0;
    while (!reader->failed()) {
        GenEvent evt(Units::GEV, Units::MM);
        reader->read_event(evt);
        if (reader->failed()) break;      // clean EOF or error after last event
        evt.set_units(Units::GEV, Units::MM);
        ++read;
        if (writer.writeEvent(evt, read)) ++accepted;
    }
    reader->close();

    std::cout << "\nSummary: read " << read << " events, accepted " << accepted
              << " (" << (read - accepted) << " rejected)" << std::endl;
    const bool closed = writer.closure(std::cout);
    if (!closed && !allow_open) {
        std::cerr << "ERROR: generator final state not fully written to FADGEN (see Closure lines); "
                  << "refusing to continue. Use --allow-unclosed only for parton-level tests." << std::endl;
        return 3;
    }
    return 0;
}
