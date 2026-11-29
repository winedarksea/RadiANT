# SPDX-License-Identifier: Apache-2.0
"""Published vectors and refusals for tools/radiant_p256.py.

    python -m unittest tools.test_radiant_p256          (from the repo root)
    python -m unittest discover -s tools -p "test_*.py"

Sources, each embedded below with only the cases used:

  * RFC 6979 appendix A.2.5          P-256 key pair; SHA-256 "sample" and
                                     "test": k, r, s (deterministic nonce)
  * RFC 5869 appendix A.1 to A.3     HKDF-SHA256 PRK and OKM
  * NIST CAVP, KAS ECC CDH primitive (ecccdhtestvectors.zip,
    KAS_ECC_CDH_PrimitiveTest.txt, CAVS 14.1, [P-256] COUNT 0 to 4)
  * NIST CAVP, FIPS 186-4 ECDSA (186-4ecdsatestvectors.zip):
    SigVer.rsp [P-256,SHA-256], all 15 cases (CAVS 11.0), and
    PKV.rsp [P-256], all 12 public-key validation cases
  * cross-checks (not published vectors): RFC 6979 with an all-0xFF digest,
    which exercises the bits2octets reduction (bits2int(h1) >= n),
    reproduced against OpenSSL by the package security reviewer; and the
    step h.3 retry candidates 2 and 3 for the A.2.5 key and "sample",
    matched by the package security reviewer against python-ecdsa's
    generate_k retry generator
  * Project Wycheproof (C2SP/wycheproof, Apache-2.0), testvectors_v1:
    ecdsa_secp256r1_sha256_p1363_test.json and
    ecdh_secp256r1_ecpoint_test.json, a subset chosen for malleability,
    range, infinity and invalid-curve cases (tcId kept for lookup). The
    full files were run against this module once while writing it (262 and
    355 cases, no mismatch); they are not vendored.

The design's host-side test "a verifier key that is off the curve or the
identity point: refused" is `TestVerifierKeyRefused`. "A signature with s
flipped to n - s" is covered on the arithmetic side by
`TestEcdsaRfc6979.test_s_flipped_to_n_minus_s_still_verifies` (the session-key
half belongs to the device model).
"""

from __future__ import annotations

import hashlib
import os
import sys
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import radiant_p256 as p256  # noqa: E402
from radiant_p256 import (
    G,
    N,
    P,
    CoordinateRangeError,
    IdentityPointError,
    InvalidPointError,
    NotOnCurveError,
    P256Error,
    PointEncodingError,
    ScalarRangeError,
)

# ── RFC 6979 A.2.5 ──────────────────────────────────────────────────────────

RFC6979_X = 0xC9AFA9D845BA75166B5C215767B1D6934E50C3DB36E89B127B8A622B120F6721
RFC6979_UX = 0x60FED4BA255A9D31C961EB74C6356D68C049B8923B61FA6CE669622E60F29FB6
RFC6979_UY = 0x7903FE1008B8BC99A41AE9E95628BC64F2F1B20C2D7E9F5177A3C294D4462299
RFC6979_SHA256 = (
    (b"sample",
     0xA6E3C57DD01ABE90086538398355DD4C3B17AA873382B0F24D6129493D8AAD60,
     0xEFD48B2AACB6A8FD1140DD9CD45E81D69D2C877B56AAF991C34D0EA84EAF3716,
     0xF7CB1C942D657C41D436C7A1B6E29F65F3E900DBB9AFF4064DC4AB2F843ACDA8),
    (b"test",
     0xD16B6AE827F17175E040871A1C7EC3500192C4C92677336EC2537ACAEE0008E0,
     0xF1ABB023518351CD71D881567B1EA663ED3EFCF6C5132B354F28D3B0B7D38367,
     0x019F4113742A2B14BD25926B49C649155F267E60D3814B4C0CC84250E46F0083),
)

# ── RFC 5869 A.1 to A.3: (IKM, salt, info, L, PRK, OKM) ─────────────────────

RFC5869_SHA256 = (
    ("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b",
     "000102030405060708090a0b0c",
     "f0f1f2f3f4f5f6f7f8f9",
     42,
     "077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5",
     "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf"
     "34007208d5b887185865"),
    ("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
     "202122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f"
     "404142434445464748494a4b4c4d4e4f",
     "606162636465666768696a6b6c6d6e6f707172737475767778797a7b7c7d7e7f"
     "808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f"
     "a0a1a2a3a4a5a6a7a8a9aaabacadaeaf",
     "b0b1b2b3b4b5b6b7b8b9babbbcbdbebfc0c1c2c3c4c5c6c7c8c9cacbcccdcecf"
     "d0d1d2d3d4d5d6d7d8d9dadbdcdddedfe0e1e2e3e4e5e6e7e8e9eaebecedeeef"
     "f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff",
     82,
     "06a6b88c5853361a06104c9ceb35b45cef760014904671014a193f40c15fc244",
     "b11e398dc80327a1c8e7f78c596a49344f012eda2d4efad8a050cc4c19afa97c"
     "59045a99cac7827271cb41c65e590e09da3275600c2f09b8367793a9aca3db71"
     "cc30c58179ec3e87c14c01d5c1f3434f1d87"),
    ("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b",
     "",
     "",
     42,
     "19ef24a32c717b167f33a91d6f648bdf96596776afdb6377ac434c1c293ccb04",
     "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d"
     "9d201395faa4b61a96c8"),
)

# ── NIST CAVP ───────────────────────────────────────────────────────────────
# CDH rows: (COUNT, QCAVSx, QCAVSy, dIUT, QIUTx, QIUTy, ZIUT).
# SigVer rows: (Msg, Qx, Qy, R, S, expected pass); the Result comment is the
# CAVS reason. PKV rows: (Qx, Qy, Result); the out-of-range cases carry a
# 65th hex digit, i.e. a coordinate >= 2^256 > p.

