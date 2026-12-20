# -----------------------------------------------------------------------------
# TNFS client for the multiply_bridge's "!OnLine" virtual directory --
# TNFS-backed servers are declared in servers.cfg right alongside the
# ZXDS-backed ones zxds.py already handles (a "server = X" block with
# "file = tnfs://host[:port][/path]" instead of "config = <url>" --
# user's own idea, 2026-12-21: one unified list in one file, rather than
# a second "!TNFS" top-level directory fed by a live scrape of
# fujinet.online/tnfs-server-status/; see load_servers_cfg() below).
#
# The wire-protocol class below (TnfsClient) and the fujinet.online
# server-list fetcher are VENDORED, not re-derived, from the user's own
# ~/src/tnfsd_v2/tnfs_server/tnfs_browser.py (same author, GPL-3.0,
# already tested against real public TNFS servers) -- only the pieces
# with no curses/UI dependency were pulled in. This is deliberately NOT
# built on JASE's own src/Tnfs.h/.cpp: that one is a separate, unrelated
# C++ client used by OsdMenu's NETWORK > REMOTE feature (host-side,
# loads straight into the running machine); this module serves the
# Z80-side Multiply/Dandanator virtual SD card instead, the same role
# zxds.py plays for the ZXDS-backed half of "!OnLine". fetch_server_list()
# (the fujinet.online scrape) is kept only as a manual discovery helper
# (this module's own CLI, "tnfs.py servers") for finding candidate hosts
# to add to servers.cfg -- it is NOT wired into the live bridge menu.
#
# Kept self-contained (same convention as zxds.py/zxdb.py) so it stays
# independently testable via its own CLI, below.
# -----------------------------------------------------------------------------

import html.parser
import os
import re
import socket
import struct
import urllib.request
from collections import namedtuple

from protocol import FT_DIRECTORY, FT_SCR, FT_SNA_48K, FT_TAP, FT_Z80_48K

_HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_SERVERS_CFG = os.path.join(_HERE, "servers.cfg")

TNFS_PORT    = 16384
TNFS_VERSION = 0x0100
MAX_BLOCK    = 512
SOCK_TIMEOUT = 5.0
MAX_RETRIES  = 3
PIPELINE     = 16

CMD_MOUNT      = 0x00
CMD_UMOUNT     = 0x01
CMD_OPENDIR    = 0x10
CMD_READDIR    = 0x11
CMD_CLOSEDIR   = 0x12
CMD_STATFILE   = 0x24
CMD_OPENFILE   = 0x29
CMD_READBLOCK  = 0x21
CMD_CLOSEFILE  = 0x23

FLAG_RDONLY = 0x0001
STATUS_EOF  = 0x21
S_IFDIR     = 0x4000

# Same deliberately-simplified extension-only typing virtual_sdcard.py's own
# classify() and zxds.py use -- see zxds.py's own comment for why .TZX and
# anything else are left out.
_EXT_TO_FT = {
    ".TAP": FT_TAP,
    ".Z80": FT_Z80_48K,
    ".SNA": FT_SNA_48K,
    ".SCR": FT_SCR,
}


class TnfsError(Exception):
    def __init__(self, status):
        self.status = status
        super().__init__(f'TNFS 0x{status:02x}')


