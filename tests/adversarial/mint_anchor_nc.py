#!/usr/bin/env python3
# Mint the mock ROOT used by the anchor-name-constraints test.
# Same key and subject as at_root (the host-test trust slot is keyed by
# SPKI, so a chain that anchors in-flight at at_root.der is then judged by
# THIS certificate's own permitted subtree - RFC 5280 6.1.1).
import datetime
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization

D = 'tests/adversarial'
key = serialization.load_pem_private_key(open(f'{D}/at_root.key','rb').read(), password=None)
root = x509.load_pem_x509_certificate(open(f'{D}/at_root.pem','rb').read())
base = root.not_valid_before
cert = (x509.CertificateBuilder()
        .subject_name(root.subject)
        .issuer_name(root.subject)
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(base)
        .not_valid_after(base + datetime.timedelta(days=3000))
        .add_extension(x509.BasicConstraints(ca=True, path_length=None), True)
        .add_extension(x509.KeyUsage(digital_signature=False,
                                     content_commitment=False,
                                     key_encipherment=False,
                                     data_encipherment=False,
                                     key_agreement=False, key_cert_sign=True,
                                     crl_sign=False, encipher_only=False,
                                     decipher_only=False), True)
        # Deliberately does NOT cover example.com (the NC fixtures' names),
        # so a chain that is otherwise valid must be refused once the
        # ANCHOR's constraints are enforced.
        .add_extension(x509.NameConstraints(
            permitted_subtrees=[x509.DNSName('other.example')],
            excluded_subtrees=None), True)
        .add_extension(x509.SubjectKeyIdentifier.from_public_key(
            key.public_key()), False)
        .sign(key, hashes.SHA256()))
open(f'{D}/at_anchor_nc.der','wb').write(
    cert.public_bytes(serialization.Encoding.DER))
print('wrote at_anchor_nc.der')
