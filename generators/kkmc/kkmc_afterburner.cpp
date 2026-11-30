// KKMCee + TAUOLA (+PHOTOS) output -> the production generator's file set for the DELSIM chain (production/kkmc.py).
// Validated as a study on 2026-11-28 (ZtautauLEP artifacts/generator-ew-study-20261128: 90,000 events through the
// frozen 1994 chain and tau_analysis, compared with the published Pythia sample). Reads KKMCee's HepMC3 and writes,
// in the current directory:
//   events.hepmc3         kept events renumbered 1..N; tau decay vertices displaced (KKMCee writes no positions):
//                         proper time tau0 * Exp(1) with Pythia's tau0(15); every final-state particle that the decay
//                         card lets decay (Pythia particleData mayDecay/canDecay; generators/kkmc/decays.cmnd keeps
//                         K0S, Lambda, Sigma, Xi stable as the production cards) is decayed by Pythia's ParticleDecays
//                         (forceHadronLevel, ProcessLevel off) at its displaced vertex (KKMCee leaves pi0 undecayed);
//   event-weights.csv     fadgen_record,hepmc_event,generator_trial,weight (trial = KKMC event number read, from 1);
//   tau-polarimeters.csv  the format of production/generate.cpp: H = (0, h) in the tau rest frame (H.P = 0, |h| <= 1),
//                         h = +p_pi for tau- -> pi- nu. KKMC's polarimetricInLabFrame (px py pz E) is (1, h) in the rest
//                         frame (H.P = m_tau); it is converted with H - (H.P / m^2) P and checked. me_mode is the
//                         Pythia-equivalent matrix-element code derived from the decay products (channelCode below), so
//                         consumers that group minor decays by Pythia meMode work unchanged; header only without taus;
//   generation.json       requested, generated, attempts, sumw, sumw2, sigma_mb, sigma_error_mb and the filter record.
// Optional truth-channel filter KEEP = comma-separated ordered pairs "<tau+ mode>:<tau- mode>" with modes pi, rho, e,
// mu, other (photons and neutrinos ignored; pi = one charged pion, rho = one charged pion and one pi0, classified on
// the tau decay products before any Pythia decay), or "all". Branching fractions do not depend on the tau spin, so a
// channel subset keeps the full spin density matrix (checked on 1M events, study above). With a filter, sigma is the
// KKMC estimate times the kept fraction; events are read until REQUESTED are kept (inverse sampling), so the unbiased
// kept-fraction estimate is (kept - 1) / (read - 1), with its binomial error added; the run fails (exit 7) if the KKMC
// file has too few: no automatic retry, raise trials_per_event.
// Usage: kkmc_afterburner DECAYS.cmnd KKMC.hepmc REQUESTED SEED [KEEP]
#include "Pythia8/Pythia.h"
#include "HepMC3/GenEvent.h"
#include "HepMC3/GenParticle.h"
#include "HepMC3/GenVertex.h"
#include "HepMC3/GenCrossSection.h"
#include "HepMC3/ReaderAscii.h"
#include "HepMC3/WriterAscii.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace HepMC3;

static void attach(GenEvent& evt, const Pythia8::Event& ev, int i, GenParticlePtr mother) {
  // Add the decay products of Pythia particle i (whose HepMC copy is mother) and recurse.
  const Pythia8::Particle& m = ev[i];
  auto v = std::make_shared<GenVertex>(FourVector(m.xDec(), m.yDec(), m.zDec(), m.tDec()));
  evt.add_vertex(v);
  v->add_particle_in(mother);
  mother->set_status(2);
  for (int d : m.daughterList()) {
    const Pythia8::Particle& q = ev[d];
    auto p = std::make_shared<GenParticle>(FourVector(q.px(), q.py(), q.pz(), q.e()), q.id(), q.isFinal() ? 1 : 2);
    p->set_generated_mass(q.m());
    v->add_particle_out(p);
    if (!q.isFinal()) attach(evt, ev, d, p);
  }
}

static void products(const ConstGenParticlePtr& p, std::vector<int>& ids, int depth = 0) {
  // Final decay products of p (intermediate resonances expanded; particles without an end vertex kept whole).
  if (!p->end_vertex() || depth > 8) { ids.push_back(p->pid()); return; }
  for (const auto& d : p->end_vertex()->particles_out()) products(d, ids, depth + 1);
}

