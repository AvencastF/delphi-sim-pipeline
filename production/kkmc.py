"""KKMCee + TAUOLA + PHOTOS generation stage (runtime.sh kkmc): KKMCee with the task card, then kkmc_afterburner.

The task (task.json, written by campaign.py run_task) may carry kkmc = {keep: "<tau+>:<tau->,...", trials_per_event: k}
for a truth-channel-filtered sample (catalog fields kkmc_keep_channels, kkmc_trials_per_event): KKMCee then generates
k x requested events and the afterburner keeps the first `requested` in the listed channels; sigma includes the kept
fraction. Without a filter KKMCee generates exactly `requested` events. The raw KKMCee HepMC is removed after the
afterburner succeeds. Output: events.hepmc3, event-weights.csv, tau-polarimeters.csv, generation.json (kkmc_afterburner.cpp).
Usage (inside the stage environment, in the chunk work directory): kkmc.py REQUESTED SEED
"""
import hashlib, json, math, pathlib, shutil, subprocess, sys
P = pathlib.Path

def main():
    requested, seed = map(int, sys.argv[1:])
    if min(requested, seed) < 1:
        raise ValueError('Invalid count or seed')
    root = P.cwd()
    task = json.loads((root/'task.json').read_text())
    opts = task.get('kkmc') or {}
    keep = opts.get('keep', 'all')
    trials = requested if keep == 'all' else int(math.ceil(requested*float(opts['trials_per_event'])))
    raw = root/'kkmc-raw'; raw.mkdir()
    (raw/'kk.input').write_text((root/'card.input').read_text())
    with (root/'kkmc.log').open('w') as log:
        subprocess.run(['KKMCee', '-c', 'kk.input', '-n', str(trials), '-s', str(seed), '-o', 'kk.hepmc'],
                       cwd=raw, stdout=log, stderr=subprocess.STDOUT, check=True)
    subprocess.run(['/build/kkmc_afterburner', '/sim/generators/kkmc/decays.cmnd', str(raw/'kk.hepmc'),
                    str(requested), str(seed), keep], cwd=root, check=True)
    (raw/'kk.hepmc').unlink()
    g = json.loads((root/'generation.json').read_text())
    if g['generated'] != requested:
        raise ValueError('KKMC afterburner kept {} of {} requested events'.format(g['generated'], requested))
    # Provenance kept in every output file (prepare_weights embeds generation.json): KKMCee installation, the electroweak
    # parameters KKMC printed, and the hash of the full log (the log itself is removed with the scratch work area).
    log = (root/'kkmc.log').read_bytes()
    text = log.decode(errors='replace')
    keys = ('SwSq', 'GammZ', 'alfinv', 'alfinvMZ', 'amaz', 'D_swsq', 'D_GamZ', 'D_MW', 'm_MZ', 'KeyELW', 'KeyISR', 'KeyFSR',
            'KeyINT', 'KeyGPS', 'KeyBES', 'KeyPhts', 'itdkRC')
    g['kkmc'] = {'executable': shutil.which('KKMCee'), 'log_sha256': hashlib.sha256(log).hexdigest(),
                 'parameter_lines': [l.strip() for l in text.splitlines() if any(k in l for k in keys)][:60],
                 'filter': opts or {'keep': 'all'}}
    (root/'generation.json').write_text(json.dumps(g, indent=2, allow_nan=False) + '\n')

if __name__ == '__main__':
    main()
