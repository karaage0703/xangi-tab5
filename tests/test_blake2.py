"""Cross-check the MicroLink adapter against Python's independent BLAKE2s."""
import ctypes
import hashlib
import shutil
import subprocess
from pathlib import Path

import pytest


@pytest.fixture(scope="module")
def blake_library(tmp_path_factory):
    cc = shutil.which("cc")
    if not cc:
        pytest.skip("C compiler unavailable")
    root = Path(__file__).resolve().parents[1] / "firmware/vendor/blake2"
    tmp = tmp_path_factory.mktemp("blake2")
    helper = tmp / "stream.c"
    helper.write_text('''#include "blake2s.h"
int stream(void *out, size_t outlen, const void *key, size_t keylen, const unsigned char *data, size_t len) {
    blake2s_ctx ctx;
    if (blake2s_init(&ctx, outlen, key, keylen)) return -1;
    for (size_t i = 0; i < len; i += 7) blake2s_update(&ctx, data + i, len - i < 7 ? len - i : 7);
    blake2s_final(&ctx, out);
    return 0;
}
''')
    lib = tmp / "adapter.so"
    subprocess.run([cc, "-shared", "-fPIC", "-std=c11", "-I", str(root),
                    str(root / "blake2s_reference.c"), str(root / "blake2s_compat.c"),
                    str(helper), "-o", str(lib)], check=True)
    library = ctypes.CDLL(str(lib))
    library.blake2s.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p,
                                ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t]
    library.blake2s.restype = ctypes.c_int
    library.stream.argtypes = library.blake2s.argtypes
    library.stream.restype = ctypes.c_int
    return library


@pytest.mark.parametrize("size", [0, 1, 63, 64, 65, 1024])
@pytest.mark.parametrize("key", [b"", b"secret-key"])
@pytest.mark.parametrize("digest_size", [16, 32])
def test_blake2s_against_hashlib(blake_library, size, key, digest_size):
    data = bytes(i % 256 for i in range(size))
    result = ctypes.create_string_buffer(digest_size)
    key_buf = ctypes.create_string_buffer(key) if key else None
    data_buf = ctypes.create_string_buffer(data)
    assert blake_library.blake2s(result, digest_size, key_buf, len(key), data_buf, size) == 0
    assert result.raw == hashlib.blake2s(data, key=key, digest_size=digest_size).digest()
    assert blake_library.stream(result, digest_size, key_buf, len(key), data_buf, size) == 0
    assert result.raw == hashlib.blake2s(data, key=key, digest_size=digest_size).digest()