class TnfsClient:
    """transport='udp' (default) or 'tcp' -- identical packet format
    (SID+SeqNo+CMD[+STATUS]+payload), TCP just adds a 2-byte LE length
    header per frame. Vendored from tnfs_browser.py's own TnfsClient,
    unchanged."""

    def __init__(self, host, port=TNFS_PORT, transport='udp',
                 timeout=SOCK_TIMEOUT, retries=MAX_RETRIES):
        self.host      = host
        self.port      = port
        self.transport = transport
        self.sid       = 0
        self._seqno    = 0
        self._retries  = max(1, retries)
        self._tcp_buf  = b''

        if transport == 'tcp':
            self._sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            self._sock.settimeout(timeout)
            self._sock.connect((host, port))
        else:
            self._sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            self._sock.settimeout(timeout)

    def close(self):
        self.umount()
        self._sock.close()

    def _next_seqno(self):
        self._seqno = (self._seqno + 1) & 0xFF
        return self._seqno

    def _send_pkt(self, pkt):
        if self.transport == 'tcp':
            self._sock.sendall(struct.pack('<H', len(pkt)) + pkt)
        else:
            self._sock.sendto(pkt, (self.host, self.port))

    def _recv_pkt(self):
        if self.transport == 'tcp':
            return self._recv_tcp_frame()
        return self._sock.recv(4096)

    def _recv_tcp_frame(self):
        while len(self._tcp_buf) < 2:
            chunk = self._sock.recv(4096)
            if not chunk:
                raise OSError('TCP connection closed by server')
            self._tcp_buf += chunk
        length = struct.unpack('<H', self._tcp_buf[:2])[0]
        while len(self._tcp_buf) < 2 + length:
            chunk = self._sock.recv(4096)
            if not chunk:
                raise OSError('TCP connection closed by server')
            self._tcp_buf += chunk
        frame = self._tcp_buf[2:2 + length]
        self._tcp_buf = self._tcp_buf[2 + length:]
        return frame

    def _transact(self, cmd, payload=b'', sid=None):
        seqno = self._next_seqno()
        pkt = struct.pack('<HBB', self.sid if sid is None else sid, seqno, cmd) + payload
        for attempt in range(self._retries):
            try:
                self._send_pkt(pkt)
                while True:
                    raw = self._recv_pkt()
                    if len(raw) < 5:
                        continue
                    r_sid, r_seq, r_cmd, r_status = struct.unpack('<HBBB', raw[:5])
                    if r_cmd != cmd or r_seq != seqno:
                        continue
                    return r_sid, r_status, raw[5:]
            except socket.timeout:
                if attempt == self._retries - 1:
                    raise TnfsError(0x03)
        raise TnfsError(0x03)

    def mount(self, path='/'):
        payload = struct.pack('<HH', TNFS_VERSION, 0) + path.encode() + b'\x00\x00\x00'
        r_sid, status, _ = self._transact(CMD_MOUNT, payload, sid=0)
        if status != 0:
            raise TnfsError(status)
        self.sid = r_sid

    def umount(self):
        try:
            self._transact(CMD_UMOUNT)
        except (TnfsError, OSError):
            pass

    def listdir(self, path):
        _, status, extra = self._transact(CMD_OPENDIR, path.encode() + b'\x00')
        if status != 0:
            raise TnfsError(status)
        handle = extra[0]
        sent = []
        responses = {}
        eof_seen = False

        def _send():
            sq = self._next_seqno()
            pkt = struct.pack('<HBB', self.sid, sq, CMD_READDIR) + bytes([handle])
            self._send_pkt(pkt)
            sent.append(sq)

        for _ in range(PIPELINE):
            _send()

        sset = set(sent)
        tc = 0
        while len(responses) < len(sent):
            try:
                raw = self._recv_pkt()
                if len(raw) < 5:
                    continue
                _, rsq, rcmd, rst = struct.unpack('<HBBB', raw[:5])
                if rcmd != CMD_READDIR or rsq not in sset or rsq in responses:
                    continue
                responses[rsq] = (rst, raw[5:])
                tc = 0
                if rst == STATUS_EOF:
                    eof_seen = True
                elif rst != 0:
                    raise TnfsError(rst)
                elif not eof_seen:
                    _send()
                    sset.add(sent[-1])
            except socket.timeout:
                tc += 1
                if tc >= MAX_RETRIES:
                    break
                for sq in set(sent) - set(responses):
                    pkt = struct.pack('<HBB', self.sid, sq, CMD_READDIR) + bytes([handle])
                    self._send_pkt(pkt)

        try:
            self._transact(CMD_CLOSEDIR, bytes([handle]))
        except TnfsError:
            pass

        names = []
        for sq in sent:
            rst, data = responses.get(sq, (STATUS_EOF, b''))
            if rst == STATUS_EOF:
                break
            n = data.rstrip(b'\x00').decode('utf-8', errors='replace')
            if n not in ('.', '..'):
                names.append(n)
        return names

    def stat_many(self, paths):
        if not paths:
            return {}
        results = {}
        inflight = {}
        path_it = iter(paths)

        def _send(p):
            sq = self._next_seqno()
            pkt = struct.pack('<HBB', self.sid, sq, CMD_STATFILE) + p.encode() + b'\x00'
            self._send_pkt(pkt)
            inflight[sq] = p

        for _ in range(min(PIPELINE, len(paths))):
            try:
                _send(next(path_it))
            except StopIteration:
                break

        tc = 0
        while inflight:
            try:
                raw = self._recv_pkt()
                if len(raw) < 5:
                    continue
                _, rsq, rcmd, rst = struct.unpack('<HBBB', raw[:5])
                if rcmd != CMD_STATFILE or rsq not in inflight:
                    continue
                p = inflight.pop(rsq)
                if rst == 0 and len(raw) >= 27:
                    mode, _, _, size, atime, mtime, _ = struct.unpack('<HHHIIII', raw[5:27])
                    results[p] = {'st_mode': mode, 'st_size': size, 'st_mtime': float(mtime)}
                else:
                    results[p] = None
                tc = 0
                try:
                    _send(next(path_it))
                except StopIteration:
                    pass
            except socket.timeout:
                tc += 1
                if tc >= MAX_RETRIES:
                    for p in inflight.values():
                        results[p] = None
                    break
                for sq, p in list(inflight.items()):
                    pkt = struct.pack('<HBB', self.sid, sq, CMD_STATFILE) + p.encode() + b'\x00'
                    self._send_pkt(pkt)
        return results

    def download(self, remote, local):
        fd = self._open(remote, FLAG_RDONLY)
        try:
            total = 0
            with open(local, 'wb') as f:
                while True:
                    chunk = self._read(fd)
                    if not chunk:
                        break
                    f.write(chunk)
                    total += len(chunk)
            return total
        finally:
            self._close(fd)

    def _open(self, path, flags):
        payload = struct.pack('<HH', flags, 0o644) + path.encode() + b'\x00'
        _, status, extra = self._transact(CMD_OPENFILE, payload)
        if status != 0:
            raise TnfsError(status)
        return extra[0]

    def _read(self, fd):
        payload = bytes([fd]) + struct.pack('<H', MAX_BLOCK)
        _, status, extra = self._transact(CMD_READBLOCK, payload)
        if status == STATUS_EOF:
            return b''
        if status != 0:
            raise TnfsError(status)
        n = struct.unpack('<H', extra[:2])[0]
        return extra[2:2 + n]

    def _close(self, fd):
        try:
            self._transact(CMD_CLOSEFILE, bytes([fd]))
        except TnfsError:
            pass