CAVP_CDH_P256 = (
    (0,  # COUNT = 0
     "700c48f77f56584c5cc632ca65640db91b6bacce3a4df6b42ce7cc838833d287",
     "db71e509e3fd9b060ddb20ba5c51dcc5948d46fbf640dfe0441782cab85fa4ac",
     "7d7dc5f71eb29ddaf80d6214632eeae03d9058af1fb6d22ed80badb62bc1a534",
     "ead218590119e8876b29146ff89ca61770c4edbbf97d38ce385ed281d8a6b230",
     "28af61281fd35e2fa7002523acc85a429cb06ee6648325389f59edfce1405141",
     "46fc62106420ff012e54a434fbdd2d25ccc5852060561e68040dd7778997bd7b",
    ),
    (1,  # COUNT = 1
     "809f04289c64348c01515eb03d5ce7ac1a8cb9498f5caa50197e58d43a86a7ae",
     "b29d84e811197f25eba8f5194092cb6ff440e26d4421011372461f579271cda3",
     "38f65d6dce47676044d58ce5139582d568f64bb16098d179dbab07741dd5caf5",
     "119f2f047902782ab0c9e27a54aff5eb9b964829ca99c06b02ddba95b0a3f6d0",
     "8f52b726664cac366fc98ac7a012b2682cbd962e5acb544671d41b9445704d1d",
     "057d636096cb80b67a8c038c890e887d1adfa4195e9b3ce241c8a778c59cda67",
    ),
    (2,  # COUNT = 2
     "a2339c12d4a03c33546de533268b4ad667debf458b464d77443636440ee7fec3",
     "ef48a3ab26e20220bcda2c1851076839dae88eae962869a497bf73cb66faf536",
     "1accfaf1b97712b85a6f54b148985a1bdc4c9bec0bd258cad4b3d603f49f32c8",
     "d9f2b79c172845bfdb560bbb01447ca5ecc0470a09513b6126902c6b4f8d1051",
     "f815ef5ec32128d3487834764678702e64e164ff7315185e23aff5facd96d7bc",
     "2d457b78b4614132477618a5b077965ec90730a8c81a1c75d6d4ec68005d67ec",
    ),
    (3,  # COUNT = 3
     "df3989b9fa55495719b3cf46dccd28b5153f7808191dd518eff0c3cff2b705ed",
     "422294ff46003429d739a33206c8752552c8ba54a270defc06e221e0feaf6ac4",
     "207c43a79bfee03db6f4b944f53d2fb76cc49ef1c9c4d34d51b6c65c4db6932d",
     "24277c33f450462dcb3d4801d57b9ced05188f16c28eda873258048cd1607e0d",
     "c4789753e2b1f63b32ff014ec42cd6a69fac81dfe6d0d6fd4af372ae27c46f88",
     "96441259534b80f6aee3d287a6bb17b5094dd4277d9e294f8fe73e48bf2a0024",
    ),
    (4,  # COUNT = 4
     "41192d2813e79561e6a1d6f53c8bc1a433a199c835e141b05a74a97b0faeb922",
     "1af98cc45e98a7e041b01cf35f462b7562281351c8ebf3ffa02e33a0722a1328",
     "59137e38152350b195c9718d39673d519838055ad908dd4757152fd8255c09bf",
     "a8c5fdce8b62c5ada598f141adb3b26cf254c280b2857a63d2ad783a73115f6b",
     "806e1aafec4af80a0d786b3de45375b517a7e5b51ffb2c356537c9e6ef227d4a",
     "19d44c8d63e8e8dd12c22a87b8cd4ece27acdde04dbf47f7f27537a6999a8e62",
    ),
)
CAVP_SIGVER_P256_SHA256 = (
    (  # Result = F (3 - S changed)
     "e4796db5f785f207aa30d311693b3702821dff1168fd2e04c0836825aefd850d"
     "9aa60326d88cde1a23c7745351392ca2288d632c264f197d05cd424a30336c19"
     "fd09bb229654f0222fcb881a4b35c290a093ac159ce13409111ff0358411133c"
     "24f5b8e2090d6db6558afc36f06ca1f6ef779785adba68db27a409859fc4c4a0",
     "87f8f2b218f49845f6f10eec3877136269f5c1a54736dbdf69f89940cad41555",
     "e15f369036f49842fac7a86c8a2b0557609776814448b8f5e84aa9f4395205e9",
     "d19ff48b324915576416097d2544f7cbdf8768b1454ad20e0baac50e211f23b0",
     "a3e81e59311cdfff2d4784949f7a2cb50ba6c3a91fa54710568e61aca3e847c6",
     False),
    (  # Result = F (2 - R changed)
     "069a6e6b93dfee6df6ef6997cd80dd2182c36653cef10c655d524585655462d6"
     "83877f95ecc6d6c81623d8fac4e900ed0019964094e7de91f1481989ae187300"
     "4565789cbf5dc56c62aedc63f62f3b894c9c6f7788c8ecaadc9bd0e81ad91b2b"
     "3569ea12260e93924fdddd3972af5273198f5efda0746219475017557616170e",
     "5cf02a00d205bdfee2016f7421807fc38ae69e6b7ccd064ee689fc1a94a9f7d2",
     "ec530ce3cc5c9d1af463f264d685afe2b4db4b5828d7e61b748930f3ce622a85",
     "dc23d130c6117fb5751201455e99f36f59aba1a6a21cf2d0e7481a97451d6693",
     "d6ce7708c18dbf35d4f8aa7240922dc6823f2e7058cbc1484fcad1599db5018c",
     False),
    (  # Result = F (4 - Q changed)
     "df04a346cf4d0e331a6db78cca2d456d31b0a000aa51441defdb97bbeb20b94d"
     "8d746429a393ba88840d661615e07def615a342abedfa4ce912e562af7149598"
     "96858af817317a840dcff85a057bb91a3c2bf90105500362754a6dd321cdd861"
     "28cfc5f04667b57aa78c112411e42da304f1012d48cd6a7052d7de44ebcc01de",
     "2ddfd145767883ffbb0ac003ab4a44346d08fa2570b3120dcce94562422244cb",
     "5f70c7d11ac2b7a435ccfbbae02c3df1ea6b532cc0e9db74f93fffca7c6f9a64",
     "9913111cff6f20c5bf453a99cd2c2019a4e749a49724a08774d14e4c113edda8",
     "9467cd4cd21ecb56b0cab0a9a453b43386845459127a952421f5c6382866c5cc",
     False),
    (  # Result = P (0 )
     "e1130af6a38ccb412a9c8d13e15dbfc9e69a16385af3c3f1e5da954fd5e7c45f"
     "d75e2b8c36699228e92840c0562fbf3772f07e17f1add56588dd45f7450e1217"
     "ad239922dd9c32695dc71ff2424ca0dec1321aa47064a044b7fe3c2b97d03ce4"
     "70a592304c5ef21eed9f93da56bb232d1eeb0035f9bf0dfafdcc4606272b20a3",
     "e424dc61d4bb3cb7ef4344a7f8957a0c5134e16f7a67c074f82e6e12f49abf3c",
     "970eed7aa2bc48651545949de1dddaf0127e5965ac85d1243d6f60e7dfaee927",
     "bf96b99aa49c705c910be33142017c642ff540c76349b9dab72f981fd9347f4f",
     "17c55095819089c2e03b9cd415abdf12444e323075d98f31920b9e0f57ec871c",
     True),
    (  # Result = P (0 )
     "73c5f6a67456ae48209b5f85d1e7de7758bf235300c6ae2bdceb1dcb27a7730f"
     "b68c950b7fcada0ecc4661d3578230f225a875e69aaa17f1e71c6be5c831f226"
     "63bac63d0c7a9635edb0043ff8c6f26470f02a7bc56556f1437f06dfa27b487a"
     "6c4290d8bad38d4879b334e341ba092dde4e4ae694a9c09302e2dbf443581c08",
     "e0fc6a6f50e1c57475673ee54e3a57f9a49f3328e743bf52f335e3eeaa3d2864",
     "7f59d689c91e463607d9194d99faf316e25432870816dde63f5d4b373f12f22a",
     "1d75830cd36f4c9aa181b2c4221e87f176b7f05b7c87824e82e396c88315c407",
     "cb2acb01dac96efc53a32d4a0d85d0c2e48955214783ecf50a4f0414a319c05a",
     True),
    (  # Result = F (2 - R changed)
     "666036d9b4a2426ed6585a4e0fd931a8761451d29ab04bd7dc6d0c5b9e38e6c2"
     "b263ff6cb837bd04399de3d757c6c7005f6d7a987063cf6d7e8cb38a4bf0d74a"
     "282572bd01d0f41e3fd066e3021575f0fa04f27b700d5b7ddddf50965993c3f9"
     "c7118ed78888da7cb221849b3260592b8e632d7c51e935a0ceae15207bedd548",
     "a849bef575cac3c6920fbce675c3b787136209f855de19ffe2e8d29b31a5ad86",
     "bf5fe4f7858f9b805bd8dcc05ad5e7fb889de2f822f3d8b41694e6c55c16b471",
     "25acc3aa9d9e84c7abf08f73fa4195acc506491d6fc37cb9074528a7db87b9d6",
     "9b21d5b5259ed3f2ef07dfec6cc90d3a37855d1ce122a85ba6a333f307d31537",
     False),
    (  # Result = F (4 - Q changed)
     "7e80436bce57339ce8da1b5660149a20240b146d108deef3ec5da4ae256f8f89"
     "4edcbbc57b34ce37089c0daa17f0c46cd82b5a1599314fd79d2fd2f446bd5a25"
     "b8e32fcf05b76d644573a6df4ad1dfea707b479d97237a346f1ec632ea5660ef"
     "b57e8717a8628d7f82af50a4e84b11f21bdff6839196a880ae20b2a0918d58cd",
     "3dfb6f40f2471b29b77fdccba72d37c21bba019efa40c1c8f91ec405d7dcc5df",
     "f22f953f1e395a52ead7f3ae3fc47451b438117b1e04d613bc8555b7d6e6d1bb",
     "548886278e5ec26bed811dbb72db1e154b6f17be70deb1b210107decb1ec2a5a",
     "e93bfebd2f14f3d827ca32b464be6e69187f5edbd52def4f96599c37d58eee75",
     False),
    (  # Result = F (1 - Message changed)
     "1669bfb657fdc62c3ddd63269787fc1c969f1850fb04c933dda063ef74a56ce1"
     "3e3a649700820f0061efabf849a85d474326c8a541d99830eea8131eaea584f2"
     "2d88c353965dabcdc4bf6b55949fd529507dfb803ab6b480cd73ca0ba00ca19c"
     "438849e2cea262a1c57d8f81cd257fb58e19dec7904da97d8386e87b84948169",
     "69b7667056e1e11d6caf6e45643f8b21e7a4bebda463c7fdbc13bc98efbd0214",
     "d3f9b12eb46c7c6fda0da3fc85bc1fd831557f9abc902a3be3cb3e8be7d1aa2f",
     "288f7a1cd391842cce21f00e6f15471c04dc182fe4b14d92dc18910879799790",
     "247b3c4e89a3bcadfea73c7bfd361def43715fa382b8c3edf4ae15d6e55e9979",
     False),
    (  # Result = F (3 - S changed)
     "3fe60dd9ad6caccf5a6f583b3ae65953563446c4510b70da115ffaa0ba04c076"
     "115c7043ab8733403cd69c7d14c212c655c07b43a7c71b9a4cffe22c2684788e"
     "c6870dc2013f269172c822256f9e7cc674791bf2d8486c0f5684283e1649576e"
     "fc982ede17c7b74b214754d70402fb4bb45ad086cf2cf76b3d63f7fce39ac970",
     "bf02cbcf6d8cc26e91766d8af0b164fc5968535e84c158eb3bc4e2d79c3cc682",
     "069ba6cb06b49d60812066afa16ecf7b51352f2c03bd93ec220822b1f3dfba03",
     "f5acb06c59c2b4927fb852faa07faf4b1852bbb5d06840935e849c4d293d1bad",
     "049dab79c89cc02f1484c437f523e080a75f134917fda752f2d5ca397addfe5d",
     False),
    (  # Result = F (2 - R changed)
     "983a71b9994d95e876d84d28946a041f8f0a3f544cfcc055496580f1dfd4e312"
     "a2ad418fe69dbc61db230cc0c0ed97e360abab7d6ff4b81ee970a7e97466acfd"
     "9644f828ffec538abc383d0e92326d1c88c55e1f46a668a039beaa1be631a891"
     "29938c00a81a3ae46d4aecbf9707f764dbaccea3ef7665e4c4307fa0b0a3075c",
     "224a4d65b958f6d6afb2904863efd2a734b31798884801fcab5a590f4d6da9de",
     "178d51fddada62806f097aa615d33b8f2404e6b1479f5fd4859d595734d6d2b9",
     "87b93ee2fecfda54deb8dff8e426f3c72c8864991f8ec2b3205bb3b416de93d2",
     "4044a24df85be0cc76f21a4430b75b8e77b932a87f51e4eccbc45c263ebf8f66",
     False),
    (  # Result = F (3 - S changed)
     "4a8c071ac4fd0d52faa407b0fe5dab759f7394a5832127f2a3498f34aac28733"
     "9e043b4ffa79528faf199dc917f7b066ad65505dab0e11e6948515052ce20cfd"
     "b892ffb8aa9bf3f1aa5be30a5bbe85823bddf70b39fd7ebd4a93a2f75472c1d4"
     "f606247a9821f1a8c45a6cb80545de2e0c6c0174e2392088c754e9c8443eb5af",
     "43691c7795a57ead8c5c68536fe934538d46f12889680a9cb6d055a066228369",
     "f8790110b3c3b281aa1eae037d4f1234aff587d903d93ba3af225c27ddc9ccac",
     "8acd62e8c262fa50dd9840480969f4ef70f218ebf8ef9584f199031132c6b1ce",
     "cfca7ed3d4347fb2a29e526b43c348ae1ce6c60d44f3191b6d8ea3a2d9c92154",
     False),
    (  # Result = F (1 - Message changed)
     "0a3a12c3084c865daf1d302c78215d39bfe0b8bf28272b3c0b74beb4b7409db0"
     "718239de700785581514321c6440a4bbaea4c76fa47401e151e68cb6c29017f0"
     "bce4631290af5ea5e2bf3ed742ae110b04ade83a5dbd7358f29a85938e23d87a"
     "c8233072b79c94670ff0959f9c7f4517862ff829452096c78f5f2e9a7e4e9216",
     "9157dbfcf8cf385f5bb1568ad5c6e2a8652ba6dfc63bc1753edf5268cb7eb596",
     "972570f4313d47fc96f7c02d5594d77d46f91e949808825b3d31f029e8296405",
     "dfaea6f297fa320b707866125c2a7d5d515b51a503bee817de9faa343cc48eeb",
     "8f780ad713f9c3e5a4f7fa4c519833dfefc6a7432389b1e4af463961f09764f2",
     False),
    (  # Result = F (4 - Q changed)
     "785d07a3c54f63dca11f5d1a5f496ee2c2f9288e55007e666c78b007d95cc285"
     "81dce51f490b30fa73dc9e2d45d075d7e3a95fb8a9e1465ad191904124160b7c"
     "60fa720ef4ef1c5d2998f40570ae2a870ef3e894c2bc617d8a1dc85c3c557749"
     "28c38789b4e661349d3f84d2441a3b856a76949b9f1f80bc161648a1cad5588e",
     "072b10c081a4c1713a294f248aef850e297991aca47fa96a7470abe3b8acfdda",
     "9581145cca04a0fb94cedce752c8f0370861916d2a94e7c647c5373ce6a4c8f5",
     "09f5483eccec80f9d104815a1be9cc1a8e5b12b6eb482a65c6907b7480cf4f19",
     "a4f90e560c5e4eb8696cb276e5165b6a9d486345dedfb094a76e8442d026378d",
     False),
    (  # Result = F (1 - Message changed)
     "76f987ec5448dd72219bd30bf6b66b0775c80b394851a43ff1f537f140a6e722"
     "9ef8cd72ad58b1d2d20298539d6347dd5598812bc65323aceaf05228f738b5ad"
     "3e8d9fe4100fd767c2f098c77cb99c2992843ba3eed91d32444f3b6db6cd212d"
     "d4e5609548f4bb62812a920f6e2bf1581be1ebeebdd06ec4e971862cc42055ca",
     "09308ea5bfad6e5adf408634b3d5ce9240d35442f7fe116452aaec0d25be8c24",
     "f40c93e023ef494b1c3079b2d10ef67f3170740495ce2cc57f8ee4b0618b8ee5",
     "5cc8aa7c35743ec0c23dde88dabd5e4fcd0192d2116f6926fef788cddb754e73",
     "9c9c045ebaa1b828c32f82ace0d18daebf5e156eb7cbfdc1eff4399a8a900ae7",
     False),
    (  # Result = P (0 )
     "60cd64b2cd2be6c33859b94875120361a24085f3765cb8b2bf11e026fa9d8855"
     "dbe435acf7882e84f3c7857f96e2baab4d9afe4588e4a82e17a78827bfdb5ddb"
     "d1c211fbc2e6d884cddd7cb9d90d5bf4a7311b83f352508033812c776a0e00c0"
     "03c7e0d628e50736c7512df0acfa9f2320bd102229f46495ae6d0857cc452a84",
     "2d98ea01f754d34bbc3003df5050200abf445ec728556d7ed7d5c54c55552b6d",
     "9b52672742d637a32add056dfd6d8792f2a33c2e69dafabea09b960bc61e230a",
     "06108e525f845d0155bf60193222b3219c98e3d49424c2fb2a0987f825c17959",
     "62b5cdd591e5b507e560167ba8f6f7cda74673eb315680cb89ccbc4eec477dce",
     True),
)
CAVP_PKV_P256 = (
    ("e0f7449c5588f24492c338f2bc8f7865f755b958d48edb0f2d0056e50c3fd5b7",
     "86d7e9255d0f4b6f44fa2cd6f8ba3c0aa828321d6d8cc430ca6284ce1d5b43a0",
     "P (0 )"),
    ("d17c446237d9df87266ba3a91ff27f45abfdcb77bfd83536e92903efb861a9a9",
     "1eabb6a349ce2cd447d777b6739c5fc066add2002d2029052c408d0701066231c",
     "F (1 - Q_x or Q_y out of range)"),
    ("17875397ae87369365656d490e8ce956911bd97607f2aff41b56f6f3a61989826",
     "980a3c4f61b9692633fbba5ef04c9cb546dd05cdec9fa8428b8849670e2fba92",
     "F (1 - Q_x or Q_y out of range)"),
    ("f2d1c0dc0852c3d8a2a2500a23a44813ccce1ac4e58444175b440469ffc12273",
     "32bfe992831b305d8c37b9672df5d29fcb5c29b4a40534683e3ace23d24647dd",
     "F (2 - Point not on curve)"),
    ("10b0ca230fff7c04768f4b3d5c75fa9f6c539bea644dffbec5dc796a213061b58",
     "f5edf37c11052b75f771b7f9fa050e353e464221fec916684ed45b6fead38205",
     "F (1 - Q_x or Q_y out of range)"),
    ("2c1052f25360a15062d204a056274e93cbe8fc4c4e9b9561134ad5c15ce525da",
     "ced9783713a8a2a09eff366987639c625753295d9a85d0f5325e32dedbcada0b",
     "P (0 )"),
    ("a40d077a87dae157d93dcccf3fe3aca9c6479a75aa2669509d2ef05c7de6782f",
     "503d86b87d743ba20804fd7e7884aa017414a7b5b5963e0d46e3a9611419ddf3",
     "F (2 - Point not on curve)"),
    ("2633d398a3807b1895548adbb0ea2495ef4b930f91054891030817df87d4ac0a",
     "d6b2f738e3873cc8364a2d364038ce7d0798bb092e3dd77cbdae7c263ba618d2",
     "P (0 )"),
    ("14bf57f76c260b51ec6bbc72dbd49f02a56eaed070b774dc4bad75a54653c3d56",
     "7a231a23bf8b3aa31d9600d888a0678677a30e573decd3dc56b33f365cc11236",
     "F (1 - Q_x or Q_y out of range)"),
    ("2fa74931ae816b426f484180e517f5050c92decfc8daf756cd91f54d51b302f1",
     "5b994346137988c58c14ae2152ac2f6ad96d97decb33099bd8a0210114cd1141",
     "P (0 )"),
    ("f8c6dd3181a76aa0e36c2790bba47041acbe7b1e473ff71eee39a824dc595ff0",
     "9c965f227f281b3072b95b8daf29e88b35284f3574462e268e529bbdc50e9e52",
     "F (2 - Point not on curve)"),
    ("7a81a7e0b015252928d8b36e4ca37e92fdc328eb25c774b4f872693028c4be38",
     "08862f7335147261e7b1c3d055f9a316e4cab7daf99cc09d1c647f5dd6e7d5bb",
     "F (2 - Point not on curve)"),
)

