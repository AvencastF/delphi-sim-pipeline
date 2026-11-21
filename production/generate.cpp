// Fixed successful-event target; preserve weights and generator integration uncertainty.
// Avoid closure_gen's accepted-event target and native zero-vertex FADGEN writer.
#include "Pythia8/Pythia.h"
#include "Pythia8/HelicityMatrixElements.h"
#include "Pythia8Plugins/HepMC3.h"
#include "HepMC3/WriterAscii.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

// Polarimeter vector h of every tau decayed by Pythia's TauDecays: the decay density of a tau with spin
// vector s (rest frame) is proportional to 1 + h.s, for tau- and tau+ alike. It is evaluated after the event
// with Pythia's own decay matrix element (channel picked as in TauDecays::createChildren, 8.315) and the
// stored products, tau at rest, h_a = D(+a) - D(-a) for a = x, y, z; written as the lab four-vector H with
// H = (0, h) in the rest frame reached from the lab by a pure boost. No random numbers are used, so the
// generated events are unchanged. Phase-space channels (meMode 0) have no spin dependence: h = 0.
class TauPolarimeter {
  Pythia8::ParticleData& data;
  Pythia8::HMETau2Meson meson;
  Pythia8::HMETau2TwoLeptons leptons;
  Pythia8::HMETau2TwoMesonsViaVector vector2;
  Pythia8::HMETau2TwoMesonsViaVectorScalar vectorScalar2;
  Pythia8::HMETau2ThreePions pions3;
  Pythia8::HMETau2ThreeMesonsWithKaons kaons3;
  Pythia8::HMETau2ThreeMesonsGeneric generic3;
  Pythia8::HMETau2TwoPionsGamma pionsGamma;
  Pythia8::HMETau2FourPions pions4;
  Pythia8::HMETau2FivePions pions5;
  Pythia8::HMETau2PhaseSpace phaseSpace;

  // TauDecays::createChildren, 8.315 (children = tau + products).
  Pythia8::HelicityMatrixElement* element(int meMode, std::size_t children) {
    if (children == 3 && meMode == 1521) return &meson;
    if (children == 4 && meMode == 1531) return &leptons;
    if (children == 4 && meMode == 1532) return &vector2;
    if (children == 4 && meMode == 1533) return &vectorScalar2;
    if (children == 5 && meMode == 1541) return &pions3;
    if (children == 5 && meMode == 1542) return &kaons3;
    if (children == 5 && meMode == 1543) return &generic3;
    if (children == 5 && meMode == 1544) return &pionsGamma;
    if (children == 6 && meMode == 1551) return &pions4;
    if (children == 7 && meMode == 1561) return &pions5;
    return &phaseSpace;
  }

public:
  explicit TauPolarimeter(Pythia8::Pythia& pythia) : data(pythia.particleData) {
    for (Pythia8::HelicityMatrixElement* me : std::vector<Pythia8::HelicityMatrixElement*>{&meson, &leptons,
         &vector2, &vectorScalar2, &pions3, &kaons3, &generic3, &pionsGamma, &pions4, &pions5, &phaseSpace})
      me->initPointers(&pythia.particleData, &pythia.coupSM);
  }

  // meMode of the tau-decay channel whose ordered products equal the stored daughters; -1 if not unique.
  int channel(const Pythia8::Event& event, int tau) {
    const std::vector<int> kids = event[tau].daughterList();
    Pythia8::ParticleDataEntryPtr entry = data.particleDataEntryPtr(15);
    int found = -1, matches = 0;
    for (int c = 0; c < entry->sizeChannels(); ++c) {
      Pythia8::DecayChannel& ch = entry->channel(c);
      if (ch.multiplicity() != int(kids.size())) continue;
      bool same = true;
      for (int k = 0; k < ch.multiplicity() && same; ++k) {
        int id = ch.product(k);
        if (event[tau].id() < 0 && data.hasAnti(id)) id = -id;
        same = id == event[kids[k]].id();
      }
      if (same) { found = ch.meMode(); ++matches; }
    }
    return matches == 1 ? found : -1;
  }

  // Lab four-vector H of a decayed tau (all NaN if the channel is not identified).
  Pythia8::Vec4 operator()(const Pythia8::Event& event, int tau, int meMode) {
    const double nan = std::nan("");
    if (meMode < 0) return Pythia8::Vec4(nan, nan, nan, nan);
    const Pythia8::Vec4 lab = event[tau].p();
    std::vector<Pythia8::Vec4> rest;
    for (int kid : event[tau].daughterList()) {
      Pythia8::Vec4 p = event[kid].p();
      p.bstback(lab);
      rest.push_back(p);
    }
    double h[3];
    // Proper (cyclic) rotations bring axis x, y, z onto z: new (x, y, z) = old (y, z, x), (z, x, y), (x, y, z).
    const int order[3][3] = {{1, 2, 0}, {2, 0, 1}, {0, 1, 2}};
    for (int a = 0; a < 3; ++a) {
      std::vector<Pythia8::HelicityParticle> p;
      p.emplace_back(event[tau], &data);
      p[0].direction = -1;
      p[0].p(0., 0., 0., event[tau].m());   // exactly at rest: spinor basis along +-z
      for (std::size_t k = 0; k < rest.size(); ++k) {
        const double v[3] = {rest[k].px(), rest[k].py(), rest[k].pz()};
        p.emplace_back(event[event[tau].daughterList()[k]], &data);
        p.back().p(v[order[a][0]], v[order[a][1]], v[order[a][2]], rest[k].e());
      }
      Pythia8::HelicityMatrixElement* me = element(meMode, p.size())->initChannel(p);
      me->calculateD(p);
      // At rest, index 0 is spin +z and index 1 spin -z for tau- and tau+ (HelicityParticle::wave).
      const double up = std::real(p[0].D[0][0]), down = std::real(p[0].D[1][1]);
      h[a] = (up - down) / (up + down);
    }
    Pythia8::Vec4 H(h[0], h[1], h[2], 0.);
    H.bst(lab);
    return H;
  }
};