ServerEntry = namedtuple('ServerEntry', ['host', 'tcp', 'udp', 'downtime'])

STATUS_URL = 'https://fujinet.online/tnfs-server-status/'


class _StatusParser(html.parser.HTMLParser):
    """Vendored unchanged from tnfs_browser.py."""

    def __init__(self):
        super().__init__()
        self.servers = []
        self._row = []
        self._cell = ''
        self._in_td = False

    def handle_starttag(self, tag, attrs):
        ad = dict(attrs)
        if tag == 'tr':
            self._row = []
        elif tag == 'td':
            self._in_td = True
            self._cell = ''
        elif tag == 'img' and self._in_td:
            src = ad.get('src', '') + ad.get('alt', '')
            if 'up' in src.lower():
                self._cell = 'up'
            elif 'down' in src.lower():
                self._cell = 'down'
            else:
                self._cell = '?'

    def handle_endtag(self, tag):
        if tag == 'td':
            self._in_td = False
            self._row.append(self._cell.strip())
        elif tag == 'tr' and len(self._row) >= 3:
            host, tcp, udp = self._row[0], self._row[1], self._row[2]
            downtime = self._row[3] if len(self._row) > 3 else ''
            if host and '.' in host:
                self.servers.append(ServerEntry(host, tcp or '?', udp or '?', downtime.strip()))

    def handle_data(self, data):
        if self._in_td:
            self._cell += data


def fetch_server_list():
    """Live server list from fujinet.online/tnfs-server-status/ -- the
    TNFS equivalent of servers.cfg, except there's nothing to bundle
    locally: this list changes as servers go up/down, so fetching it
    fresh each time the "!TNFS" root is entered is the point (same
    graceful-degradation stance as zxds.py: a failed fetch -> empty
    list, not a crash)."""
    try:
        req = urllib.request.Request(STATUS_URL, headers={'User-Agent': 'multiply_bridge/1.0'})
        with urllib.request.urlopen(req, timeout=8) as resp:
            html_bytes = resp.read()
        parser = _StatusParser()
        parser.feed(html_bytes.decode('utf-8', errors='replace'))
        return parser.servers
    except Exception:
        return []