# ── Project Wycheproof subset ───────────────────────────────────────────────
# Rows: (tcId, comment, public, msg or private, sig or shared, result).
# ECDSA keys are SEC 1 uncompressed; ECDH public keys are SEC 1 uncompressed
# or compressed. In raw r||s the "+ n" and "+ 2**256" rows fail on length
# (P1363 widens the field to hold them), which is still a refusal.

WYCHEPROOF_ECDSA_P256_SHA256_P1363 = (
    (1, 'signature malleability',
     '042927b10512bae3eddcfe467828128bad2903269919f7086069c8c4df6c732838c7787964eaac00e5921fb1498a60f4606766b3d9685001558d1a974e7341513e',
     '313233343030',
     '2ba3a8be6b94d5ec80a6d9d1190a436effe50d85a1eee859b8cc6af9bd5c2e184cd60b855d442f5b3c7b11eb6c4e0ae7525fe710fab9aa7c77a67f79e6fadd76',
     'valid'),
    (2, 'replaced r by r + n',
     '042927b10512bae3eddcfe467828128bad2903269919f7086069c8c4df6c732838c7787964eaac00e5921fb1498a60f4606766b3d9685001558d1a974e7341513e',
     '313233343030',
     '012ba3a8bd6b94d5ed80a6d9d1190a436ebccc0833490686deac8635bcb9bf536900b329f479a2bbd0a5c384ee1493b1f5186a87139cac5df4087c134b49156847db',
     'invalid'),
    (4, 'replaced r by n - r',
     '042927b10512bae3eddcfe467828128bad2903269919f7086069c8c4df6c732838c7787964eaac00e5921fb1498a60f4606766b3d9685001558d1a974e7341513e',
     '313233343030',
     'd45c5740946b2a147f59262ee6f5bc90bd01ed280528b62b3aed5fc93f06f739b329f479a2bbd0a5c384ee1493b1f5186a87139cac5df4087c134b49156847db',
     'invalid'),
    (7, 'replaced s by s + n',
     '042927b10512bae3eddcfe467828128bad2903269919f7086069c8c4df6c732838c7787964eaac00e5921fb1498a60f4606766b3d9685001558d1a974e7341513e',
     '313233343030',
     '01b329f478a2bbd0a6c384ee1493b1f518276e0e4a5375928d6fcd160c11cb6d2c00b329f479a2bbd0a5c384ee1493b1f5186a87139cac5df4087c134b49156847db',
     'invalid'),
    (9, 'replaced s by s + 2**256',
     '042927b10512bae3eddcfe467828128bad2903269919f7086069c8c4df6c732838c7787964eaac00e5921fb1498a60f4606766b3d9685001558d1a974e7341513e',
     '313233343030',
     '01b329f479a2bbd0a5c384ee1493b1f5186a87139cac5df4087c134b49156847db00b329f479a2bbd0a5c384ee1493b1f5186a87139cac5df4087c134b49156847db',
     'invalid'),
    (12, 'Signature with special case values r=0 and s=1',
     '042927b10512bae3eddcfe467828128bad2903269919f7086069c8c4df6c732838c7787964eaac00e5921fb1498a60f4606766b3d9685001558d1a974e7341513e',
     '313233343030',
     '00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000001',
     'invalid'),
    (18, 'Signature with special case values r=1 and s=0',
     '042927b10512bae3eddcfe467828128bad2903269919f7086069c8c4df6c732838c7787964eaac00e5921fb1498a60f4606766b3d9685001558d1a974e7341513e',
     '313233343030',
     '00000000000000000000000000000000000000000000000000000000000000010000000000000000000000000000000000000000000000000000000000000000',
     'invalid'),
    (20, 'Signature with special case values r=1 and s=n',
     '042927b10512bae3eddcfe467828128bad2903269919f7086069c8c4df6c732838c7787964eaac00e5921fb1498a60f4606766b3d9685001558d1a974e7341513e',
     '313233343030',
     '0000000000000000000000000000000000000000000000000000000000000001ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551',
     'invalid'),
    (26, 'Signature with special case values r=n and s=1',
     '042927b10512bae3eddcfe467828128bad2903269919f7086069c8c4df6c732838c7787964eaac00e5921fb1498a60f4606766b3d9685001558d1a974e7341513e',
     '313233343030',
     'ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc6325510000000000000000000000000000000000000000000000000000000000000001',
     'invalid'),
    (35, 'Signature with special case values r=n - 1 and s=n - 1',
     '042927b10512bae3eddcfe467828128bad2903269919f7086069c8c4df6c732838c7787964eaac00e5921fb1498a60f4606766b3d9685001558d1a974e7341513e',
     '313233343030',
     'ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632550ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632550',
     'invalid'),
    (47, 'Signature with special case values r=p and s=1',
     '042927b10512bae3eddcfe467828128bad2903269919f7086069c8c4df6c732838c7787964eaac00e5921fb1498a60f4606766b3d9685001558d1a974e7341513e',
     '313233343030',
     'ffffffff00000001000000000000000000000000ffffffffffffffffffffffff0000000000000000000000000000000000000000000000000000000000000001',
     'invalid'),
    (60, 'Edge case for Shamir multiplication',
     '042927b10512bae3eddcfe467828128bad2903269919f7086069c8c4df6c732838c7787964eaac00e5921fb1498a60f4606766b3d9685001558d1a974e7341513e',
     '3639383139',
     '64a1aab5000d0e804f3e2fc02bdee9be8ff312334e2ba16d11547c97711c898e6af015971cc30be6d1a206d4e013e0997772a2f91d73286ffd683b9bb2cf4f1b',
     'valid'),
    (116, 'r too large',
     '040ad99500288d466940031d72a9f5445a4d43784640855bf0a69874d2de5fe103c5011e6ef2c42dcd50d5d3d29f99ae6eba2c80c9244f4c5422f0979ff0c3ba5e',
     '313233343030',
     'ffffffff00000001000000000000000000000000fffffffffffffffffffffffcffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc63254e',
     'invalid'),
    (121, 'incorrect size of signature',
     '04a71af64de5126a4a4e02b7922d66ce9415ce88a4c9d25514d91082c8725ac9575d47723c8fbe580bb369fec9c2665d8e30a435b9932645482e7c9f11e872296b',
     '313233343030',
     '0501',
     'invalid'),
    (123, 'incorrect size of signature',
     '046627cec4f0731ea23fc2931f90ebe5b7572f597d20df08fc2b31ee8ef16b15726170ed77d8d0a14fc5c9c3c4c9be7f0d3ee18f709bb275eaf2073e258fe694a5',
     '313233343030',
     '0503',
     'invalid'),
    (137, 's is larger than n',
     '043a72476291571193b4d109b2c37b59f2807e8fe9cffd804eacded903e77ca0da592dbc74fee0ca7508cc7bc282b0c51a143286ff53c60131668e7a0929e4ed04',
     '313233343030',
     '0000000000000000000000000000000000000000000000000000000000000006ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc75fbd8',
     'invalid'),
    (152, 's == 1',
     '048aeb368a7027a4d64abdea37390c0c1d6a26f399e2d9734de1eb3d0e1937387405bd13834715e1dbae9b875cf07bd55e1b6691c7f7536aef3b19bf7a4adf576d',
     '313233343030',
     '555555550000000055555555555555553ef7a8e48d07df81a693439654210c700000000000000000000000000000000000000000000000000000000000000001',
     'valid'),
    (153, 's == 0',
     '048aeb368a7027a4d64abdea37390c0c1d6a26f399e2d9734de1eb3d0e1937387405bd13834715e1dbae9b875cf07bd55e1b6691c7f7536aef3b19bf7a4adf576d',
     '313233343030',
     '555555550000000055555555555555553ef7a8e48d07df81a693439654210c700000000000000000000000000000000000000000000000000000000000000000',
     'invalid'),
    (169, 'point at infinity during verify',
     '04b533d4695dd5b8c5e07757e55e6e516f7e2c88fa0239e23f60e8ec07dd70f2871b134ee58cc583278456863f33c3a85d881f7d4a39850143e29d4eaf009afe47',
     '313233343030',
     '7fffffff800000007fffffffffffffffde737d56d38bcf4279dce5617e3192a8555555550000000055555555555555553ef7a8e48d07df81a693439654210c70',
     'invalid'),
    (170, 'edge case for signature malleability',
     '04f50d371b91bfb1d7d14e1323523bc3aa8cbf2c57f9e284de628c8b4536787b86f94ad887ac94d527247cd2e7d0c8b1291c553c9730405380b14cbb209f5fa2dd',
     '313233343030',
     '7fffffff800000007fffffffffffffffde737d56d38bcf4279dce5617e3192a97fffffff800000007fffffffffffffffde737d56d38bcf4279dce5617e3192a8',
     'valid'),
    (171, 'edge case for signature malleability',
     '0468ec6e298eafe16539156ce57a14b04a7047c221bafc3a582eaeb0d857c4d94697bed1af17850117fdb39b2324f220a5698ed16c426a27335bb385ac8ca6fb30',
     '313233343030',
     '7fffffff800000007fffffffffffffffde737d56d38bcf4279dce5617e3192a97fffffff800000007fffffffffffffffde737d56d38bcf4279dce5617e3192a9',
     'valid'),
    (172, 'u1 == 1',
     '0469da0364734d2e530fece94019265fefb781a0f1b08f6c8897bdf6557927c8b866d2d3c7dcd518b23d726960f069ad71a933d86ef8abbcce8b20f71e2a847002',
     '313233343030',
     '555555550000000055555555555555553ef7a8e48d07df81a693439654210c70bb5a52f42f9c9261ed4361f59422a1e30036e7c32b270c8807a419feca605023',
     'valid'),
    (175, 'u2 == n - 1',
     '04cf04ea77e9622523d894b93ff52dc3027b31959503b6fa3890e5e04263f922f1e8528fb7c006b3983c8b8400e57b4ed71740c2f3975438821199bedeaecab2e9',
     '313233343030',
     '555555550000000055555555555555553ef7a8e48d07df81a693439654210c70aaaaaaaa00000000aaaaaaaaaaaaaaaa7def51c91a0fbf034d26872ca84218e1',
     'valid'),
    (204, 'point duplication during verification',
     '045b812fd521aafa69835a849cce6fbdeb6983b442d2444fe70e134c027fc46963838a40f2a36092e9004e92d8d940cf5638550ce672ce8b8d4e15eba5499249e9',
     '313233343030',
     '6f2347cab7dd76858fe0555ac3bc99048c4aacafdfb6bcbe05ea6c42c4934569bb726660235793aa9957a61e76e00c2c435109cf9a15dd624d53f4301047856b',
     'valid'),
    (205, 'duplication bug',
     '045b812fd521aafa69835a849cce6fbdeb6983b442d2444fe70e134c027fc469637c75bf0c5c9f6d17ffb16d2726bf30a9c7aaf31a8d317472b1ea145ab66db616',
     '313233343030',
     '6f2347cab7dd76858fe0555ac3bc99048c4aacafdfb6bcbe05ea6c42c4934569bb726660235793aa9957a61e76e00c2c435109cf9a15dd624d53f4301047856b',
     'invalid'),
    (208, 'comparison with point at infinity ',
     '04dd86d3b5f4a13e8511083b78002081c53ff467f11ebd98a51a633db76665d25045d5c8200c89f2fa10d849349226d21d8dfaed6ff8d5cb3e1b7e17474ebc18f7',
     '313233343030',
     '555555550000000055555555555555553ef7a8e48d07df81a693439654210c703333333300000000333333333333333325c7cbbc549e52e763f1f55a327a3aa9',
     'invalid'),
    (214, 'extreme value for k',
     '040d935bf9ffc115a527735f729ca8a4ca23ee01a4894adf0e3415ac84e808bb343195a3762fea29ed38912bd9ea6c4fde70c3050893a4375850ce61d82eba33c5',
     '313233343030',
     '7cf27b188d034f7e8a52380304b51ac3c08969e277f21b35a60b48fc4766997816a4502e2781e11ac82cbc9d1edd8c981584d13e18411e2f6e0478c34416e3bb',
     'valid'),
    (220, 'extreme value for k',
     '048d3c2c2c3b765ba8289e6ac3812572a25bf75df62d87ab7330c3bdbad9ebfa5c4c6845442d66935b238578d43aec54f7caa1621d1af241d4632e0b780c423f5d',
     '313233343030',
     '6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c29616a4502e2781e11ac82cbc9d1edd8c981584d13e18411e2f6e0478c34416e3bb',
     'valid'),
    (221, 'public key shares x-coordinate with generator',
     '046b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c2964fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5',
     '313233343030',
     'bb5a52f42f9c9261ed4361f59422a1e30036e7c32b270c8807a419feca605023249249246db6db6ddb6db6db6db6db6dad4591868595a8ee6bf5f864ff7be0c2',
     'invalid'),
    (222, 'public key shares x-coordinate with generator',
     '046b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c2964fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5',
     '313233343030',
     '44a5ad0ad0636d9f12bc9e0a6bdd5e1cbcb012ea7bf091fcec15b0c43202d52e249249246db6db6ddb6db6db6db6db6dad4591868595a8ee6bf5f864ff7be0c2',
     'invalid'),
    (225, 'pseudorandom signature',
     '0404aaec73635726f213fb8a9e64da3b8632e41495a944d0045b522eba7240fad587d9315798aaa3a5ba01775787ced05eaaf7b4e09fc81d6d1aa546e8365d525d',
     '',
     'b292a619339f6e567a305c951c0dcbcc42d16e47f219f9e98e76e09d8770b34a0177e60492c5a8242f76f07bfe3661bde59ec2a17ce5bd2dab2abebdf89a62e2',
     'valid'),
    (226, 'pseudorandom signature',
     '0404aaec73635726f213fb8a9e64da3b8632e41495a944d0045b522eba7240fad587d9315798aaa3a5ba01775787ced05eaaf7b4e09fc81d6d1aa546e8365d525d',
     '4d7367',
     '530bd6b0c9af2d69ba897f6b5fb59695cfbf33afe66dbadcf5b8d2a2a6538e23d85e489cb7a161fd55ededcedbf4cc0c0987e3e3f0f242cae934c72caa3f43e9',
     'valid'),
    (253, 'r = 5, x = 5 is valid',
     '04264d796a0dab9b376d34eea6fe297dde1c7b73e53944bc96c8f1e8a6850bb6c9cf5308020eed460c649ddae61d4ef8bb79958113f106befaf4f18876d12a5e64',
     '68656c6c6f2c20776f726c64',
     '0000000000000000000000000000000000000000000000000000000000000005ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc63254e',
     'valid'),
    (255, 'r = 5 + n, x = 5 is invalid; r was not reduced mod n',
     '04264d796a0dab9b376d34eea6fe297dde1c7b73e53944bc96c8f1e8a6850bb6c9cf5308020eed460c649ddae61d4ef8bb79958113f106befaf4f18876d12a5e64',
     '68656c6c6f2c20776f726c64',
     'ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632556ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc63254e',
     'invalid'),
    (257, 'r = 3, x = n + 3 is the smallest possible x with a reduction',
     '04ce24c99032d52ac6ead23c0ae3ec68ef41e51a281fd457808c83136d7dcce90e8f7a154b551e9f39c59279357aa491b2a62bdebc2bb78613883fc72936c057e0',
     '68656c6c6f2c20776f726c64',
     '0000000000000000000000000000000000000000000000000000000000000003ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc63254e',
     'valid'),
    (258, 'r = 4, x = n + 3 is invalid',
     '04c981c75ddfd3910387eb147098fe5658c43aaaa34c681cd6d514b6ad5b6baa6d14fbddb53a6e6db18e90602bc60f2e736d625765f7f2cca4be76f4eeccf12c18',
     '68656c6c6f2c20776f726c64',
     '0000000000000000000000000000000000000000000000000000000000000004ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc63254e',
     'invalid'),
)
WYCHEPROOF_ECDH_P256_ECPOINT = (
    (1, 'normal case',
     '0462d5bd3372af75fe85a040715d0f502428e07046868b0bfdfa61d731afe44f26ac333a93a9e70a81cd5a95b5bf8d13990eb741c8c38872b4a07d275a014e30cf',
     '0612465c89a023ab17855b0a6bcebfd3febb53aef84138647b5352e02c10c346',
     '53020d908b0219328b658b525f26780e3ae12bcd952bb25a93bc0895e1714285',
     'valid'),
    (2, 'compressed public key',
     '0362d5bd3372af75fe85a040715d0f502428e07046868b0bfdfa61d731afe44f26',
     '0612465c89a023ab17855b0a6bcebfd3febb53aef84138647b5352e02c10c346',
     '53020d908b0219328b658b525f26780e3ae12bcd952bb25a93bc0895e1714285',
     'acceptable'),
    (4, 'shared secret has x-coordinate p-3',
     '04a1ecc24bf0d0053d23f5fd80ddf1735a1925039dc1176c581a7e795163c8b9ba2cb5a4e4d5109f4527575e3137b83d79a9bcb3faeff90d2aca2bed71bb523e7e',
     '0a0d622a47e48f6bc1038ace438c6f528aa00ad2bd1da5f13ee46bf5f633d71a',
     'ffffffff00000001000000000000000000000000fffffffffffffffffffffffc',
     'valid'),
    (228, 'point with coordinate y = 1',
     '0409e78d4ef60d05f750f6636209092bc43cbdd6b47e11a9de20a9feb2a50bb96c0000000000000000000000000000000000000000000000000000000000000001',
     '00809c461d8b39163537ff8f5ef5b977e4cdb980e70e38a7ee0b37cc876729e9ff',
     '28f67757acc28b1684ba76ffd534aed42d45b8b3f10b82a5699416eff7199a74',
     'valid'),
    (315, 'edge case private key',
     '0431028f3377fc8f2b1967edaab90213acad0da9f50897f08f57537f78f116744743a1930189363bbde2ac4cbd1649cdc6f451add71dd2f16a8a867f2b17caa16b',
     '03',
     '85a0b58519b28e70a694ec5198f72c4bfdabaa30a70f7143b5b1cd7536f716ca',
     'valid'),
    (330, 'CVE-2017-8932',
     '04023819813ac969847059028ea88a1f30dfbcde03fc791d3a252c6b41211882eaf93e4ae433cc12cf2a43fc0ef26400c0e125508224cdb649380f25479148a4ad',
     '2a265f8bcbdcaf94d58519141e578124cb40d64a501fba9c11847b28965bc737',
     '4d4de80f1534850d261075997e3049321a0864082d24a917863366c0724f5ae3',
     'valid'),
    (332, 'point is not on curve',
     '0400000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000',
     '7e4aa54f714bf01df85c50269bea3a86721f84afe74f7b41ea58abcf3474e88d',
     '',
     'invalid'),
    (333, 'point is not on curve',
     '0400000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000001',
     '7e4aa54f714bf01df85c50269bea3a86721f84afe74f7b41ea58abcf3474e88d',
     '',
     'invalid'),
    (334, 'point is not on curve',
     '040000000000000000000000000000000000000000000000000000000000000000ffffffff00000001000000000000000000000000fffffffffffffffffffffffe',
     '7e4aa54f714bf01df85c50269bea3a86721f84afe74f7b41ea58abcf3474e88d',
     '',
     'invalid'),
    (348, '',
     '',
     '7e4aa54f714bf01df85c50269bea3a86721f84afe74f7b41ea58abcf3474e88d',
     '',
     'invalid'),
    (349, 'invalid public key',
     '02fd4bf61763b46581fd9174d623516cf3c81edd40e29ffa2777fb6cb0ae3ce535',
     '6f953faff3599e6c762d7f4cabfeed092de2add1df1bc5748c6cbb725cf35458',
     '',
     'invalid'),
    (350, 'public key is a low order point on twist',
     '03efdde3b32872a9effcf3b94cbf73aa7b39f9683ece9121b9852167f4e3da609b',
     '00d27edf0ff5b6b6b465753e7158370332c153b468a1be087ad0f490bdb99e5f02',
     '',
     'invalid'),
    (351, 'public key is a low order point on twist',
     '02efdde3b32872a9effcf3b94cbf73aa7b39f9683ece9121b9852167f4e3da609b',
     '00d27edf0ff5b6b6b465753e7158370332c153b468a1be087ad0f490bdb99e5f03',
     '',
     'invalid'),
    (352, 'public key is a low order point on twist',
     '02c49524b2adfd8f5f972ef554652836e2efb2d306c6d3b0689234cec93ae73db5',
     '0095ead84540c2d027aa3130ff1b47888cc1ed67e8dda46156e71ce0991791e835',
     '',
     'invalid'),
)


