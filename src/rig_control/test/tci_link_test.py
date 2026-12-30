#!/usr/bin/env python3
"""End-to-end test of FreeDV's TCI link against the panels' own TCI servers, with
stand-in radios.  python3 tci_link_test.py <tci_link_test program> <k3panel dir> <FT-991a-Companion dir>"""
import importlib.util, os, random, socket, subprocess, sys, tempfile, threading, time
import numpy as np
PROG, K3, FT = map(os.path.abspath, sys.argv[1:4])
bad = 0
def check(ok, what):
    global bad; bad += not ok; print('  PASS ' if ok else '  FAIL ', what, flush=True)
def load(path, name):
    sys.modules.pop('tcibridge', None); d = os.path.dirname(os.path.dirname(path))
    sys.path.insert(0, d); s = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(s); s.loader.exec_module(m); sys.path.remove(d); return m
def until(f, t=5):
    end = time.time() + t
    while time.time() < end:
        if f(): return True
        time.sleep(.01)
    return False
def freeport():
    with socket.socket() as s: s.bind(('127.0.0.1', 0)); return s.getsockname()[1]
class Prog:
    def __init__(self, port):
        self.raw = tempfile.mktemp(); self.lines = []
        self.p = subprocess.Popen([PROG, str(port), self.raw], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        threading.Thread(target=lambda: [self.lines.append(l.strip()) for l in self.p.stdout], daemon=True).start()
    def do(self, s): self.p.stdin.write(s + '\n'); self.p.stdin.flush()
    def end(self): self.do('quit'); self.p.wait(10); return np.fromfile(self.raw, '<i2') / 32768
def breaks(x, f, rate):
    """Samples where a steady tone is not its own continuation (a gap, repeat or splice)."""
    w = 2 * np.pi * f / rate; r = x[2:] - 2 * np.cos(w) * x[1:-1] + x[:-2]
    return int(np.sum(np.abs(r) > .02))
def run(name, k3):
    print(name); m = load((K3 + '/tests/test_tcibridge.py') if k3 else (FT + '/tests/test-tcibridge.py'), 'fakes')
    log, radio = [], m.Radio(); host = None if k3 else m.Host()
    tci = m.TciBridge(radio, log=log.append) if k3 else m.TciBridge(radio, host, log=log.append)
    port = freeport(); p = Prog(port)
    check(until(lambda: any(l.startswith('error') for l in p.lines)), 'server off: FreeDV reports it')
    time.sleep(1.5); check(sum(l.startswith('error') for l in p.lines) == 1, '... once only')
    tci.start(port)
    check(until(lambda: 'connected' in p.lines), 'connects by itself once the server is on')
    check(until(lambda: any(l.startswith('freq 14074000') for l in p.lines)), 'reads the frequency')
    p.do('freq 14236000')
    check(until(lambda: ('FA00014236000;' in radio.sent) if k3 else (('freq', 'A', 14236000) in radio.sent)), 'sets the frequency')
    check(until(lambda: ('MD6;DT0;' in radio.sent) if k3 else (('mode', 'PKTUSB') in radio.sent)), 'sets data mode')
    # receive: a 1000 Hz tone for 4 s, packets up to 40 ms late
    rate, n = (8000, 160) if k3 else (48000, 480); t0 = time.time(); k = 0
    while k * n < 4 * rate:
        while time.time() < t0 + k * n / rate: time.sleep(.001)
        if random.random() < .03: time.sleep(random.random() * .04)
        x = (np.sin(2 * np.pi * 1000 * (np.arange(n) + k * n) / rate) * 16000).astype('<i2').tobytes()
        tci.rx_audio(k, x, rate) if k3 else tci.rx_audio(x, rate, n); k += 1
    time.sleep(.2)
    # transmit 3 s, twice
    for over in (1, 2):
        frames = radio.link.frames if k3 else host.frames; del frames[:]
        p.do('tx'); check(until(lambda: tci._tx is not None), f'over {over}: keys'); time.sleep(3)
        p.do('rx'); check(until(lambda: tci._tx is None), f'over {over}: unkeys')
        got = np.concatenate([np.frombuffer(f, '<i2') if f else np.zeros(n) for f in list(frames)]) / 32768
        on = np.flatnonzero(np.abs(got) > .05); body = got[on[0]:on[-1] + 1]
        edge = rate // 20; sec = len(body) / rate
        lost = sum(f is None for f in list(frames)[on[0] // n:on[-1] // n + 1])
        check(2.85 < sec < 3.15, f'over {over}: {sec:.2f} s of 3 s reached the radio')
        check(lost == 0 and breaks(body[edge:-edge], 1500, rate) == 0, f'over {over}: no gaps')
        time.sleep(.5)
    check(sum(l.startswith('error') for l in p.lines) == 1, 'no errors reported in normal use')
    # refused: the operator is already keyed
    if k3: radio.link.ptt = True
    else: radio.state['ptt'] = True
    p.do('tx'); check(until(lambda: any('did not start' in l for l in p.lines)), 'refused keying is reported')
    p.do('rx'); time.sleep(.4)
    if k3: radio.link.ptt = False
    else: radio.state['ptt'] = False
    # the panel's stop button
    p.do('tx'); until(lambda: tci._tx is not None); time.sleep(.5)
    tci._end_tx('test'); check(until(lambda: any('stopped transmitting' in l for l in p.lines)), 'stop at the panel is reported')
    p.do('rx'); time.sleep(.4)
    p.do('tx'); until(lambda: tci._tx is not None); time.sleep(.3); tci.stop()
    for c in list(tci._clients): c.close()
    check(until(lambda: any('lost while transmitting' in l for l in p.lines)), 'link lost while transmitting is reported')
    ptt = lambda: radio.link.ptt if k3 else radio.state['ptt']
    check(until(lambda: not ptt()), 'and the radio is unkeyed');
    rx = p.end(); on = np.flatnonzero(np.abs(rx) > .1); body = rx[on[0]:on[-1] + 1][2400:-2400]
    check(abs((len(body) + 4800) / 48000 - 4) < .05, f'receive: {(len(body) + 4800) / 48000:.2f} s of 4 s arrived')
    check(breaks(body, 1000, 48000) == 0, 'receive: no gaps or silence, despite late packets')
    if log: print('  panel log:', log)
    if bad: print('  FreeDV:', p.lines)
run('K3 (k3panel)', True); run('FT-991A (FT-991a-Companion)', False)
print('ALL PASS' if not bad else f'{bad} FAILED'); sys.exit(bool(bad))
