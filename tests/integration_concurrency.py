#!/usr/bin/env python3
"""Dezenas de clientes TCP ao mesmo tempo. O produto continua em C."""

import socket
import subprocess
import sys
import threading
import time


def fail(message):
    raise SystemExit(message)


class Client:
    def __init__(self, port):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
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


def start_server(binary):
    last_error = "nenhuma porta livre"
    for port in range(17100, 17140):
        proc = subprocess.Popen(
            [
                binary,
                "--bind",
                "127.0.0.1",
                "--port",
                str(port),
                "--workers",
                "4",
                "--max-clients",
                "64",
            ],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
        )
        ok, err = wait_until_listening(proc, port)
        if ok:
            return proc, port
        proc.kill()
        proc.wait(timeout=3)
        last_error = err.strip() or last_error
    fail("servidor nao escutou: %s" % last_error)


def stop_server(proc):
    if proc.poll() is not None:
        if proc.returncode != 0:
            fail("servidor saiu com codigo %s" % proc.returncode)
        return
    proc.send_signal(15)
    try:
        code = proc.wait(timeout=3)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=3)
        fail("servidor nao encerrou com SIGTERM")
    if code != 0:
        fail("servidor saiu com codigo %s" % code)


def client_work(port, index, errors):
    try:
        client = Client(port)
        key = "k%d" % index
        value = "v%d" % index
        ok = client.request("SET %s %s" % (key, value))
        got = client.request("GET %s" % key)
        shared = client.request("SET shared t%d" % index)
        client.close()
        if ok != b"+OK\r\n":
            errors.append("SET unico %d: %r" % (index, ok))
        body = value.encode("ascii")
        if got != b"$%d\r\n%s\r\n" % (len(body), body):
            errors.append("GET unico %d: %r" % (index, got))
        if shared != b"+OK\r\n":
            errors.append("SET shared %d: %r" % (index, shared))
    except BaseException as exc:
        errors.append("cliente %d: %s" % (index, exc))


def main():
    if len(sys.argv) != 2:
        fail("uso: integration_concurrency.py <mini-redis-server>")
    proc, port = start_server(sys.argv[1])
    try:
        errors = []
        threads = []
        for index in range(40):
            thread = threading.Thread(target=client_work, args=(port, index, errors))
            threads.append(thread)
            thread.start()
        for thread in threads:
            thread.join()
        if errors:
            fail("clientes concorrentes: %s" % "; ".join(errors[:5]))

        client = Client(port)
        got = client.request("GET shared")
        client.close()
        allowed = set()
        for i in range(40):
            body = ("t%d" % i).encode("ascii")
            allowed.add(b"$%d\r\n%s\r\n" % (len(body), body))
        if got not in allowed:
            fail("GET shared inesperado: %r" % got)

        idle = [socket.create_connection(("127.0.0.1", port), timeout=2) for _ in range(8)]
        stop_server(proc)
        for sock in idle:
            sock.close()
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=3)


if __name__ == "__main__":
    main()
