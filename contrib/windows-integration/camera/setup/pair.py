"""Create or verify a private camera pairing. Outputs never contain credential values."""
import argparse
import fcntl
import hashlib
import hmac
import ipaddress
import os
from pathlib import Path
import re
import secrets
import ssl
import stat
import subprocess
import sys
import tempfile


def require(condition, message):
    if not condition:
        raise ValueError(message)


def safe_file(path):
    info = path.lstat()
    require(stat.S_ISREG(info.st_mode) and info.st_uid == os.getuid() and info.st_nlink == 1,
            "Refusing an unexpected file type or owner.")
    require((info.st_mode & 0o077) == 0, "Private pairing files must have mode 0600 or 0400.")
    require(info.st_size <= 16384, "Unexpectedly large pairing file.")


def publish(path, data):
    # Prepare and flush before publishing. link() never replaces an existing name.
    with tempfile.NamedTemporaryFile(dir=path.parent) as tmp:
        tmp.write(data)
        tmp.flush()
        os.fsync(tmp.fileno())
        os.link(tmp.name, path)


def openssl(*args):
    return subprocess.run(["openssl", *args], check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE).stdout


def validate(state, host):
    for name in ("host-ip", "token", "server.key", "server.pem"):
        safe_file(state / name)
    require((state / "host-ip").read_text("ascii").strip() == host, "Existing pairing uses a different host address.")
    token = (state / "token").read_text("ascii").strip()
    require(re.fullmatch(r"[0-9a-f]{64}", token), "Existing token has an invalid format.")
    pem = state / "server.pem"
    ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER).load_cert_chain(pem, state / "server.key")
    openssl("x509", "-in", str(pem), "-noout", "-checkend", "0")
    text = openssl("x509", "-in", str(pem), "-noout", "-text").decode("ascii", "replace")
    require(re.search(r"IP Address:" + re.escape(host) + r"(?![\d.])", text),
            "Existing certificate does not cover the bridge address.")
    der = openssl("x509", "-in", str(pem), "-outform", "DER")
    return hashlib.sha256(der).hexdigest(), token


def create(state, host, mac):
    with tempfile.TemporaryDirectory(dir=state, prefix=".creating-") as name:
        temp = Path(name)
        key = temp / "server.key"
        cert = temp / "server.pem"
        config = temp / "leaf.cnf"
        config.write_text("[req]\nprompt=no\ndistinguished_name=dn\nx509_extensions=leaf\n"
                          "[dn]\nCN=Tart Camera\n[leaf]\nbasicConstraints=critical,CA:FALSE\n"
                          "keyUsage=critical,digitalSignature,keyEncipherment\n"
                          "extendedKeyUsage=serverAuth\nsubjectAltName=IP:" + host + "\n", "ascii")
        openssl("req", "-new", "-x509", "-newkey", "rsa:2048", "-sha256", "-nodes",
                "-days", "730", "-config", str(config), "-keyout", str(key), "-out", str(cert))
        (temp / "host-ip").write_text(host + "\n", "ascii")
        (temp / "token").write_text(secrets.token_hex(32) + "\n", "ascii")
        (temp / "guest-mac").write_text(mac + "\n", "ascii")
        validate(temp, host)
        published = []
        try:
            for filename in ("host-ip", "token", "server.key", "server.pem", "guest-mac"):
                output = state / filename
                publish(output, (temp / filename).read_bytes())
                published.append(output)
        except Exception:
            for output in published:
                output.unlink()
            raise


def run(args):
    os.umask(0o077)
    host = str(ipaddress.IPv4Address(args.host))
    private_networks = ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")
    require(any(ipaddress.ip_address(host) in ipaddress.ip_network(n) for n in private_networks),
            "Use the Mac's private VM bridge IPv4 address.")
    mac = re.sub("[:-]", "", args.mac or "").upper()
    require(not mac or re.fullmatch(r"[0-9A-F]{12}", mac), "Expected six MAC address bytes.")
    state = Path(args.state).expanduser().absolute()
    config = Path(args.guest_config).expanduser().absolute()
    require(config != state and config not in [state / name for name in
            ("host-ip", "token", "server.key", "server.pem", "guest-mac")], "Choose a distinct guest config path.")
    state.mkdir(parents=True, mode=0o700, exist_ok=True)
    fd = os.open(state, os.O_DIRECTORY | os.O_RDONLY | os.O_NOFOLLOW)
    try:
        info = os.fstat(fd)
        require(info.st_uid == os.getuid() and (info.st_mode & 0o077) == 0,
                "The host state directory must be owned by the current user and have mode 0700.")
        fcntl.flock(fd, fcntl.LOCK_EX)
        if not any(state.iterdir()):
            create(state, host, mac)
        pin, token = validate(state, host)
        if os.path.lexists(state / "guest-mac"):
            safe_file(state / "guest-mac")
            require((state / "guest-mac").read_text("ascii").strip() == mac,
                    "Existing pairing belongs to a different guest MAC.")
        data = (host + "\n" + pin + "\n" + token + "\n" + mac + "\n").encode("ascii")
        if os.path.lexists(config):
            safe_file(config)
            require(hmac.compare_digest(config.read_bytes(), data), "Refusing to replace a different guest config.")
        else:
            config.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
            publish(config, data)
    finally:
        os.close(fd)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for flag in ("state", "guest-config", "host"):
        parser.add_argument("--" + flag, required=True)
    parser.add_argument("--mac")
    try:
        run(parser.parse_args())
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        sys.exit("Camera pairing failed: " + str(error))
    print("Pairing ready. Guest configuration contains a secret; transfer privately.")
