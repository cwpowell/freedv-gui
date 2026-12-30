#!/usr/bin/env python3
"""Tests FreeDV with a network radio over TCI (Settings > Radio), against the
panels' own TCI servers with stand-in radios.

    K3PANEL=~/k3panel FT991A=~/FT-991a-Companion K4COMPANION=~/K4-Companion \
        python3 test_link_radio.py [ft991a] [k3] [k4c] [k4] [k4opus] [k4tls]

Run from the build folder. A panel whose variable isn't set is left out.
"""
import importlib.util
import os
import socket
import subprocess
import sys
import threading
import time

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import freedvtest
from freedvtest.audio import Speech, record, record_level, tone_share
from test_main_window import (MICROPHONE, SPEAKER, SPEAKER_MONITOR, audio_devices, check, check_equal, settings,
                              start_modem, stop_modem, wait_for_transmit)


def fakes(path):
    """The stand-in radio (and audio) from a panel's own tests."""
    sys.modules.pop("tcibridge", None)
    folder = os.path.dirname(os.path.dirname(path))
    sys.path.insert(0, folder)
    spec = importlib.util.spec_from_file_location("fakes", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    sys.path.remove(folder)
    return module


class Panel:
    def __init__(self, k3):
        self.k3, self.log = k3, []
        if k3:
            m = fakes(os.path.join(os.path.expanduser(os.environ["K3PANEL"]), "tests", "test_tcibridge.py"))
            self.radio, self.rate, self.frame = m.Radio(), 8000, 160
            self.radio.params.update(MD="2", BW="0400", IS=" 2000")
            send = self.radio.send
            def sent(cmd):                   # the K3 does as it's told, bandwidth included
                send(cmd)
                if cmd[:2] in ("BW", "IS") and len(cmd) > 3: self.radio.params[cmd[:2]] = cmd[2:-1]
            self.radio.send = sent
            self.frames = self.radio.link.frames
            self.tci = m.TciBridge(self.radio, log=self.log.append)
        else:
            m = fakes(os.path.join(os.path.expanduser(os.environ["FT991A"]), "tests", "test-tcibridge.py"))
            self.radio, self.host, self.rate, self.frame = m.Radio(), m.Host(), 48000, 480
            self.frames = self.host.frames
            self.tci = m.TciBridge(self.radio, self.host, log=self.log.append)
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = s.getsockname()[1]
        if not k3: self.host.width = 3200
        self.tci.start(self.port)
        self.audio, self.running, self.seq = None, True, 0
        threading.Thread(target=self._receive, daemon=True).start()

    def _receive(self):
        """Received audio, all the time, as from a radio: self.audio, or a little noise."""
        began = time.monotonic()
        while self.running:
            time.sleep(max(0, began + self.seq * self.frame / self.rate - time.monotonic()))
            audio = self.audio
            if audio is not None and len(audio) >= self.frame:
                block, self.audio = audio[:self.frame], audio[self.frame:]
            else:
                block = np.random.normal(0, 30, self.frame)
            pcm = np.asarray(block).astype("<i2").tobytes()
            if self.k3:
                self.tci.rx_audio(self.seq & 0xffff, pcm, self.rate)
            else:
                self.tci.rx_audio(pcm, self.rate, self.frame)
            self.seq += 1

    def band(self, hz=None):
        """The bandwidth and its center; or hz: the operator sets the bandwidth."""
        if hz is not None:
            if self.k3: self.radio.params["BW"] = "%04d" % (hz // 10)
            else: self.host.width = hz
        return (int(self.radio.params["BW"]) * 10, int(self.radio.params["IS"])) if self.k3 else (self.host.width, 1500)

    def frequency_set(self, hz):
        return ("FA%011d;" % hz in self.radio.sent) if self.k3 else (("freq", "A", hz) in self.radio.sent)

    def keyed(self):
        return self.tci.transmitting() if not self.k3 else self.tci._tx is not None

    def sent(self):
        return np.concatenate([np.frombuffer(f, "<i2") if f else np.zeros(self.frame) for f in list(self.frames)])


class K4CompanionPanel:
    """K4 Companion's own TCI server classes, taken from its source, with a
    stand-in for the K4 and for the rest of the program. Needs PyQt6."""
    def __init__(self):
        import re, types, collections, math, struct, base64, hashlib
        from PyQt6.QtCore import QCoreApplication, QObject, QTimer, pyqtSignal
        from PyQt6.QtNetwork import QHostAddress, QTcpServer
        source = open(os.path.join(os.path.expanduser(os.environ["K4COMPANION"]), "k4companion")).read()
        code = "\n".join(re.search(r"^class %s\(.*?(?=^class )" % name, source, re.M | re.S).group(0)
                         for name in ("StreamResampler", "TciSignals", "TciTransmission", "TciServer"))
        panel = self
        self.k3, self.log, self.rate, self.frame = False, [], 12000, 720
        self.frames, self.sent_cmds, self.audio, self.running, self.peak = [], [], None, True, 0
        params = self.params = {"FA": "00014074000", "FB": "00014076000", "MD": "2", "MD$": "2", "DT": "0",
                                "FT": "0", "TR": "R", "TU": "0", "SB": "0", "PC": "050H", "RT": "0", "XT": "0",
                                "RO": "+0000", "KS": "025", "BN": "05"}

        class K4:
            connected = True
            def k4_parameter(self, base): return params.get(base)
            def send_cmds(self, cmds):
                panel.sent_cmds.append(cmds)
                for c in filter(None, cmds.split(";")):
                    base = re.match(r"[A-Z]+\$?", c).group(0)
                    if base in ("TRT", "TRR"): base, value = "TR", c[2:]
                    else: value = c[len(base):]
                    QTimer.singleShot(60, lambda b=base, v=value: panel._report(b, v))

        class Settings:
            def getint(self, section, name, default, **limits): return default

        class Server: k4_server, settings = K4(), Settings()

        class Audio:
            k4_sample_rate = 12000
            transmission = None
            @classmethod
            def set_transmission(cls, t): cls.transmission = t

        class Poll:
            @staticmethod
            def call(ms, function): QTimer.singleShot(ms, function)

        class XvtrBands:
            bands = {}
            on_xvtr = staticmethod(lambda band: False)
            add_listener = staticmethod(lambda function, lasting=False: None)

        class VFO: high_frequency_limit, xvtr_frequency_limit = 54000000, 99999999999
        space = dict(numpy=np, collections=collections, threading=threading, time=time, math=math, struct=struct,
                     base64=base64, hashlib=hashlib, QObject=QObject, QTimer=QTimer, pyqtSignal=pyqtSignal,
                     QHostAddress=QHostAddress, QTcpServer=QTcpServer, Server=Server, Audio=Audio, Poll=Poll,
                     XvtrBands=XvtrBands, VFO=VFO, dprint=self.log.append, dprint_tci=lambda s: None)
        exec(compile(code, "k4companion", "exec"), space)
        self.server, self.Audio = space["TciServer"], Audio
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = self.server.port = s.getsockname()[1]
        ready = threading.Event()
        self.jobs = collections.deque()

        def qt():
            self.app = QCoreApplication([])
            self.server.start()
            timer = QTimer()
            timer.timeout.connect(lambda: [self.jobs.popleft()() for _ in range(len(self.jobs))])
            timer.start(20)
            ready.set()
            self.app.exec()
        threading.Thread(target=qt, daemon=True).start()
        ready.wait(5)
        self.tci = types.SimpleNamespace(_clients=self.server.clients, client_count=lambda: len(self.server.clients),
                                         stop=self._stop)
        threading.Thread(target=self._receive, daemon=True).start()

    def _stop(self):
        def stop():
            self.server.server.close()
            for s in list(self.server.clients): s.close()
        self.jobs.append(stop)
        time.sleep(0.3)

    def _report(self, base, value):
        self.params[base] = value
        if base == "TR" and value == "T" and self.Audio.transmission is not None:
            threading.Thread(target=self._transmit, args=(self.Audio.transmission,), daemon=True).start()
        self.server.on_k4_response(base, value)

    def _transmit(self, transmission):
        """As Audio.k4_tx_generated_loop: a frame read each frame's time, a little ahead."""
        start, sent, period = time.perf_counter(), 0, self.frame / self.rate
        while True:
            samples = transmission.read(self.frame)
            if samples is None:
                return
            delay = start + sent * period - 0.1 - time.perf_counter()
            if delay > 0:
                time.sleep(delay)
            self.frames.append((samples * 32767).astype("<i2").tobytes())
            sent += 1

    def _receive(self):
        """As the K4 does, sending a remote no audio while transmitting."""
        began, n = time.monotonic(), 0
        while self.running:
            time.sleep(max(0, began + n * self.frame / self.rate - time.monotonic()))
            n += 1
            audio = self.audio
            if audio is not None and len(audio) >= self.frame:
                block, self.audio = audio[:self.frame], audio[self.frame:]
            else:
                block = np.random.normal(0, 30, self.frame)
            if self.params["TR"] != "T":
                self.server.feed_audio(np.repeat(np.asarray(block) / 32768 / self.server.rx_gain, 2))

    def frequency_set(self, hz):
        return any("FA%011d;" % hz in c for c in self.sent_cmds)

    def keyed(self):
        return self.params["TR"] == "T"

    def sent(self):
        return np.concatenate([np.frombuffer(f, "<i2") for f in list(self.frames)])


class FakeK4:
    """Stands in for a K4's remote server (the SHA-384 password, port 9205), as strict as
    the real one about what it needs before it does anything."""
    password = "s3cret \u00fc"

    def __init__(self, opus, tls=False):
        import types
        self.tls = tls
        self.k3, self.log, self.rate, self.frame, self.opus = False, [], 12000, 720, opus
        self.frames, self.cmds, self.audio, self.running = [], [], None, True
        self.alc_forced, self.alc_seen, self.connection, self.accepting = None, [], None, True
        if opus:
            self._load_opus()
        self.listener = socket.create_server(("127.0.0.1", 0))
        self.port = self.listener.getsockname()[1]
        self.clients = []
        if tls:                              # needs Python 3.13
            self.inner = self.port
            self.outer = socket.create_server(("127.0.0.1", 0))
            self.port = self.outer.getsockname()[1]
            threading.Thread(target=self._accept_tls, daemon=True).start()
        self.tci = types.SimpleNamespace(_clients=self.clients, client_count=lambda: len(self.clients), stop=self._stop)
        threading.Thread(target=self._accept, daemon=True).start()

    def _load_opus(self):
        import ctypes, ctypes.util
        o = self.lib = ctypes.CDLL(ctypes.util.find_library("opus"))
        o.opus_encoder_create.restype = o.opus_decoder_create.restype = ctypes.c_void_p
        e = ctypes.c_int()
        self.enc = ctypes.c_void_p(o.opus_encoder_create(12000, 2, 2049, ctypes.byref(e)))
        self.dec = ctypes.c_void_p(o.opus_decoder_create(12000, 1, ctypes.byref(e)))

    def _accept_tls(self):
        while self.accepting:
            try:
                sock, _ = self.outer.accept()
            except OSError:
                return
            threading.Thread(target=self._serve_tls, args=(sock,), daemon=True).start()

    def _serve_tls(self, sock):
        """The encrypted port: the password is the key, and no digest is sent."""
        import select, ssl
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.maximum_version = ssl.TLSVersion.TLSv1_2
        context.set_ciphers("PSK")
        context.set_psk_server_callback(lambda identity: self.password.encode())
        try:
            tls = context.wrap_socket(sock, server_side=True)
        except (ssl.SSLError, OSError):
            self.log.append("wrong password")
            sock.close()
            return
        self.suite = tls.cipher()[:2]
        inner = socket.create_connection(("127.0.0.1", self.inner))
        try:
            while True:
                ready = [tls] if tls.pending() else select.select([tls, inner], [], [], 1)[0]
                for s in ready:
                    data = s.recv(65536)
                    if not data:
                        return
                    (inner if s is tls else tls).sendall(data)
        except OSError:
            pass
        finally:
            inner.close()
            tls.close()

    def _stop(self):
        self.accepting = False
        if self.tls:
            self.outer.shutdown(socket.SHUT_RDWR)
            self.outer.close()
        self.listener.shutdown(socket.SHUT_RDWR)
        self.listener.close()
        for c in list(self.clients):
            c.close()

    def _accept(self):
        while self.accepting:
            try:
                sock, _ = self.listener.accept()
            except OSError:
                return
            threading.Thread(target=self._serve, args=(sock,), daemon=True).start()

    def _send(self, payload):
        c = self.connection
        if c is not None:
            with self.lock:
                try:
                    c.sendall(b"\xfe\xfd\xfc\xfb" + len(payload).to_bytes(4, "big") + payload + b"\xfb\xfc\xfd\xfe")
                except OSError:
                    pass

    def _cat(self, text):
        self._send(b"\0\0\0" + text.encode())

    def _serve(self, sock):
        import hashlib
        data = hashlib.sha384(self.password.encode()).hexdigest().encode() if self.tls else b""
        while len(data) < 96:
            more = sock.recv(4096)
            if not more:
                return
            data += more
        if data[:96].decode() != hashlib.sha384(self.password.encode()).hexdigest():
            self.log.append("wrong password")
            sock.close()
            return
        data = data[96:]
        self.lock = threading.Lock()
        self.state = {"FA": "00014074000", "FB": "00014076000", "MD": "2", "DT": "1", "FT": "0", "TQ": "0", "TS": "0", "PC": "050H",
                      "BW": "0400", "IS": "0200"}
        self.em = self.sl = None
        self.ready = self.meters = self.unkeyed = False
        self.seq, self.peak, self.heard = None, 0, time.monotonic()
        self.connection = sock
        self.clients.append(sock)
        threading.Thread(target=self._receive, args=(sock,), daemon=True).start()
        self._cat("ID017;")
        try:
            while True:
                while len(data) >= 12:
                    assert data[:4] == b"\xfe\xfd\xfc\xfb", "bad framing"
                    n = int.from_bytes(data[4:8], "big")
                    if len(data) < n + 12:
                        break
                    payload, data = data[8:8 + n], data[12 + n:]
                    if payload[0] == 0:
                        for c in filter(None, payload[3:].decode().split(";")):
                            self._command(c)
                    elif payload[0] == 1:
                        self._transmitted(payload)
                if time.monotonic() - self.heard > 5:
                    self.log.append("no keep-alive")
                more = sock.recv(65536)
                if not more:
                    break
                data += more
        except OSError:
            pass
        finally:
            self.state["TQ"] = "0"
            if sock in self.clients:
                self.clients.remove(sock)
            sock.close()

    def _command(self, c):
        self.cmds.append(c)
        if c.startswith("PING"): self.heard = time.monotonic()
        elif c == "RDY": self.ready = True
        elif c.startswith("EM"): self.em = int(c[2:])
        elif c.startswith("SL"): self.sl = int(c[2:])
        elif c in ("TM0", "TM1"): self.meters = c == "TM1"
        elif c == "RX": self.state["TQ"], self.unkeyed = "0", True
        elif c == "TM" and self.meters and not getattr(self, "meters_broken", False):
            alc = 0
            if self.state["TQ"] == "1" and self.peak:
                # 4 bars for RADE at 100%, and 2 more for each 3 dB
                alc = int(round(max(0, 4 + 20 * np.log10(self.peak / (0.63 / 80)) / 1.5)))
                alc = alc if self.alc_forced is None else self.alc_forced
                self.alc_seen.append(alc)
            self._cat("TM%03d000%03d010;" % (min(alc, 20), 25 if alc and self.state["TS"] == "0" else 0))
        elif c in self.state: self._cat(c + self.state[c] + ";")
        elif c[:2] in self.state and c[2:3] not in ("", "$"): self.state[c[:2]] = c[2:]

    def band(self, hz=None):
        if hz is not None: self.state["BW"] = "%04d" % (hz // 10)
        return int(self.state["BW"]) * 10, int(self.state["IS"]) * 10

    def _transmitted(self, p):
        mode, n, data = p[3], p[4] | p[5] << 8, p[7:]
        if mode != self.em or n != 720 or self.sl != 3:
            self.log.append("audio in EM%d, %d samples, with EM%s SL%s" % (mode, n, self.em, self.sl))
        if self.state["TQ"] == "0":
            self.state["TQ"], self.seq = "1", None
            if self.state["MD"] in "69" and self.state["DT"] != "0":
                self.log.append("keyed in DATA sub-mode " + self.state["DT"])
        elif self.seq is not None and p[2] != (self.seq + 1) & 255:
            self.log.append("audio packet out of sequence")
        self.seq = p[2]
        self.on_air = getattr(self, "on_air", 0) + (self.state["TS"] == "0")
        if mode == 1:
            x = np.frombuffer(data, "<i2")[::2] / 32768
        else:
            import ctypes
            out = np.zeros(720, dtype="<f4")
            self.lib.opus_decode_float(self.dec, data, len(data), out.ctypes.data_as(ctypes.c_void_p), 720, 0)
            x = out
        self.peak = float(np.abs(x).max())
        # Louder than it came, for the test's own thresholds
        self.frames.append(np.clip(x * 80 * 32767, -32767, 32767).astype("<i2").tobytes())

    def _receive(self, sock):
        began, n = time.monotonic(), 0
        while self.connection is sock and sock.fileno() >= 0:
            time.sleep(max(0, began + n * 0.06 - time.monotonic()))
            n += 1
            audio = self.audio
            if audio is not None and len(audio) >= self.frame:
                block, self.audio = audio[:self.frame], audio[self.frame:]
            else:
                block = np.random.normal(0, 30, self.frame)
            if not self.ready or self.em is None or self.state["TQ"] == "1":
                continue
            block = np.repeat(np.asarray(block, dtype=float), 2)
            if self.em == 1:
                body = np.round(block / 16).astype("<i2").tobytes()
            else:
                import ctypes
                pcm, out = (block / 32768 / 32).astype("<f4"), ctypes.create_string_buffer(4000)
                size = self.lib.opus_encode_float(self.enc, pcm.ctypes.data_as(ctypes.c_void_p), 720, out, 4000)
                body = out.raw[:size]
            self._send(bytes((1, 1, n & 255, self.em, 720 & 255, 720 >> 8, 0)) + body)

    def frequency_set(self, hz):
        return "FA%011d" % hz in self.cmds

    def keyed(self):
        return self.connection is not None and self.state["TQ"] == "1"

    def sent(self):
        return np.concatenate([np.frombuffer(f, "<i2") for f in list(self.frames)])


def screenshot(name):
    folder = os.environ.get("SCREENSHOTS")
    if folder:
        time.sleep(0.7)
        subprocess.run(["import", "-window", "root", os.path.join(folder, name + ".png")])


def run(name):
    k3 = name == "k3"
    kind, index, port = {"k3": ("K3", 1, "40002"), "ft991a": ("FT-991A", 2, "40003"),
                         "k4c": ("K4Companion", 3, "40001"), "k4": ("K4", 0, "9205"),
                         "k4opus": ("K4Opus", 0, "9205"), "k4tls": ("K4Encrypted", 0, "9205")}[name]
    k4 = name.startswith("k4") and name != "k4c"
    panel = K4CompanionPanel() if name == "k4c" else FakeK4(name == "k4opus", name == "k4tls") if k4 else Panel(k3)
    config = settings(Reporting__Frequency=14236000, Hamlib__UseForPTT=False)
    # The radio's own sound devices aren't needed, so they aren't set.
    config["/Audio/soundCard1InDeviceName"] = "none"
    config["/Audio/soundCard1OutDeviceName"] = "none"
    config["/Audio/soundCard1InSampleRate"] = -1
    config["/Audio/soundCard1OutSampleRate"] = -1
    with audio_devices(), freedvtest.start(settings=config) as app:
        app.wait_for_window("main")
        app.menu("Settings/Edit Settings...")
        app.wait_for_window("settings")
        app.set_value("settings.notebook", "Radio")
        app.set_value("settings.ckUseHamlibPTT", True)
        app.set_value("settings.ckUseLinkRadio", True)
        check_equal(app.get("settings.ckUseHamlibPTT")["value"], False, "Hamlib on with a network radio")
        app.set_value("settings.cbLinkRadioType", index=index)
        check_equal(app.get("settings.tcLinkRadioPort")["value"], port, "Port offered")
        check_equal(app.get("settings.tcLinkRadioPassword")["enabled"], k4, "Password box enabled")
        if k4:
            app.set_value("settings.tcLinkRadioPassword", "wrong")
            if name == "k4tls":
                app.set_value("settings.ckLinkRadioK4Encrypt", True)
                check_equal(app.get("settings.tcLinkRadioPort")["value"], "9204", "Encrypted port offered")
            app.set_value("settings.cbLinkRadioK4Audio", index=1 if name == "k4opus" else 0)
        if name == "k4c":
            check_equal(app.get("settings.cbLinkRadioBandwidth")["enabled"], False, "Bandwidth with K4 Companion")
        else:
            app.set_value("settings.cbLinkRadioBandwidth", index=3)
        screenshot(kind + "_radio")
        app.set_value("settings.tcLinkRadioPort", str(panel.port))
        app.set_value("settings.notebook", "RX Audio")
        check_equal(app.get("settings.lcSoundCard1InDevice")["enabled"], False, "Radio audio input enabled")
        screenshot(kind + "_rxaudio")
        app.set_value("settings.notebook", "TX Audio")
        check_equal(app.get("settings.lcSoundCard2OutDevice")["enabled"], False, "Radio audio output enabled")
        check_equal(app.get("settings.lcSoundCard2InDevice")["enabled"], True, "Microphone enabled")
        screenshot(kind + "_txaudio")
        app.click("settings.sdbSizer5OK")
        app.wait_for_window_closed("settings")

        if k4:
            app.click("main.btnOnOff")
            app.wait_until(lambda: any("Check the password" in str(b) for b in app.message_boxes()),
                           description="FreeDV to say that the password is wrong")
            app.wait_until(lambda: app.get("main.btnOnOff")["enabled"])
            app.message_boxes(clear=True)
            stop_modem(app)
            app.menu("Settings/Edit Settings...")
            app.wait_for_window("settings")
            app.set_value("settings.notebook", "Radio")
            app.set_value("settings.tcLinkRadioPassword", FakeK4.password)
            app.click("settings.sdbSizer5OK")
            app.wait_for_window_closed("settings")
            print("  a wrong password is reported")
        start_modem(app)
        app.wait_until(lambda: panel.tci.client_count() == 1 if not k3 else len(panel.tci._clients) == 1,
                       description="the TCI connection")
        app.wait_until(lambda: panel.frequency_set(14236000), description="the frequency to be set")
        print("  connected, frequency set", getattr(panel, "suite", ""))
        if name != "k4c":
            own = (4000, 2000) if k3 or k4 else (3200, 1500)
            check_equal(panel.band(), own, "Bandwidth before")
            app.wait_until(lambda: panel.band() == (2800, 1500), description="the bandwidth to be set")
        time.sleep(1)

        # Analog receive: a tone from the radio is heard, and is a clean tone.
        app.click("main.btnAnalog")
        time.sleep(1)
        n = np.arange(panel.rate * 8)
        panel.audio = 8000 * np.sin(2 * np.pi * 1000 * n / panel.rate)
        time.sleep(2)
        heard = record(SPEAKER_MONITOR, 2.0)[0]
        share = tone_share(heard, 1000.0)
        check(share > 0.95, "Tone from the radio isn't heard clean (share %.3f)" % share)
        print("  analog receive: tone share %.3f" % share)
        app.click("main.btnAnalog")
        panel.audio = None
        time.sleep(1)

        # RADE transmit, of speech, then the same thing received.
        with Speech(MICROPHONE):
            time.sleep(1)
            del panel.frames[:]
            app.click("main.btnPTT")
            wait_for_transmit(app)
            app.wait_until(panel.keyed, description="the radio to be keyed")
            if k4:
                panel.alc_seen.clear()
            time.sleep(12)
            app.click("main.btnPTT")
            wait_for_transmit(app, False)
        app.wait_until(lambda: not panel.keyed(), description="the radio to be unkeyed")
        sent = panel.sent()
        loud = np.flatnonzero(np.abs(sent) > 300)
        check(len(loud) > 0, "Nothing was transmitted")
        sent = sent[loud[0]:loud[-1] + 1]
        seconds = len(sent) / panel.rate
        blocks = sent[:len(sent) // (panel.rate // 50) * (panel.rate // 50)].reshape(-1, panel.rate // 50)
        # (FreeDV itself leaves about 40 ms silent before the end-of-over signal,
        # into a sound card too, so the last 0.4 s isn't counted.)
        quiet = int(np.sum(np.abs(blocks[:-20]).max(axis=1) < 100))
        print("  RADE transmit: %.1f s, %d of %d 20 ms blocks silent" % (seconds, quiet, len(blocks)))
        check(seconds > 11 and quiet == 0, "The transmission has gaps")
        if k4:
            print("  ALC: starts at %d, ends at %d, at most %d" % (panel.alc_seen[0], panel.alc_seen[-1], max(panel.alc_seen)))
            check(max(panel.alc_seen) < 10, "ALC was far too high")
            time.sleep(1)
            check(not panel.keyed(), "Audio keyed the K4 again after PTT was off")
        time.sleep(2)

        panel.audio = sent
        app.wait_until(lambda: app.state()["sync"], 10, "sync on the received signal")
        time.sleep(2)
        level = record_level(SPEAKER_MONITOR, 3.0)
        print("  RADE receive: in sync, speech level %d" % level)
        check(level > 300, "No speech is heard from the received signal")
        app.wait_until(lambda: panel.audio is None or len(panel.audio) < panel.frame, 20)
        time.sleep(1)
        check_equal(app.message_boxes(), [], "Errors displayed")
        screenshot(kind + "_main")

        # Changing something about the radio while running reconnects it, audio and all.
        app.menu("Settings/Edit Settings...")
        app.wait_for_window("settings")
        app.set_value("settings.notebook", "Radio")
        app.set_value("settings.tcLinkRadioHost", "localhost")
        app.click("settings.sdbSizer5OK")
        app.wait_for_window_closed("settings")
        app.wait_until(lambda: app.get("main.btnOnOff")["enabled"], description="the settings to be applied")
        time.sleep(2)
        check(app.state()["running"], "FreeDV stopped on a settings change")
        check_equal(len(panel.tci._clients), 1, "TCI connections after a settings change")
        panel.audio = sent
        app.wait_until(lambda: app.state()["sync"], 10, "sync after a settings change")
        print("  reconnected while running")

        if k4:
            def over(seconds):
                app.click("main.btnPTT")
                wait_for_transmit(app)
                keyed = False
                until = time.time() + seconds
                while time.time() < until:
                    keyed = panel.keyed() or keyed
                    time.sleep(0.05)
                still = panel.keyed()
                app.click("main.btnPTT")
                wait_for_transmit(app, False)
                return keyed, still, " ".join(str(b) for b in app.message_boxes(clear=True))

            time.sleep(2)
            with Speech(MICROPHONE):
                panel.alc_forced = 14
                keyed, still, said = over(4)
                check(keyed and not still and "ALC" in said, "High ALC: %s %s %s" % (keyed, still, said))
                panel.alc_forced = None
                keyed, still, said = over(4)
                check(keyed and still and not said, "The over after: %s %s %s" % (keyed, still, said))
                panel.state["FT"] = "1"
                time.sleep(1.5)
                keyed, still, said = over(2)
                check(not keyed and "split" in said, "Split: %s %s" % (keyed, said))
                panel.state["FT"] = "0"
                # The readings stop for 3 s, and then until they're asked for anew.
                def pause(): panel.meters_broken = True
                def resume(): panel.meters_broken, panel.meters = False, False
                time.sleep(1.5)
                timers = [threading.Timer(2, pause), threading.Timer(5, resume)]
                for t in timers: t.start()
                keyed, still, said = over(10)
                for t in timers: t.join()
                check(keyed and still and not said, "A pause in the readings: %s %s %s" % (keyed, still, said))
                panel.meters_broken = True
                time.sleep(1.5)
                keyed, still, said = over(8)
                check(keyed and not still and "meter" in said.lower() or "ALC readings" in said, "No meter: %s %s %s" % (keyed, still, said))
                panel.meters_broken = False
            app.menu("Settings/Edit Settings...")
            app.wait_for_window("settings")
            app.set_value("settings.notebook", "Radio")
            for broken in (True, False):
                panel.meters_broken, on_air = broken, panel.on_air
                panel.alc_seen.clear()
                app.click("settings.btnLinkRadioK4Calibrate")
                app.wait_until(app.message_boxes, 40, "the calibration's result")
                said = " ".join(str(b) for b in app.message_boxes(clear=True))
                check_equal(panel.on_air, on_air, "Frames on the air while calibrating")
                check_equal((panel.state["TS"], panel.state["TQ"]), ("0", "0"), "TEST and transmit after calibrating")
                check(("couldn't be calibrated" in said) == broken, "Calibration said: " + said)
            level = int(app.get("settings.tcLinkRadioK4TxLevel")["value"])
            print("  calibrated: %d%%, ALC %d" % (level, panel.alc_seen[-1]))
            check(105 <= level <= 145 and panel.alc_seen[-1] == 5, "Calibrated level")
            screenshot(kind + "_calibrated")
            app.click("settings.sdbSizer5OK")
            app.wait_for_window_closed("settings")
            app.wait_until(lambda: app.get("main.btnOnOff")["enabled"])
            time.sleep(1)
            print("  stops for high ALC, split and a silent meter, says why, and works again after")

        if name != "k4c":
            # Whatever happened meanwhile, reconnecting included; and FreeDV leaves the operator's change be.
            app.wait_until(lambda: panel.band() == (2800, 1500), description="the bandwidth to be set again")
            panel.band(2400)
            time.sleep(4)
            check_equal(panel.band()[0], 2400, "The operator's bandwidth")
        stop_modem(app)
        if name != "k4c":
            app.wait_until(lambda: panel.band() == own, description="the radio's own bandwidth to be back")
            print("  bandwidth set, and the radio's own put back")
        app.wait_until(lambda: len(panel.tci._clients) == 0, description="the TCI connection to close")
        start_modem(app)
        app.wait_until(lambda: len(panel.tci._clients) == 1, description="the TCI connection after Stop and Start")
        stop_modem(app)

        # The panel's TCI off: FreeDV says so.
        panel.tci.stop()
        app.click("main.btnOnOff")
        app.wait_until(lambda: any("TCI server is on" in str(b) or "cannot connect" in str(b) for b in app.message_boxes()),
                       description="FreeDV to say it can't connect")
        app.wait_until(lambda: app.get("main.btnOnOff")["enabled"])
        app.message_boxes(clear=True)
        check_equal(app.quit(), 0, "FreeDV's exit code")
        errors = [line for line in app.log().splitlines() if " FATAL " in line]
        check_equal(errors, [], "Errors logged")
    panel.running = False
    if k4:
        panel.log = [x for x in panel.log if x != "wrong password"]
        check_equal(panel.log, [], "Problems at the K4")
    print("  panel log:", panel.log)


def main():
    wanted = sys.argv[1:] or ["ft991a", "k3", "k4c", "k4", "k4opus", "k4tls"]
    for name in wanted:
        variable = {"ft991a": "FT991A", "k3": "K3PANEL", "k4c": "K4COMPANION"}.get(name)
        if variable and variable not in os.environ:
            print("%s: skipped (%s isn't set)" % (name, variable))
            continue
        print(name, flush=True)
        run(name)
        print("%s: PASS" % name, flush=True)


if __name__ == "__main__":
    main()
