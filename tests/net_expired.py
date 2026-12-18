# makes expired.pem/expired.key signed by ca.pem (for the "wrong console date" test)
from cryptography import x509
from cryptography.x509.oid import NameOID
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import rsa
import datetime
ca_key = serialization.load_pem_private_key(open('ca.key','rb').read(), None)
ca = x509.load_pem_x509_certificate(open('ca.pem','rb').read())
k = rsa.generate_private_key(public_exponent=65537, key_size=2048)
now = datetime.datetime.now(datetime.timezone.utc)
c = (x509.CertificateBuilder().subject_name(x509.Name([x509.NameAttribute(NameOID.COMMON_NAME,'localhost')]))
 .issuer_name(ca.subject).public_key(k.public_key()).serial_number(x509.random_serial_number())
 .not_valid_before(now-datetime.timedelta(days=30)).not_valid_after(now-datetime.timedelta(days=1))
 .add_extension(x509.SubjectAlternativeName([x509.DNSName('localhost')]),False).sign(ca_key, hashes.SHA256()))
open('expired.pem','wb').write(c.public_bytes(serialization.Encoding.PEM))
open('expired.key','wb').write(k.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.TraditionalOpenSSL, serialization.NoEncryption()))
