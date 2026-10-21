#!/usr/bin/env python3
"""SAVE, reinício e recusa de arquivo inválido."""

import os
import socket
import subprocess
import sys
import tempfile
import time


def fail(message):
    raise SystemExit(message)


class Client:
    def __init__(self, port):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=2)
        self.buf = b""

    def close(self):
        self.sock.close()

    def request(self, line):
        self.sock.sendall(line.encode("utf-8") + b"\n")
        return self.read_response()

    def read_response(self):
        while True:
            parsed = self._try_parse()
            if parsed is not None:
                return parsed
            chunk = self.sock.recv(4096)
            if not chunk:
                fail("conexao fechada no meio da resposta")
            self.buf += chunk

    def _try_parse(self):
        crlf = self.buf.find(b"\r\n")
        if crlf < 0:
            return None
        header = self.buf[:crlf]
        kind = header[:1]
        rest = header[1:]
        if kind in (b"+", b"-", b":"):
            msg = self.buf[: crlf + 2]
            self.buf = self.buf[crlf + 2 :]
            return msg
        if kind == b"*":
            count = int(rest.decode("ascii"))
            end = crlf + 2
            for _ in range(count):
                nxt = self._bulk_end(end)
                if nxt is None:
                    return None
                end = nxt
            msg = self.buf[:end]
            self.buf = self.buf[end:]
            return msg
        if kind != b"$":
            fail("tipo de resposta inesperado: %r" % header)
        bulk_len = int(rest.decode("ascii"))
        if bulk_len < 0:
            msg = self.buf[: crlf + 2]
            self.buf = self.buf[crlf + 2 :]
            return msg
        total = crlf + 2 + bulk_len + 2
        if len(self.buf) < total:
            return None
        msg = self.buf[:total]
        self.buf = self.buf[total:]
        return msg

    def _bulk_end(self, start):
        crlf = self.buf.find(b"\r\n", start)
        if crlf < 0:
            return None
        header = self.buf[start:crlf]
        bulk_len = int(header[1:].decode("ascii"))
        if bulk_len < 0:
            return crlf + 2
        total = crlf + 2 + bulk_len + 2
        if len(self.buf) < total:
            return None
        return total


def expect(actual, expected, label):
    if actual != expected:
        fail("%s: recebido %r, esperado %r" % (label, actual, expected))


def start_server(binary, path, port):
    return subprocess.Popen(
        [
            binary,
            "--bind",
            "127.0.0.1",
            "--port",
            str(port),
            "--snapshot",
            path,
            "--workers",
            "2",
        ],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.PIPE,
    )


def wait_until_listening(proc, port):
    deadline = time.time() + 3
    while time.time() < deadline:
        if proc.poll() is not None:
            err = proc.stderr.read().decode("utf-8", "replace")
            return False, err
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                return True, ""
        except OSError:
            time.sleep(0.05)
    return False, "tempo esgotado esperando a porta"


def stop_server(proc):
    if proc.poll() is None:
        proc.send_signal(15)
        try:
            code = proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=3)
            fail("servidor nao encerrou com SIGTERM")
        if code != 0:
            fail("servidor saiu com codigo %s" % code)


def pick_port(binary, path):
    last_error = "nenhuma porta livre"
    for port in range(18100, 18140):
        proc = start_server(binary, path, port)
        ok, err = wait_until_listening(proc, port)
        if ok:
            return proc, port
        proc.kill()
        proc.wait(timeout=3)
        last_error = err.strip() or last_error
    fail("servidor nao escutou: %s" % last_error)


def main():
    if len(sys.argv) != 2:
        fail("uso: integration_snapshot.py SERVIDOR")
    binary = sys.argv[1]
    fd, path = tempfile.mkstemp(prefix="mrdb-", suffix=".mrdb")
    os.close(fd)
    os.unlink(path)
    proc = None
    try:
        proc, port = pick_port(binary, path)
        client = Client(port)
        expect(client.request("SET nome Pedro"), b"+OK\r\n", "set")
        expect(client.request("INCR contador"), b":1\r\n", "incr")
        expect(client.request("LPUSH fila a"), b":1\r\n", "lpush a")
        expect(client.request("LPUSH fila b"), b":2\r\n", "lpush b")
        expect(client.request("SAVE"), b"+OK\r\n", "save")
        client.close()
        stop_server(proc)
        proc = None

        proc = start_server(binary, path, port)
        ok, err = wait_until_listening(proc, port)
        if not ok:
            fail("reinicio nao escutou: %s" % err.strip())
        client = Client(port)
        expect(client.request("GET nome"), b"$5\r\nPedro\r\n", "get apos reinicio")
        expect(client.request("DECR contador"), b":0\r\n", "inteiro restaurado")
        expect(
            client.request("LRANGE fila 0 -1"),
            b"*2\r\n$1\r\nb\r\n$1\r\na\r\n",
            "lista restaurada",
        )
        client.close()
        stop_server(proc)
        proc = None

        with open(path, "wb") as handle:
            handle.write(b"lixo")
        proc = start_server(binary, path, port)
        deadline = time.time() + 3
        while time.time() < deadline and proc.poll() is None:
            time.sleep(0.05)
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=3)
            fail("arquivo invalido nao fez o servidor sair")
        if proc.returncode == 0:
            fail("arquivo invalido saiu com codigo 0")
        proc = None
    finally:
        if proc is not None and proc.poll() is None:
            proc.kill()
            proc.wait(timeout=3)
        if os.path.exists(path):
            os.unlink(path)


if __name__ == "__main__":
    main()
