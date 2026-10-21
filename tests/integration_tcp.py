#!/usr/bin/env python3
"""Cliente TCP de teste. O produto continua em C; Python só exercita o soquete."""

import socket
import subprocess
import sys
import time


def fail(message):
    raise SystemExit(message)


class Client:
    def __init__(self, port):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=2)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.buf = b""

    def close(self):
        self.sock.close()

    def send_raw(self, data):
        self.sock.sendall(data)

    def request(self, line):
        self.send_raw(line.encode("utf-8") + b"\n")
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
        if not header:
            fail("cabecalho vazio")
        kind = header[:1]
        rest = header[1:]
        if kind in (b"+", b"-", b":"):
            msg = self.buf[: crlf + 2]
            self.buf = self.buf[crlf + 2 :]
            return msg
        if kind == b"*":
            try:
                count = int(rest.decode("ascii"))
            except ValueError:
                fail("tamanho de array invalido: %r" % rest)
            if count < 0:
                fail("array negativo")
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
        try:
            bulk_len = int(rest.decode("ascii"))
        except ValueError:
            fail("tamanho bulk invalido: %r" % rest)
        if bulk_len == -1:
            msg = self.buf[: crlf + 2]
            self.buf = self.buf[crlf + 2 :]
            return msg
        if bulk_len < 0:
            fail("tamanho bulk negativo")
        total = crlf + 2 + bulk_len + 2
        if len(self.buf) < total:
            return None
        if self.buf[total - 2 : total] != b"\r\n":
            fail("bulk sem CRLF final")
        msg = self.buf[:total]
        self.buf = self.buf[total:]
        return msg

    def _bulk_end(self, start):
        crlf = self.buf.find(b"\r\n", start)
        if crlf < 0:
            return None
        header = self.buf[start:crlf]
        if not header.startswith(b"$"):
            fail("array sem bulk: %r" % header)
        bulk_len = int(header[1:].decode("ascii"))
        if bulk_len < 0:
            return crlf + 2
        total = crlf + 2 + bulk_len + 2
        if len(self.buf) < total:
            return None
        return total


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
    for port in range(16379, 16420):
        proc = subprocess.Popen(
            [binary, "--bind", "127.0.0.1", "--port", str(port), "--max-line", "128"],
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
    if proc.poll() is None:
        proc.send_signal(15)  # SIGTERM
        try:
            code = proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=3)
            fail("servidor nao encerrou com SIGTERM")
        if code != 0:
            fail("servidor saiu com codigo %s" % code)


def cli(binary, port, *args):
    proc = subprocess.run(
        [binary, "--host", "127.0.0.1", "--port", str(port), *args],
        check=False,
        capture_output=True,
        text=True,
        timeout=5,
    )
    if proc.returncode != 0:
        fail("cli %s falhou (%s): %s" % (args, proc.returncode, proc.stderr))
    return proc.stdout


def expect(actual, expected, label):
    if actual != expected:
        fail("%s: recebido %r, esperado %r" % (label, actual, expected))


def main():
    if len(sys.argv) != 3:
        fail("uso: integration_tcp.py SERVIDOR CLI")
    server_bin, cli_bin = sys.argv[1], sys.argv[2]
    proc, port = start_server(server_bin)
    try:
        first = Client(port)
        expect(first.request("SET nome Pedro"), b"+OK\r\n", "set do cliente A")
        first.close()

        second = Client(port)
        expect(second.request("GET nome"), b"$5\r\nPedro\r\n", "get do cliente B")
        expect(second.request("EXISTS nome"), b":1\r\n", "exists")
        expect(second.request("TTL nome"), b":-1\r\n", "ttl sem prazo")
        expect(second.request("EXPIRE nome 60"), b":1\r\n", "expire")
        ttl = second.request("TTL nome")
        if ttl not in (b":60\r\n", b":59\r\n"):
            fail("ttl apos expire: %r" % ttl)
        expect(second.request("PERSIST nome"), b":1\r\n", "persist")
        expect(second.request("TTL nome"), b":-1\r\n", "ttl depois do persist")
        expect(second.request("EXPIRE nome 0"), b":1\r\n", "expire zero")
        expect(second.request("GET nome"), b"$-1\r\n", "get apos expire zero")
        second.close()

        fragmented = Client(port)
        for part in (b"SET ", b"cidade ", b'"Sao Paulo"\n'):
            fragmented.send_raw(part)
            time.sleep(0.05)
        expect(fragmented.read_response(), b"+OK\r\n", "set fragmentado")
        expect(fragmented.request("GET cidade"), b"$9\r\nSao Paulo\r\n", "get apos fragmentar")
        fragmented.close()

        pipeline = Client(port)
        pipeline.send_raw(b"PING\nSET a 1\nGET a\n")
        expect(pipeline.read_response(), b"+PONG\r\n", "pipeline ping")
        expect(pipeline.read_response(), b"+OK\r\n", "pipeline set")
        expect(pipeline.read_response(), b"$1\r\n1\r\n", "pipeline get")
        pipeline.close()

        dropped = Client(port)
        dropped.close()
        again = Client(port)
        expect(again.request("PING"), b"+PONG\r\n", "ping depois de desconectar")
        expect(again.request("INCR visitas"), b":1\r\n", "incr")
        expect(again.request("INCR visitas"), b":2\r\n", "incr de novo")
        expect(again.request("DECR visitas"), b":1\r\n", "decr")
        expect(again.request("LPUSH fila a"), b":1\r\n", "lpush")
        expect(again.request("RPUSH fila b"), b":2\r\n", "rpush")
        expect(again.request("LRANGE fila 0 -1"), b"*2\r\n$1\r\na\r\n$1\r\nb\r\n", "lrange")
        expect(again.request("LPOP fila"), b"$1\r\na\r\n", "lpop")
        again.close()

        huge = Client(port)
        try:
            huge.send_raw(b"X" * 200)
        except OSError:
            pass
        huge.sock.settimeout(2)
        data = b""
        while b"\r\n" not in data:
            try:
                chunk = huge.sock.recv(256)
            except OSError:
                break
            if not chunk:
                break
            data += chunk
        if b"-ERR line too long" not in data:
            fail("linha longa: recebido %r" % data)
        huge.close()

        if "OK" not in cli(cli_bin, port, "SET", "via", "cli"):
            fail("cli set nao confirmou OK")
        if cli(cli_bin, port, "GET", "via") != "cli\n":
            fail("cli get inesperado: %r" % cli(cli_bin, port, "GET", "via"))
        if cli(cli_bin, port, "DEL", "via") != "1\n":
            fail("cli del inesperado")
        if cli(cli_bin, port, "EXISTS", "via") != "0\n":
            fail("cli exists inesperado")
        if proc.poll() is not None:
            fail("servidor morreu durante os clientes")
    finally:
        stop_server(proc)


if __name__ == "__main__":
    main()
