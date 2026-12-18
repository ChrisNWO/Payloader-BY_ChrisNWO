set -e
openssl req -x509 -newkey rsa:2048 -nodes -keyout ca.key -out ca.pem -days 30 -subj "/CN=Test CA" 2>/dev/null
openssl req -x509 -newkey rsa:2048 -nodes -keyout bad_ca.key -out bad_ca.pem -days 30 -subj "/CN=Evil CA" 2>/dev/null
mk() { # name cn ca days
  printf "subjectAltName=DNS:$2\nbasicConstraints=CA:FALSE\n" > $1.ext
  openssl req -newkey rsa:2048 -nodes -keyout $1.key -out $1.csr -subj "/CN=$2" 2>/dev/null
  openssl x509 -req -in $1.csr -CA $3.pem -CAkey $3.key -CAcreateserial -out $1.pem -days $4 -extfile $1.ext 2>/dev/null
}
mk good localhost ca 10
mk evil localhost bad_ca 10
mk other example.org ca 10