def _pt(x_hex: str, y_hex: str):
    return (int(x_hex, 16), int(y_hex, 16))


class _Shifted:
    """Iterates as `point` but indexes as (0, 0)."""

    def __init__(self, point):
        self.point = point

    def __iter__(self):
        return iter(self.point)

    def __getitem__(self, i):
        return (0, 0)[i]


def _not_on_curve():
    # G with y nudged: both coordinates in range, the equation fails.
    return (G[0], (G[1] + 1) % P)


class TestDomain(unittest.TestCase):
    def test_generator_on_curve(self):
        self.assertTrue(p256.is_on_curve(G))

    def test_n_times_g_is_identity(self):
        self.assertIsNone(p256.scalar_mult(N, G))

    def test_n_times_any_point_is_identity(self):
        self.assertIsNone(p256.scalar_mult(N, p256.public_key(RFC6979_X)))

    def test_n_minus_1_times_g_is_minus_g(self):
        self.assertEqual(p256.scalar_mult(N - 1, G), (G[0], P - G[1]))

    def test_zero_times_g_is_identity(self):
        self.assertIsNone(p256.scalar_mult(0, G))

    def test_scalar_not_reduced(self):
        self.assertEqual(p256.scalar_mult(N + 5, G), p256.scalar_mult(5, G))

    def test_negative_scalar_refused(self):
        with self.assertRaises(ScalarRangeError):
            p256.scalar_mult(-1, G)

    def test_group_law(self):
        g2 = p256.point_double(G)
        g3 = p256.point_add(g2, G)
        self.assertEqual(g2, p256.scalar_mult(2, G))
        self.assertEqual(g3, p256.scalar_mult(3, G))
        self.assertIsNone(p256.point_add(G, p256.point_neg(G)))
        self.assertEqual(p256.point_add(G, None), G)
        self.assertEqual(p256.point_add(None, G), G)

    def test_operations_validate_points(self):
        with self.assertRaises(NotOnCurveError):
            p256.scalar_mult(2, _not_on_curve())
        with self.assertRaises(NotOnCurveError):
            p256.point_add(G, _not_on_curve())
        with self.assertRaises(NotOnCurveError):
            p256.point_add(_not_on_curve(), G)
        with self.assertRaises(NotOnCurveError):
            p256.point_add(_not_on_curve(), None)
        with self.assertRaises(NotOnCurveError):
            p256.point_neg(_not_on_curve())
        for encode in (p256.encode_compressed, p256.encode_uncompressed,
                       p256.encode_raw):
            with self.subTest(encode=encode.__name__):
                with self.assertRaises(NotOnCurveError):
                    encode(_not_on_curve())

    def test_bool_scalar_refused(self):
        for bad in (True, False, 2.0):
            with self.subTest(k=bad):
                with self.assertRaises(ScalarRangeError):
                    p256.scalar_mult(bad, G)

    def test_int_subclass_refused(self):
        # validate_point's own tuple is what gets used; an int subclass is
        # refused outright so it cannot change behaviour after validation.
        class Sneaky(int):
            pass
        with self.assertRaises(CoordinateRangeError):
            p256.validate_point((Sneaky(G[0]), G[1]))
        with self.assertRaises(ScalarRangeError):
            p256.scalar_mult(Sneaky(2), G)
        with self.assertRaises(ScalarRangeError):
            p256.ecdh(Sneaky(2), G)

    def test_operations_use_the_validated_tuple(self):
        # A sequence that yields G once and then garbage on indexing: if an
        # operation validated by unpacking but then re-indexed the caller's
        # object, it would compute with the garbage.
        self.assertEqual(p256.point_neg(_Shifted(G)), (G[0], P - G[1]))
        self.assertEqual(p256.point_add(_Shifted(G), None), G)
        self.assertEqual(p256.point_add(G, _Shifted(G)), p256.scalar_mult(2, G))
        self.assertEqual(p256.scalar_mult(2, _Shifted(G)),
                         p256.scalar_mult(2, G))
        self.assertEqual(p256.ecdh(3, _Shifted(G)), p256.ecdh(3, G))
        sig = p256.ecdsa_sign(RFC6979_X, b"sample")
        self.assertTrue(p256.ecdsa_verify(_Shifted((RFC6979_UX, RFC6979_UY)),
                                          b"sample", sig))