static std::string mode(const ConstGenParticlePtr& tau) {
  std::vector<int> all, vis;
  for (const auto& d : tau->end_vertex()->particles_out()) products(d, all);
  for (int id : all) if (id != 22 && std::abs(id) != 12 && std::abs(id) != 14 && std::abs(id) != 16) vis.push_back(id);
  const int q = tau->pid() > 0 ? -1 : 1;                      // charge of the tau
  std::sort(vis.begin(), vis.end());
  if (vis == std::vector<int>{-11 * q}) return "e";            // tau- -> e- (pdg 11)
  if (vis == std::vector<int>{-13 * q}) return "mu";
  if (vis == std::vector<int>{211 * q}) return "pi";
  std::vector<int> rho{211 * q, 111};
  std::sort(rho.begin(), rho.end());
  if (vis == rho) return "rho";
  return "other";
}

// Pythia-equivalent tau-decay matrix-element code (TauDecays meMode, as written by production/generate.cpp) from the
// decay products before any Pythia decay: 1531 leptons; 1521 one meson (pi or K); 1532 two mesons via a vector
// (pi pi0, K K0, K eta); 1533 K pi0 or K0 pi; 1541 three pions; 1542 three mesons with kaons; 1543 three mesons with an
// eta; 1551 four pions; 1561 five pions; 0 anything else (Pythia's phase-space modes). Photons and neutrinos ignored.
static int channelCode(const ConstGenParticlePtr& tau) {
  std::vector<int> all;
  for (const auto& d : tau->end_vertex()->particles_out()) products(d, all);
  int lep = 0, pi = 0, k = 0, k0 = 0, eta = 0, other = 0;
  for (int id : all) {
    const int a = std::abs(id);
    if (a == 22 || a == 12 || a == 14 || a == 16) continue;
    if (a == 11 || a == 13) ++lep;
    else if (a == 211 || a == 111) ++pi;
    else if (a == 321) ++k;
    else if (a == 130 || a == 310 || a == 311) ++k0;
    else if (a == 221) ++eta;
    else ++other;
  }
  const int mesons = pi + k + k0 + eta;
  if (other) return 0;
  if (lep == 1 && mesons == 0) return 1531;
  if (lep) return 0;
  if (mesons == 1 && (pi == 1 || k == 1)) return 1521;
  if (mesons == 2) {
    if (pi == 2 || (k == 1 && k0 == 1) || (k == 1 && eta == 1)) return 1532;
    if ((k == 1 && pi == 1) || (k0 == 1 && pi == 1)) return 1533;
    return 0;
  }
  if (mesons == 3) {
    if (pi == 3) return 1541;
    if (eta == 1 && pi == 2) return 1543;
    if (k + k0 > 0 && eta == 0) return 1542;
    return 0;
  }
  if (mesons == 4 && pi == 4) return 1551;
  if (mesons == 5 && pi == 5) return 1561;
  return 0;
}

