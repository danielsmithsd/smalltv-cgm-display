// Public half of the release signing key. Official builds only install firmware
// signed with the matching private key (kept off GitHub). Recovery mode accepts any.
#pragma once
const char SIGNING_PUBKEY[] PROGMEM = R"KEY(
-----BEGIN PUBLIC KEY-----
MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEAjJomAGI77nvFagKv5xFW
byt8FD3JpfMydURoIkJjg+AwXByKmpJhnrghaP1CsWbx9Pm6FN56DmqzM9JcFLq3
w2oLEWv0hWOoRq4HVrY3EuUp9IlgEBxLMBRGkly6Xcd9QirERKRTVvFvtBsdOkfo
tZJDYOl00Dv3esCia9RijQg6lFEaQp96cg8TQ2xpazUdwty8k0b7Tr1XYEHTUbJ/
CJcjTFfbpK1hH+XeBMOW0+UDHhKkR5NW0WzTuxyVkHeQrrrtlGUEQ7eO5qYsAXnf
05un8qRoqO+bHxrU0XWi5/bt20b4sEnkG0Eb2YnnHQoW2ey9pdOgRsZ80WkFtKyF
BwIDAQAB
-----END PUBLIC KEY-----
)KEY";