class TestPointValidation(unittest.TestCase):
    def test_identity_refused(self):
        with self.assertRaises(IdentityPointError):
            p256.validate_point(None)
        self.assertFalse(p256.is_on_curve(None))

    def test_off_curve_refused(self):
        with self.assertRaises(NotOnCurveError):
            p256.validate_point(_not_on_curve())
        self.assertFalse(p256.is_on_curve(_not_on_curve()))

    def test_x_ge_p_refused(self):
        # x + p is the same residue: an unreduced coordinate must not pass.
        for x in (G[0] + P, P):
            with self.assertRaises(CoordinateRangeError):
                p256.validate_point((x, G[1]))
        self.assertFalse(p256.is_on_curve((G[0] + P, G[1])))

    def test_y_ge_p_refused(self):
        for y in (G[1] + P, P):
            with self.assertRaises(CoordinateRangeError):
                p256.validate_point((G[0], y))

    def test_negative_coordinate_refused(self):
        with self.assertRaises(CoordinateRangeError):
            p256.validate_point((G[0], G[1] - P))
        with self.assertRaises(CoordinateRangeError):
            p256.validate_point((G[0] - P, G[1]))
        self.assertFalse(p256.is_on_curve((G[0] - P, G[1])))

    def test_is_on_curve_y_range(self):
        for y in (G[1] + P, G[1] - P, P):
            with self.subTest(y=hex(y)[:10]):
                self.assertFalse(p256.is_on_curve((G[0], y)))

    def test_non_int_refused(self):
        for bad in ((True, G[1]), (float(G[0]), G[1]), (G[0],), "xy"):
            with self.subTest(bad=bad):
                with self.assertRaises(CoordinateRangeError):
                    p256.validate_point(bad)

    def test_distinct_exception_kinds(self):
        kinds = {IdentityPointError, NotOnCurveError, CoordinateRangeError,
                 PointEncodingError}
        self.assertEqual(len(kinds), 4)
        for kind in kinds:
            self.assertTrue(issubclass(kind, InvalidPointError))
            for other in kinds - {kind}:
                self.assertFalse(issubclass(kind, other))

    def test_cavp_pkv(self):
        for qx, qy, result in CAVP_PKV_P256:
            with self.subTest(qx=qx[:16], result=result):
                point = _pt(qx, qy)
                if result.startswith("P"):
                    self.assertEqual(p256.validate_point(point), point)
                elif result.startswith("F (1"):
                    with self.assertRaises(CoordinateRangeError):
                        p256.validate_point(point)
                else:
                    self.assertTrue(result.startswith("F (2"))
                    with self.assertRaises(NotOnCurveError):
                        p256.validate_point(point)