def parse_host(hostport):
    """'fujinet.pl' -> ('fujinet.pl', 16384); '127.0.0.1:16384' ->
    ('127.0.0.1', 16384)."""
    if ':' in hostport:
        h, _, p = hostport.rpartition(':')
        try:
            return h, int(p)
        except ValueError:
            pass
    return hostport, TNFS_PORT


def _parse_kv(text):
    """Same "# comment / key = value" ORDERED-pairs parser as zxds.py's
    own _parse_kv() -- duplicated rather than imported, same rationale
    as this module's other deliberate small duplications (_EXT_TO_FT
    above): keeps tnfs.py independently testable/correct without
    depending on zxds.py's internals."""
    pairs = []
    for line in text.splitlines():
        line = line.strip()
        if not line or line.startswith('#') or '=' not in line:
            continue
        key, _, value = line.partition('=')
        pairs.append((key.strip(), value.strip()))
    return pairs


def load_servers_cfg(servers_cfg_path=DEFAULT_SERVERS_CFG):
    """[(name, host, port, path), ...] for every "file = tnfs://host[:port]
    [/path]" entry in servers.cfg, in file order. "config = <url>" entries
    (ZXDS-backed, zxds.py's own concern) are skipped -- the two backends
    share one file, one "server = X" block each, distinguished only by
    which of "config"/"file" follows it."""
    with open(servers_cfg_path, 'r', encoding='utf-8') as f:
        text = f.read()
    servers = []
    pending_name = None
    for key, value in _parse_kv(text):
        if key == 'server':
            pending_name = value
        elif key == 'file' and pending_name is not None:
            if value.startswith('tnfs://'):
                rest = value[len('tnfs://'):]
                hostport, _, path = rest.partition('/')
                host, port = parse_host(hostport)
                servers.append((pending_name, host, port, ('/' + path) if path else '/'))
            pending_name = None
        elif key == 'config':
            pending_name = None  # claimed by a ZXDS entry instead -- not ours
    return servers


def _connect(host, port):
    """'auto' transport selection, same shape as tnfs_browser.py's own
    TnfsPanel.connect(): try UDP first with a short probe timeout, fall
    back to TCP (needed for servers with UDP down/firewalled -- CLAUDE.md
    of the vendored project notes tnfs.fujinet.online as one such case)."""
    last_err = None
    for transport, timeout, retries in (('udp', 1.5, 2), ('tcp', SOCK_TIMEOUT, MAX_RETRIES)):
        try:
            c = TnfsClient(host, port, transport=transport, timeout=timeout, retries=retries)
            c.mount()
            return c
        except (TnfsError, OSError) as e:
            last_err = e
    raise last_err


def _file_type(name):
    ext = os.path.splitext(name)[1].upper()
    return _EXT_TO_FT.get(ext)


def list_dir(host, port, path):
    """[(name, is_dir, ft, full_path), ...] for one TNFS directory --
    connects fresh each call (no session reuse across browsing steps,
    same stateless-per-call shape as zxds.list_dir(); a public TNFS
    server's RTT is at most a few hundred ms, fine for the OSD-style
    one-off browsing this virtual directory is for). Files with an
    extension classify() doesn't recognize are silently dropped, same
    policy as zxds.py/virtual_sdcard.py's own classify()."""
    client = _connect(host, port)
    try:
        names = client.listdir(path)
        full_paths = [(path.rstrip('/') + '/' + n) if path != '/' else '/' + n for n in names]
        stats = client.stat_many(full_paths)
        out = []
        for name, full in zip(names, full_paths):
            st = stats.get(full)
            is_dir = bool(st and (st['st_mode'] & S_IFDIR))
            if is_dir:
                out.append((name, True, FT_DIRECTORY, full))
                continue
            ft = _file_type(name)
            if ft is not None:
                out.append((name, False, ft, full))
        return out
    finally:
        client.close()


def fetch_file(host, port, tnfs_path, cache_dir):
    """Downloads (if not already cached) tnfs_path from host, returns the
    local filesystem path. Cache key includes the host since two
    different TNFS servers can share a filename."""
    os.makedirs(cache_dir, exist_ok=True)
    safe_host = re.sub(r'[^A-Za-z0-9._-]', '_', host)
    safe_name = re.sub(r'[^A-Za-z0-9._-]', '_', os.path.basename(tnfs_path))
    final_path = os.path.join(cache_dir, f"{safe_host}_{safe_name}")
    if os.path.isfile(final_path):
        return final_path

    client = _connect(host, port)
    try:
        tmp_path = final_path + '.tmp'
        client.download(tnfs_path, tmp_path)
        os.replace(tmp_path, final_path)
        return final_path
    finally:
        client.close()


