#!/usr/bin/env python3
"""Benchmark curto: warmup, contagem, validação e erro explícito."""

import socket
import subprocess
import sys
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
        if header[:1] != b"$":
            msg = self.buf[: crlf + 2]
            self.buf = self.buf[crlf + 2 :]
            return msg
        bulk_len = int(header[1:].decode("ascii"))
        total = crlf + 2 + bulk_len + 2
        if len(self.buf) < total:
            return None
        msg = self.buf[:total]
        self.buf = self.buf[total:]
        return msg


def start_server(binary, port):
    return subprocess.Popen(
        [binary, "--bind", "127.0.0.1", "--port", str(port), "--workers", "4"],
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


def main():
    if len(sys.argv) != 3:
        fail("uso: integration_benchmark.py SERVIDOR BENCHMARK")
    server_bin, bench_bin = sys.argv[1], sys.argv[2]
    proc = None
    try:
        bad = subprocess.run(
            [bench_bin, "--command", "NOPE", "--requests", "1"],
            check=False,
            capture_output=True,
            text=True,
            timeout=5,
        )
        if bad.returncode == 0 or "command invalido" not in bad.stderr:
            fail("comando invalido nao foi recusado: %r" % bad.stderr)

        port = None
        last_error = "nenhuma porta livre"
        for candidate in range(19100, 19140):
            proc = start_server(server_bin, candidate)
            ok, err = wait_until_listening(proc, candidate)
            if ok:
                port = candidate
                break
            proc.kill()
            proc.wait(timeout=3)
            proc = None
            last_error = err.strip() or last_error
        if port is None:
            fail("servidor nao escutou: %s" % last_error)

        measured = subprocess.run(
            [
                bench_bin,
                "--host",
                "127.0.0.1",
                "--port",
                str(port),
                "--requests",
                "30",
                "--clients",
                "2",
                "--warmup",
                "4",
                "--command",
                "MIX",
                "--get-percent",
                "50",
                "--keyspace",
                "5",
                "--value-size",
                "4",
            ],
            check=False,
            capture_output=True,
            text=True,
            timeout=15,
        )
        if measured.returncode != 0:
            fail("benchmark falhou (%s): %s" % (measured.returncode, measured.stderr))
        for needle in (
            "requests=30\n",
            "clients=2\n",
            "command=MIX\n",
            "warmup=4\n",
            "errors=0\n",
            "ops_per_sec=",
            "p50_us=",
            "p95_us=",
            "p99_us=",
        ):
            if needle not in measured.stdout:
                fail("relatorio sem %r: %s" % (needle, measured.stdout))

        client = Client(port)
        info = client.request("INFO")
        client.close()
        if b"keys=5\n" not in info or b"hits=" not in info:
            fail("INFO nao reflete o keyspace: %r" % info)

        closed = subprocess.run(
            [bench_bin, "--port", "1", "--requests", "2", "--clients", "1", "--keyspace", "1"],
            check=False,
            capture_output=True,
            text=True,
            timeout=8,
        )
        if closed.returncode == 0 or not closed.stderr.strip():
            fail("porta fechada nao gerou erro explicito: %r" % closed.stderr)
    finally:
        if proc is not None and proc.poll() is None:
            proc.kill()
            proc.wait(timeout=3)


if __name__ == "__main__":
    main()