int main(int argc, char** argv) {
  if (argc != 3) { std::cerr << "usage: generate CARD COUNT\n"; return 2; }
  const int requested = std::stoi(argv[2]);
  if (requested <= 0 || requested > 10000000) return 2;
  Pythia8::Pythia pythia;
  if (!pythia.readFile(argv[1]) || !pythia.init()) return 3;
  pythia.settings.writeFile("resolved-settings.cmnd", true);
  pythia.particleData.list(15);
  pythia.particleData.list(23);
  Pythia8::Pythia8ToHepMC bridge;
  HepMC3::WriterAscii output("events.hepmc3");
  std::ofstream weights("event-weights.csv");
  weights << "fadgen_record,hepmc_event,weight\n" << std::setprecision(17);
  TauPolarimeter polarimeter(pythia);
  std::ofstream taus("tau-polarimeters.csv");
  taus << "hepmc_event,pdg,me_mode,tau_e,tau_px,tau_py,tau_pz,h_e,h_px,h_py,h_pz\n" << std::setprecision(17);
  int tauCount = 0, tauUnidentified = 0;
  double pionCheck = 0;   // max |h - sign p_meson| over tau -> nu pi/K (meMode 1521): sign convention guard
  int generated = 0, attempts = 0;
  double sumw = 0, sumw2 = 0;
  while (generated < requested && attempts < requested * 3) {
    ++attempts;
    if (!pythia.next()) continue;
    HepMC3::GenEvent event(HepMC3::Units::GEV, HepMC3::Units::MM);
    bridge.fill_next_event(pythia, &event);
    event.set_event_number(generated + 1);
    output.write_event(event);
    if (output.failed()) return 4;
    ++generated;
    const double w = pythia.info.weight();
    sumw += w; sumw2 += w*w;
    weights << generated << ',' << event.event_number() << ',' << w << '\n';
    const Pythia8::Event& record = pythia.event;
    for (int i = 0; i < record.size(); ++i) {
      if (record[i].idAbs() != 15 || record[i].isFinal()) continue;
      const std::vector<int> kids = record[i].daughterList();
      if (kids.empty() || std::any_of(kids.begin(), kids.end(),
                                      [&](int k) { return record[k].idAbs() == 15; })) continue;   // a copy
      const int meMode = polarimeter.channel(record, i);
      const Pythia8::Vec4 H = polarimeter(record, i, meMode), P = record[i].p();
      ++tauCount; tauUnidentified += meMode < 0;
      if (meMode == 1521) {
        Pythia8::Vec4 h = H, meson = record[kids[1]].p();
        h.bstback(P); meson.bstback(P);
        const double sign = record[i].id() > 0 ? 1. : -1., norm = meson.pAbs();
        for (double d : {h.px() - sign * meson.px() / norm, h.py() - sign * meson.py() / norm,
                         h.pz() - sign * meson.pz() / norm})
          pionCheck = std::max(pionCheck, std::abs(d));
      }
      taus << generated << ',' << record[i].id() << ',' << meMode << ',' << P.e() << ',' << P.px() << ','
           << P.py() << ',' << P.pz() << ',' << H.e() << ',' << H.px() << ',' << H.py() << ',' << H.pz() << '\n';
    }
  }
  output.close();
  pythia.stat();
  std::ofstream summary("generation.json");
  summary << std::setprecision(17)
          << "{\"requested\":" << requested << ",\"generated\":" << generated
          << ",\"attempts\":" << attempts << ",\"sumw\":" << sumw
          << ",\"sumw2\":" << sumw2
          << ",\"sigma_mb\":" << pythia.info.sigmaGen()
          << ",\"sigma_error_mb\":" << pythia.info.sigmaErr()
          << ",\"tau_polarimeters\":" << tauCount
          << ",\"tau_polarimeters_unidentified\":" << tauUnidentified
          << ",\"tau_polarimeter_pion_check\":" << pionCheck << "}\n";
  if (pionCheck > 1e-6) { std::cerr << "tau polarimeter sign check failed: " << pionCheck << '\n'; return 6; }
  return generated == requested && weights.good() && taus.good() && summary.good() ? 0 : 5;
}