def fetch_header(host, port, tnfs_path, nbytes=38):
    """First `nbytes` of tnfs_path, read directly off the wire -- NOT
    cached, NOT a full download. GETINFO (see session.py) only ever
    needs a handful of header bytes to classify/preview a file, but
    fires on every cursor movement over a file entry during casual
    browsing (confirmed live against the real Multiply ROM) -- routing
    that through fetch_file()'s full download would freeze the real
    hardware (which busy-polls for GETINFO's reply) for the whole
    transfer on every entry the cursor merely passes over, not just the
    one actually loaded. `nbytes` fits in one TnfsClient._read() call
    (MAX_BLOCK=512), so this is one OPEN+READBLOCK+CLOSE round trip,
    not the open-read-loop-close of a full download. Returns b'' on any
    failure (short file, network error, ...) -- same degrade-quietly
    stance as list_dir()/fetch_file()."""
    try:
        client = _connect(host, port)
    except (TnfsError, OSError):
        return b''
    try:
        fd = client._open(tnfs_path, FLAG_RDONLY)
        try:
            data = b''
            while len(data) < nbytes:
                chunk = client._read(fd)
                if not chunk:
                    break
                data += chunk
            return data[:nbytes]
        finally:
            client._close(fd)
    except (TnfsError, OSError):
        return b''
    finally:
        client.close()


# -----------------------------------------------------------------------------
# CLI -- manual browsing/download against any TNFS server, for testing this
# module without a running bridge. Same shape as zxds.py's own CLI.
# -----------------------------------------------------------------------------

def _cli_servers(args):
    for s in fetch_server_list():
        print(f"{s.host}\ttcp={s.tcp}\tudp={s.udp}\tdowntime={s.downtime}")


def _cli_servers_cfg(args):
    for name, host, port, path in load_servers_cfg(args.servers_cfg):
        print(f"{name}\thost={host}\tport={port}\tpath={path}")


def _cli_ls(args):
    host, port = parse_host(args.host)
    for name, is_dir, ft, full in list_dir(host, port, args.path):
        print(f"{'DIR ' if is_dir else 'FILE'}  {name}\t{full}")


def _cli_get(args):
    host, port = parse_host(args.host)
    path = fetch_file(host, port, args.tnfs_path, args.outdir or os.getcwd())
    print(path)


def _cli_header(args):
    host, port = parse_host(args.host)
    data = fetch_header(host, port, args.tnfs_path, args.nbytes)
    print(data.hex())


def _main():
    import argparse
    parser = argparse.ArgumentParser(description="Manual TNFS client (see tnfs_browser.py for the full TUI).")
    parser.add_argument('--servers-cfg', default=DEFAULT_SERVERS_CFG)
    sub = parser.add_subparsers(dest='cmd', required=True)

    sub.add_parser('servers', help="live server list from fujinet.online "
                                    "(discovery only -- not used by the bridge itself, "
                                    "see 'servers-cfg')").set_defaults(func=_cli_servers)

    sub.add_parser('servers-cfg', help="TNFS-backed servers declared in servers.cfg "
                                        "(what '!OnLine' actually browses)").set_defaults(func=_cli_servers_cfg)

    p_ls = sub.add_parser('ls', help="list a directory on a TNFS server")
    p_ls.add_argument('host', help="hostname or host:port")
    p_ls.add_argument('path', nargs='?', default='/')
    p_ls.set_defaults(func=_cli_ls)

    p_get = sub.add_parser('get', help="download a file by its TNFS path")
    p_get.add_argument('host', help="hostname or host:port")
    p_get.add_argument('tnfs_path')
    p_get.add_argument('outdir', nargs='?', default=None)
    p_get.set_defaults(func=_cli_get)

    p_header = sub.add_parser('header', help="peek the first N bytes of a file (GETINFO's own fast path)")
    p_header.add_argument('host', help="hostname or host:port")
    p_header.add_argument('tnfs_path')
    p_header.add_argument('nbytes', nargs='?', type=int, default=38)
    p_header.set_defaults(func=_cli_header)

    args = parser.parse_args()
    args.func(args)


if __name__ == '__main__':
    _main()