class TestVerifierKeyRefused(unittest.TestCase):
    """Design, Verification: "a verifier key that is off the curve or the
    identity point: refused". The verifier key travels as raw X||Y."""

    def test_valid_key_accepted(self):
        q = p256.public_key(RFC6979_X)
        self.assertEqual(p256.decode_raw(p256.encode_raw(q)), q)

    def test_off_curve_refused(self):
        raw = p256.int_to_bytes32(G[0]) + p256.int_to_bytes32((G[1] + 1) % P)
        with self.assertRaises(NotOnCurveError):
            p256.decode_raw(raw)

    def test_identity_refused(self):
        # The identity has no X||Y form: encoding it is refused, and the
        # all-zero block a careless encoder would send for it is not a point
        # ((0, 0) is not on P-256).
        with self.assertRaises(IdentityPointError):
            p256.encode_raw(None)
        with self.assertRaises(NotOnCurveError):
            p256.decode_raw(bytes(64))

    def test_coordinate_ge_p_refused(self):
        for raw in (p256.int_to_bytes32(P) + p256.int_to_bytes32(G[1]),
                    b"\xff" * 32 + p256.int_to_bytes32(G[1]),
                    p256.int_to_bytes32(G[0]) + p256.int_to_bytes32(P)):
            with self.assertRaises(CoordinateRangeError):
                p256.decode_raw(raw)

    def test_wrong_length_refused(self):
        good = p256.encode_raw(G)
        for bad in (good[:-1], good + b"\x00", b"\x04" + good,
                    p256.encode_compressed(G), b""):
            with self.subTest(n=len(bad)):
                with self.assertRaises(PointEncodingError):
                    p256.decode_raw(bad)

    def test_ecdh_refuses_off_curve_or_identity_verifier_key(self):
        with self.assertRaises(NotOnCurveError):
            p256.ecdh(RFC6979_X, _not_on_curve())
        with self.assertRaises(IdentityPointError):
            p256.ecdh(RFC6979_X, None)


