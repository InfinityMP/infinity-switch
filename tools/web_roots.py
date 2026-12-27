#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Whom the app trusts to vouch for Infinity's web servers, beside the console's own list: root certificates, as PEM.
They are enough for the files of releases on GitHub too (tried on 2026-12-27), where patches come from.

    web_roots.py --refresh     take the ones in WANTED anew from the `certifi` package (Mozilla's list) into app/roots.pem
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization

ROOTS = Path(__file__).resolve().parent.parent / "app" / "roots.pem"
# Infinity's web server gets its certificates from Let's Encrypt (ISRG), and from ZeroSSL (the others) when that one fails.
WANTED = {"ISRG Root X1": "96bcec06264976f37460779acf28c5a7cfe8a3c0aae11a8ffcee05c0bddf08c6",
          "ISRG Root X2": "69729b8e15a86efc177a57afb7171dfc64add28c2fca8cf1507e34453ccb1470",
          "USERTrust RSA Certification Authority": "e793c9b02fd8aa13e21c31228accb08119643b749c898964b1746d46c3d4cbd2",
          "USERTrust ECC Certification Authority": "4ff460d54b9c86dabfbcfc5712e0400d2bed3fbc4d4fbdaa86e06adcd2a9ad7a",
          "Sectigo Public Server Authentication Root E46": "c90f26f0fb1b4018b22227519b5ca2b53e2ca5b3be5cf18efe1bef47380c5383",
          "Sectigo Public Server Authentication Root R46": "7bb647a62aeeac88bf257aa522d01ffea395e0ab45c73f93f65654ec38f25a06"}


def certificates(pem: bytes) -> list[x509.Certificate]:
    return [x509.load_pem_x509_certificate(p) for p in re.findall(rb"-----BEGIN CERTIFICATE-----.*?-----END CERTIFICATE-----", pem, re.S)]


def name_of(c: x509.Certificate) -> str:
    return c.subject.get_attributes_for_oid(x509.NameOID.COMMON_NAME)[0].value


def refresh() -> int:
    import certifi
    found = {c.fingerprint(hashes.SHA256()).hex(): c for c in certificates(Path(certifi.where()).read_bytes())}
    text = "Whom the app trusts to vouch for Infinity's web servers (tools/web_roots.py).\n\n"
    for name, print_ in WANTED.items():
        if print_ not in found or name_of(found[print_]) != name:
            sys.exit(f"web roots: {name} isn't in certifi with the expected fingerprint")
        text += f"{name}\nSHA-256 {print_}\n" + found[print_].public_bytes(serialization.Encoding.PEM).decode() + "\n"
    ROOTS.write_text(text, encoding="ascii", newline="\n")
    print(f"{ROOTS}: {len(WANTED)} roots")
    return 0


if __name__ == "__main__":
    sys.exit(refresh() if sys.argv[1:] == ["--refresh"] else __doc__)