int main(int argc, char** argv) {
  if (argc != 5 && argc != 6) { std::cerr << "usage: kkmc_afterburner DECAYS.cmnd KKMC.hepmc REQUESTED SEED [KEEP]\n"; return 2; }
  const int requested = std::stoi(argv[3]);
  std::set<std::string> keep;
  const std::string keepArg = argc == 6 ? argv[5] : "all";
  if (keepArg != "all") {
    std::stringstream ss(keepArg); std::string item;
    while (std::getline(ss, item, ',')) {
      const auto c = item.find(':');
      static const std::set<std::string> modes{"pi", "rho", "e", "mu", "other"};
      if (c == std::string::npos || !modes.count(item.substr(0, c)) || !modes.count(item.substr(c + 1))) {
        std::cerr << "invalid channel pair " << item << '\n'; return 2;
      }
      keep.insert(item);
    }
  }
  Pythia8::Pythia pythia("", false);
  if (!pythia.readFile(argv[1])) return 3;
  for (const char* s : {"ProcessLevel:all = off", "Random:setSeed = on", "Next:numberCount = 0",
                        "Init:showChangedSettings = off", "Init:showChangedParticleData = off",
                        "Init:showProcesses = off", "Check:event = off"}) pythia.readString(s);
  pythia.readString("Random:seed = " + std::string(argv[4]));
  if (!pythia.init()) return 3;
  const double tau0 = pythia.particleData.tau0(15);   // mm/c
  ReaderAscii in(argv[2]);
  WriterAscii out("events.hepmc3");
  std::ofstream weights("event-weights.csv"), taus("tau-polarimeters.csv");
  weights << "fadgen_record,hepmc_event,generator_trial,weight\n" << std::setprecision(17);
  taus << "hepmc_event,pdg,me_mode,tau_e,tau_px,tau_py,tau_pz,h_e,h_px,h_py,h_pz\n" << std::setprecision(17);
  int n = 0, read = 0, decayed = 0, displaced = 0, missingH = 0, zeroH = 0, massFixed = 0, renormH = 0;
  double maxHH = 0;
  double sumw = 0, sumw2 = 0, sigma = 0, sigmaErr = 0;
  while (n < requested) {
    GenEvent evt(Units::GEV, Units::MM);
    in.read_event(evt);
    if (in.failed()) break;
    ++read;
    evt.set_units(Units::GEV, Units::MM);
    if (evt.cross_section()) { sigma = evt.cross_section()->xsec(); sigmaErr = evt.cross_section()->xsec_err(); }
    // 0. truth-channel filter on the decaying taus
    if (!keep.empty()) {
      std::string plus, minus;
      for (const auto& p : evt.particles())
        if (std::abs(p->pid()) == 15 && p->status() == 2 && p->end_vertex())
          (p->pid() < 0 ? plus : minus) = mode(p);
      if (plus.empty() || minus.empty() || !keep.count(plus + ":" + minus)) continue;
    }
    ++n;
    evt.set_event_number(n);
    // 0b. KKMCee writes the generated mass of its ISR/FSR photons from the four-vector: rounding leaves it slightly
    // negative (-1e-8..-2e-7 GeV) for ~40 % of them, and a negative mass made hepmc2fadgen drop the photon before DELSIM
    // (ZtautauLEP artifacts/far-photon-excess-20261130). Write exactly 0; fail on anything else that is negative.
    for (auto& p : evt.particles()) {
      if (p->status() != 1 || !(p->generated_mass() < 0.)) continue;
      if (p->pid() != 22 || p->generated_mass() < -1e-3) {
        std::cerr << "negative generated mass " << p->generated_mass() << " of final-state pdg " << p->pid() << " in event " << n << '\n';
        return 9;
      }
      p->set_generated_mass(0.);
      ++massFixed;
    }
    // 1. tau decay vertices and polarimeters
    for (auto& p : evt.particles()) {
      if (std::abs(p->pid()) != 15 || p->status() != 2 || !p->end_vertex()) continue;
      const FourVector& P = p->momentum();
      const double m = P.m(), t = tau0 * pythia.rndm.exp();
      auto pv = p->production_vertex();
      FourVector x0 = pv ? pv->position() : FourVector(0, 0, 0, 0);
      p->end_vertex()->set_position(FourVector(x0.x() + P.px() / m * t, x0.y() + P.py() / m * t,
                                               x0.z() + P.pz() / m * t, x0.t() + P.e() / m * t));
      ++displaced;
      std::vector<double> h;
      auto a = p->attribute<VectorDoubleAttribute>("polarimetricInLabFrame");
      if (a) h = a->value();
      else {
        std::istringstream is(p->attribute_as_string("polarimetricInLabFrame"));
        double x; while (is >> x) h.push_back(x);
      }
      if (h.size() != 4) { ++missingH; continue; }
      // (1, h) in the rest frame -> (0, h): subtract (H.P / m^2) P; then |h|^2 = -H.H = 1 and H.P = 0.
      const double He = h[3], Hx = h[0], Hy = h[1], Hz = h[2];
      const double HP = He * P.e() - Hx * P.px() - Hy * P.py() - Hz * P.pz(), f = HP / (m * m);
      double Ge = He - f * P.e(), Gx = Hx - f * P.px(), Gy = Hy - f * P.py(), Gz = Hz - f * P.pz();
      const double hh = -(Ge * Ge - Gx * Gx - Gy * Gy - Gz * Gz);
      const double GP = Ge * P.e() - Gx * P.px() - Gy * P.py() - Gz * P.pz();
      // A polarimeter has 0 <= |h| <= 1: |h| = 1 when a single final helicity configuration contributes (pi, rho, a1,
      // leptons without radiation), |h| < 1 for TAUOLA's radiative leptonic decays (photon polarisation summed) and modes
      // with unobserved spins, h = 0 without spin analysing power (Pythia writes h = 0 for phase-space modes).
      // Numerical precision of the lab vector (boost gamma ~ 26): |h|^2 - 1 has a core spread of ~8e-5 and a rare tail to
      // ~1.5e-3 (pilot 2026-11-30, chunk 1995_93p0 000005: 1.0014 for a tau whose 6-decimal HepMC rounding moves |h|^2
      // by only 1.5e-5, so the error is KKMCee/TAUOLA's own). The old 1e-3 limit failed ~0.6 % of KKMC chunks on such
      // tails. A real error (wrong frame or momentum) gives deviations O(1): fail for |h|^2 > 1 + 1e-2, negative beyond
      // rounding, or H.P != 0; renormalise anything above 1 to |h| = 1 and record the count and the largest |h|^2.
      const bool zero = std::abs(hh) < 1e-6;
      if (hh > 1.0 + 1e-2 || hh < -1e-3 || std::abs(GP) > 1e-6 * P.e()) {
        std::cerr << "polarimeter check failed in event " << n << ": |h|^2 = " << hh << ", H.P = " << GP << '\n'; return 8;
      }
      if (hh > 1.0) { ++renormH; maxHH = std::max(maxHH, hh); }
      const double norm = hh > 1.0 ? 1.0 / std::sqrt(hh) : 1.0;
      Ge *= norm; Gx *= norm; Gy *= norm; Gz *= norm;
      zeroH += zero;
      taus << n << ',' << p->pid() << ',' << channelCode(p) << ',' << P.e() << ',' << P.px() << ',' << P.py() << ','
           << P.pz() << ',' << Ge << ',' << Gx << ',' << Gy << ',' << Gz << '\n';
    }
    // 2. decays of unstable final-state hadrons with Pythia (decay-card stability settings)
    Pythia8::Event& ev = pythia.event;
    ev.reset();
    std::map<int, GenParticlePtr> index;
    for (auto& p : evt.particles()) {
      const int id = p->pid();
      if (p->status() != 1 || !pythia.particleData.isHadron(id) || !pythia.particleData.mayDecay(id) ||
          !pythia.particleData.canDecay(id)) continue;
      const FourVector& P = p->momentum();
      const int i = ev.append(id, 91, 0, 0, P.px(), P.py(), P.pz(), P.e(), P.m());
      FourVector x = p->production_vertex() ? p->production_vertex()->position() : FourVector(0, 0, 0, 0);
      ev[i].vProd(x.x(), x.y(), x.z(), x.t());
      ev[i].tau(pythia.particleData.tau0(id) * pythia.rndm.exp());
      index[i] = p;
    }
    if (!index.empty()) {
      if (!pythia.forceHadronLevel(false)) { std::cerr << "decay failure in event " << n << '\n'; return 4; }
      for (auto& [i, p] : index)
        if (!ev[i].isFinal()) { attach(evt, ev, i, p); ++decayed; }
    }
    const double w = evt.weights().empty() ? 1.0 : evt.weights()[0];
    sumw += w; sumw2 += w * w;
    weights << n << ',' << n << ',' << read << ',' << w << '\n';
    out.write_event(evt);
    if (out.failed()) return 5;
  }
  out.close();
  // Inverse sampling (stop at the requested count): (n - 1) / (read - 1) is unbiased; n / read is biased high.
  const double eff = read > 1 ? (keep.empty() ? 1. : double(n - 1) / (read - 1)) : 0.;
  const double effErr = (!keep.empty() && read > 0) ? std::sqrt(eff * (1 - eff) / read) : 0.;
  const double sigmaKept = sigma * (keep.empty() ? 1. : eff);
  const double sigmaKeptErr = keep.empty() ? sigmaErr
      : std::sqrt(std::pow(sigmaErr * eff, 2) + std::pow(sigma * effErr, 2));
  std::ofstream g("generation.json");
  g << std::setprecision(17) << "{\"requested\":" << requested << ",\"generated\":" << n << ",\"attempts\":" << read
    << ",\"sumw\":" << sumw << ",\"sumw2\":" << sumw2 << ",\"sigma_mb\":" << sigmaKept * 1e-9
    << ",\"sigma_error_mb\":" << sigmaKeptErr * 1e-9
    << ",\"generator\":\"KKMCee + TAUOLA + PHOTOS (key4hep) + kkmc_afterburner\""
    << ",\"kkmc_sigma_pb\":" << sigma << ",\"kkmc_sigma_error_pb\":" << sigmaErr
    << ",\"filter\":{\"keep\":\"" << keepArg << "\",\"events_read\":" << read << ",\"kept\":" << n
    << ",\"efficiency\":" << (keep.empty() ? 1. : eff) << ",\"efficiency_error\":" << effErr << "}"
    << ",\"tau_vertices_displaced\":" << displaced << ",\"hadrons_decayed_by_pythia\":" << decayed
    << ",\"photon_masses_set_to_zero\":" << massFixed << ",\"tau_polarimeters_missing\":" << missingH << ",\"tau_polarimeters_zero\":" << zeroH
    << ",\"tau_polarimeters_renormalised\":" << renormH << ",\"tau_polarimeter_max_norm2\":" << maxHH
    << ",\"tau0_mm\":" << tau0 << "}\n";
  std::cerr << "read " << read << " kept " << n << " displaced taus " << displaced << " decayed hadrons " << decayed
            << " missing H " << missingH << " sigma_pb " << sigmaKept << '\n';
  if (n != requested) { std::cerr << "too few events after the filter: raise trials_per_event\n"; return 7; }
  return (missingH == 0 && weights.good() && taus.good() && g.good()) ? 0 : 6;
}