class TestEncodings(unittest.TestCase):
    def test_round_trips(self):
        for d in (1, 2, 3, RFC6979_X, N - 1):
            q = p256.public_key(d)
            with self.subTest(d=d):
                self.assertEqual(p256.decode_raw(p256.encode_raw(q)), q)
                self.assertEqual(
                    p256.decode_uncompressed(p256.encode_uncompressed(q)), q)
                self.assertEqual(
                    p256.decode_compressed(p256.encode_compressed(q)), q)

    def test_rfc6979_key_encodings(self):
        q = (RFC6979_UX, RFC6979_UY)
        raw = p256.encode_raw(q)
        self.assertEqual(len(raw), 64)
        self.assertEqual(p256.encode_uncompressed(q), b"\x04" + raw)
        self.assertEqual(p256.encode_compressed(q), b"\x03" + raw[:32])  # Uy odd

    def test_compressed_parity(self):
        neg = (G[0], P - G[1])
        self.assertNotEqual(p256.encode_compressed(G)[0],
                            p256.encode_compressed(neg)[0])
        self.assertEqual(p256.decode_compressed(p256.encode_compressed(neg)),
                         neg)

    def test_uncompressed_refusals(self):
        good = p256.encode_uncompressed(G)
        with self.assertRaises(IdentityPointError):
            p256.decode_uncompressed(b"\x00")
        for prefix in (0x00, 0x02, 0x03, 0x05, 0x06, 0x07):
            with self.subTest(prefix=prefix):
                with self.assertRaises(PointEncodingError):
                    p256.decode_uncompressed(bytes([prefix]) + good[1:])
        for bad in (good[1:], good + b"\x00", p256.encode_compressed(G)):
            with self.subTest(n=len(bad)):
                with self.assertRaises(PointEncodingError):
                    p256.decode_uncompressed(bad)

    def test_compressed_refusals(self):
        good = p256.encode_compressed(G)
        with self.assertRaises(IdentityPointError):
            p256.decode_compressed(b"\x00")
        for prefix in (0x00, 0x01, 0x04, 0x06, 0x07):
            with self.subTest(prefix=prefix):
                with self.assertRaises(PointEncodingError):
                    p256.decode_compressed(bytes([prefix]) + good[1:])
        for bad in (good[:-1], good + b"\x00", p256.encode_uncompressed(G)):
            with self.subTest(n=len(bad)):
                with self.assertRaises(PointEncodingError):
                    p256.decode_compressed(bad)
        for x in (P, (1 << 256) - 1):
            with self.assertRaises(CoordinateRangeError):
                p256.decode_compressed(b"\x02" + p256.int_to_bytes32(x))

    def test_compressed_x_without_point_refused(self):
        # x = 1 is the smallest x with no point: x^3 - 3x + b is a
        # non-residue mod p (Euler's criterion, computed here without the
        # module's own square root).
        x = 1
        rhs = (x ** 3 - 3 * x + p256.B) % P
        self.assertEqual(pow(rhs, (P - 1) // 2, P), P - 1)
        for prefix in (b"\x02", b"\x03"):
            with self.assertRaises(NotOnCurveError):
                p256.decode_compressed(prefix + p256.int_to_bytes32(x))

    def test_no_any_form_decoder(self):
        # Each wire field has one form; nothing here guesses from the length.
        self.assertFalse(hasattr(p256, "decode_sec1"))
        self.assertFalse(hasattr(p256, "decode_point"))


class TestKeys(unittest.TestCase):
    def test_rfc6979_public_key(self):
        self.assertEqual(p256.public_key(RFC6979_X), (RFC6979_UX, RFC6979_UY))

    def test_private_key_range(self):
        for bad in (0, N, N + 1, -1, True):
            with self.subTest(d=bad):
                with self.assertRaises(ScalarRangeError):
                    p256.public_key(bad)
        for raw in (bytes(32), p256.int_to_bytes32(N), b"\xff" * 32):
            with self.assertRaises(ScalarRangeError):
                p256.private_key_from_bytes(raw)
        with self.assertRaises(P256Error):
            p256.private_key_from_bytes(bytes(33))

    def test_generate_maps_randbelow_onto_1_to_n_minus_1(self):
        # Deterministic: pin both ends of secrets.randbelow(n - 1) + 1.
        for drawn, d_expected in ((0, 1), (N - 2, N - 1), (41, 42)):
            with self.subTest(drawn=drawn):
                with mock.patch.object(p256.secrets, "randbelow",
                                       return_value=drawn) as randbelow:
                    d, q = p256.generate_keypair()
                randbelow.assert_called_once_with(N - 1)
                self.assertEqual(d, d_expected)
                self.assertEqual(q, p256.scalar_mult(d_expected, G))

    def test_int_to_bytes32_refuses_bool(self):
        for bad in (True, False):
            with self.subTest(value=bad):
                with self.assertRaises(P256Error):
                    p256.int_to_bytes32(bad)

    def test_bytes32_to_int_length(self):
        # 33 bytes whose value is in range: refused on length alone.
        with self.assertRaises(P256Error):
            p256.bytes32_to_int(b"\x00" + p256.int_to_bytes32(5))
        with self.assertRaises(P256Error):
            p256.bytes32_to_int(p256.int_to_bytes32(5)[1:])
        self.assertEqual(p256.bytes32_to_int(p256.int_to_bytes32(5)), 5)


class TestEcdsaRfc6979(unittest.TestCase):
    def test_deterministic_vectors(self):
        for msg, k, r, s in RFC6979_SHA256:
            with self.subTest(msg=msg):
                expected = p256.int_to_bytes32(r) + p256.int_to_bytes32(s)
                self.assertEqual(p256.ecdsa_sign(RFC6979_X, msg), expected)
                self.assertEqual(p256.ecdsa_sign(RFC6979_X, msg, k=k), expected)
                self.assertTrue(p256.ecdsa_verify(
                    (RFC6979_UX, RFC6979_UY), msg, expected))

    def test_nonce_generator_yields_rfc_k(self):
        for msg, k, _r, _s in RFC6979_SHA256:
            with self.subTest(msg=msg):
                nonces = p256._rfc6979_nonces(RFC6979_X,
                                              hashlib.sha256(msg).digest())
                self.assertEqual(next(nonces), k)

    def test_nonce_retry_sequence(self):
        # RFC 6979 3.2 step h.3: K = HMAC_K(V || 0x00), V = HMAC_K(V), then
        # the next candidate. Real signatures never reach it.
        nonces = p256._rfc6979_nonces(RFC6979_X,
                                      hashlib.sha256(b"sample").digest())
        self.assertEqual(next(nonces), RFC6979_SHA256[0][1])
        self.assertEqual(
            next(nonces),
            0x8E83DC490BC5FC4D5992BD63CD87F254ADFFCB930F8A8011702A88870F638FDB)
        self.assertEqual(
            next(nonces),
            0x7B8DC9AD8CE159ABCA1B9915FC1470E91D5AD2443B3032557E78F47E180AB702)

    def test_bits2octets_reduces_digest_mod_n(self):
        # An all-0xFF digest is >= n, so bits2octets must reduce it once
        # before it enters the HMAC_DRBG (RFC 6979 2.3.4). Cross-checked
        # against OpenSSL by the package security reviewer.
        self.assertGreaterEqual(int.from_bytes(b"\xff" * 32, "big"), N)
        sig = p256.ecdsa_sign_digest(RFC6979_X, b"\xff" * 32)
        self.assertEqual(sig, bytes.fromhex(
            "1f2adbc54b88764c279f689fc9505959fc9e73e80dc20889a4e0be91865de75b"
            "9d109b65e2fbfc0ae42ba0b2e5f03670cd458cff4882df6783f3d93d607d1755"))
        self.assertTrue(p256.ecdsa_verify_digest((RFC6979_UX, RFC6979_UY),
                                                 b"\xff" * 32, sig))

    def test_sign_does_not_normalise_s(self):
        # RFC 6979's "sample" s is in the high half: a low-s normalisation
        # would break the published vector, and the design requires none.
        sig = p256.ecdsa_sign(RFC6979_X, b"sample")
        s = int.from_bytes(sig[32:], "big")
        self.assertEqual(s, RFC6979_SHA256[0][3])
        self.assertGreater(s, N // 2)

    def test_s_flipped_to_n_minus_s_still_verifies(self):
        q = (RFC6979_UX, RFC6979_UY)
        for msg, _k, r, s in RFC6979_SHA256:
            with self.subTest(msg=msg):
                flipped = p256.int_to_bytes32(r) + p256.int_to_bytes32(N - s)
                self.assertTrue(p256.ecdsa_verify(q, msg, flipped))

    def test_wrong_message_or_key_fails(self):
        q = (RFC6979_UX, RFC6979_UY)
        msg, _k, r, s = RFC6979_SHA256[0]
        sig = p256.int_to_bytes32(r) + p256.int_to_bytes32(s)
        self.assertFalse(p256.ecdsa_verify(q, b"samplf", sig))
        self.assertFalse(p256.ecdsa_verify(p256.public_key(2), msg, sig))

    def test_round_trip(self):
        # Fixed key: derived from a label so the run is repeatable.
        d = int.from_bytes(hashlib.sha256(b"p256 round trip").digest(),
                           "big") % (N - 1) + 1
        q = p256.public_key(d)
        msg = b"radiant provenance round trip"
        sig = p256.ecdsa_sign(d, msg)
        self.assertEqual(len(sig), 64)
        self.assertEqual(sig, p256.ecdsa_sign(d, msg))  # deterministic
        self.assertTrue(p256.ecdsa_verify(q, msg, sig))
        self.assertFalse(p256.ecdsa_verify(q, msg + b"!", sig))

    def test_explicit_k_range(self):
        for bad in (0, N, -1, True):
            with self.subTest(k=bad):
                with self.assertRaises(ScalarRangeError):
                    p256.ecdsa_sign(RFC6979_X, b"sample", k=bad)

    def test_digest_length(self):
        sig = p256.ecdsa_sign(RFC6979_X, b"sample")
        for n in (31, 33):
            with self.subTest(n=n):
                with self.assertRaises(P256Error):
                    p256.ecdsa_sign_digest(RFC6979_X, bytes(n))
                with self.assertRaises(P256Error):
                    p256.ecdsa_verify_digest(G, bytes(n), sig)


class TestEcdsaRanges(unittest.TestCase):
    """r or s = 0 or >= n, the wrong length, and a bad key."""

    def setUp(self):
        self.q = (RFC6979_UX, RFC6979_UY)
        self.msg, _k, self.r, self.s = RFC6979_SHA256[1]

    def _sig(self, r, s):
        return p256.int_to_bytes32(r) + p256.int_to_bytes32(s)

    def test_good(self):
        self.assertTrue(p256.ecdsa_verify(self.q, self.msg,
                                          self._sig(self.r, self.s)))

    def test_r_or_s_zero(self):
        for r, s in ((0, self.s), (self.r, 0), (0, 0)):
            self.assertFalse(p256.ecdsa_verify(self.q, self.msg,
                                               self._sig(r, s)))

    def test_r_or_s_ge_n(self):
        # A residue + n fits 32 bytes only below 2^256 - n (about 2^224),
        # so an unreduced copy of a real r or s mostly cannot be sent raw;
        # the Wycheproof row "r = 5 + n" is the one that can. Here: n itself
        # and the largest 32-byte value, for either half.
        for r, s in ((N, self.s), (self.r, N), ((1 << 256) - 1, self.s),
                     (self.r, (1 << 256) - 1)):
            with self.subTest(r=hex(r)[:10], s=hex(s)[:10]):
                self.assertFalse(p256.ecdsa_verify(self.q, self.msg,
                                                   self._sig(r, s)))

    def test_wrong_length(self):
        sig = self._sig(self.r, self.s)
        for bad in (sig[:-1], sig + b"\x00", b"\x00" + sig, b""):
            with self.subTest(n=len(bad)):
                self.assertFalse(p256.ecdsa_verify(self.q, self.msg, bad))

    def test_length_aliasing(self):
        # Forms that would decode to the right (r, s) under a parser that
        # checked the length with < or > instead of !=.
        sig = self._sig(self.r, self.s)
        # 65 bytes: r || 00 || s (s read as the last 32 bytes still matches).
        self.assertFalse(p256.ecdsa_verify(self.q, self.msg,
                                           sig[:32] + b"\x00" + sig[32:]))
        # 63 bytes: r || s without its leading zero byte. The A.2.5 key
        # signs b"lz205" with s < 2^248 (the first such b"lz<i>" message).
        msg = b"lz205"
        good = p256.ecdsa_sign(RFC6979_X, msg)
        self.assertEqual(good[32], 0)
        self.assertTrue(p256.ecdsa_verify(self.q, msg, good))
        self.assertFalse(p256.ecdsa_verify(self.q, msg,
                                           good[:32] + good[33:]))

    def test_non_bytes_signature_is_false(self):
        sig = self._sig(self.r, self.s)
        self.assertTrue(p256.ecdsa_verify(self.q, self.msg, bytearray(sig)))
        self.assertTrue(p256.ecdsa_verify(self.q, self.msg, memoryview(sig)))
        for bad in (None, sig.hex(), list(sig), (self.r, self.s), 0):
            with self.subTest(kind=type(bad).__name__):
                self.assertFalse(p256.ecdsa_verify(self.q, self.msg, bad))

    def test_no_public_unchecked_signature_decoder(self):
        self.assertFalse(hasattr(p256, "decode_signature"))
        # Both bounds of [1, n-1], for both halves.
        for r, s in ((0, self.s), (N, self.s), (self.r, 0), (self.r, N)):
            with self.subTest(r=hex(r)[:10], s=hex(s)[:10]):
                self.assertIsNone(p256._decode_signature(self._sig(r, s)))
        self.assertEqual(p256._decode_signature(self._sig(1, N - 1)),
                         (1, N - 1))
        self.assertEqual(p256._decode_signature(self._sig(self.r, self.s)),
                         (self.r, self.s))

    def test_bad_key_raises(self):
        sig = self._sig(self.r, self.s)
        with self.assertRaises(IdentityPointError):
            p256.ecdsa_verify(None, self.msg, sig)
        with self.assertRaises(NotOnCurveError):
            p256.ecdsa_verify(_not_on_curve(), self.msg, sig)
        with self.assertRaises(CoordinateRangeError):
            p256.ecdsa_verify((RFC6979_UX + P, RFC6979_UY), self.msg, sig)


class TestEcdsaCavp(unittest.TestCase):
    def test_sigver(self):
        for msg, qx, qy, r, s, ok in CAVP_SIGVER_P256_SHA256:
            with self.subTest(r=r[:16], ok=ok):
                sig = bytes.fromhex(r) + bytes.fromhex(s)
                point = p256.validate_point(_pt(qx, qy))
                self.assertEqual(
                    p256.ecdsa_verify(point, bytes.fromhex(msg), sig), ok)


class TestEcdsaWycheproof(unittest.TestCase):
    def test_subset(self):
        for tc_id, comment, pub, msg, sig, result in \
                WYCHEPROOF_ECDSA_P256_SHA256_P1363:
            with self.subTest(tcId=tc_id, comment=comment):
                q = p256.decode_uncompressed(bytes.fromhex(pub))
                self.assertEqual(
                    p256.ecdsa_verify(q, bytes.fromhex(msg),
                                      bytes.fromhex(sig)),
                    result == "valid")


class TestEcdh(unittest.TestCase):
    def test_cavp_cdh(self):
        for count, qcx, qcy, d, qix, qiy, z in CAVP_CDH_P256:
            with self.subTest(count=count):
                d = int(d, 16)
                self.assertEqual(p256.public_key(d), _pt(qix, qiy))
                self.assertEqual(p256.ecdh(d, _pt(qcx, qcy)),
                                 bytes.fromhex(z))

    def test_symmetric(self):
        da = int.from_bytes(hashlib.sha256(b"p256 ecdh a").digest(), "big")
        db = int.from_bytes(hashlib.sha256(b"p256 ecdh b").digest(), "big")
        da, db = da % (N - 1) + 1, db % (N - 1) + 1
        qa, qb = p256.public_key(da), p256.public_key(db)
        self.assertEqual(p256.ecdh(da, qb), p256.ecdh(db, qa))

    def test_x_only_output(self):
        # ecdh(d, Q) == ecdh(d, -Q): why callers bind the key bytes in the KDF.
        q = p256.public_key(RFC6979_X)
        self.assertEqual(p256.ecdh(7, q), p256.ecdh(7, p256.point_neg(q)))

    def test_invalid_peer_refused(self):
        with self.assertRaises(IdentityPointError):
            p256.ecdh(5, None)
        with self.assertRaises(NotOnCurveError):
            p256.ecdh(5, _not_on_curve())
        with self.assertRaises(CoordinateRangeError):
            p256.ecdh(5, (G[0] + P, G[1]))

    def test_invalid_private_key_refused(self):
        for bad in (0, N, -1):
            with self.subTest(d=bad):
                with self.assertRaises(ScalarRangeError):
                    p256.ecdh(bad, G)

    def test_wycheproof_subset(self):
        for tc_id, comment, pub, priv, shared, result in \
                WYCHEPROOF_ECDH_P256_ECPOINT:
            with self.subTest(tcId=tc_id, comment=comment):
                pub = bytes.fromhex(pub)
                decode = (p256.decode_compressed if len(pub) == 33
                          else p256.decode_uncompressed)
                if result in ("valid", "acceptable"):
                    got = p256.ecdh(int(priv, 16), decode(pub))
                    self.assertEqual(got, bytes.fromhex(shared))
                else:
                    with self.assertRaises(InvalidPointError):
                        p256.ecdh(int(priv, 16), decode(pub))


class TestHkdf(unittest.TestCase):
    def test_rfc5869(self):
        for ikm, salt, info, length, prk, okm in RFC5869_SHA256:
            with self.subTest(length=length):
                ikm_b = bytes.fromhex(ikm)
                salt_b = bytes.fromhex(salt)
                info_b = bytes.fromhex(info)
                self.assertEqual(p256.hkdf_extract(salt_b, ikm_b),
                                 bytes.fromhex(prk))
                self.assertEqual(p256.hkdf_expand(bytes.fromhex(prk), info_b,
                                                  length), bytes.fromhex(okm))
                self.assertEqual(p256.hkdf(ikm_b, salt=salt_b, info=info_b,
                                           length=length),
                                 bytes.fromhex(okm))

    def test_hkdf_salt_and_info_keyword_only(self):
        with self.assertRaises(TypeError):
            p256.hkdf(bytes(22), b"salt", b"info", 42)  # pylint: disable=E1121

    def test_absent_salt_is_zeros(self):
        ikm = bytes(22)
        self.assertEqual(p256.hkdf_extract(None, ikm),
                         p256.hkdf_extract(bytes(32), ikm))
        self.assertEqual(p256.hkdf_extract(b"", ikm),
                         p256.hkdf_extract(bytes(32), ikm))

    def test_absent_info_is_empty(self):
        prk = bytes(range(32))
        self.assertEqual(p256.hkdf_expand(prk, None, 42),
                         p256.hkdf_expand(prk, b"", 42))

    def test_non_bytes_salt_refused(self):
        # An empty str/list/tuple/dict must not become the zero salt.
        for bad in ("", [], (), {}, "salt"):
            with self.subTest(salt=bad):
                with self.assertRaises(TypeError):
                    p256.hkdf_extract(bad, bytes(22))

    def test_limits(self):
        prk = bytes(32)
        self.assertEqual(len(p256.hkdf_expand(prk, b"", 255 * 32)), 255 * 32)
        self.assertEqual(p256.hkdf_expand(prk, b"", 0), b"")
        with self.assertRaises(P256Error):
            p256.hkdf_expand(prk, b"", 255 * 32 + 1)
        with self.assertRaises(P256Error):
            p256.hkdf_expand(bytes(31), b"", 32)


def published_public_keys() -> dict:
    """{compressed public key: name} for every private scalar this file
    publishes (RFC 6979's x, CAVP CDH dIUT, Wycheproof ECDH private keys).
    Registered in tools/ant_provenance_devkeys.py's generator list, so the
    provenance verifier refuses every one of them in competition mode."""
    scalars = [("rfc6979 x", RFC6979_X)]
    scalars += [("cavp cdh %d dIUT" % row[0], int(row[3], 16))
                for row in CAVP_CDH_P256]
    scalars += [("wycheproof ecdh %d" % row[0], int(row[3], 16))
                for row in WYCHEPROOF_ECDH_P256_ECPOINT]
    out = {}
    for name, d in scalars:
        if 1 <= d < N:
            out.setdefault(p256.encode_compressed(p256.public_key(d)), name)
    return out


if __name__ == "__main__":
    unittest.main()
