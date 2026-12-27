"""Agent pet atlas reader. Keep device-specific packing separate from selection."""
import subprocess
import sys
from array import array
from urllib.parse import quote, urlsplit
from urllib.request import Request, build_opener

from bridge import NoRedirect

ROWS = (0, 6, 8, 3)  # idle, listening, thinking, speaking
LIMIT = 16 * 1024 * 1024


def pet_atlas(client, agent_id):
    path = "/api/agents/" + quote(agent_id, safe="") + "/pet"
    meta = client.get_json(path)
    if meta.get("enabled") is False or meta.get("status") != "ready":
        return None
    url = meta.get("imageUrl")
    if not isinstance(url, str) or not url.startswith(path + "/image"):
        raise ValueError("invalid pet URL")
    target = urlsplit(url)
    if target.scheme or target.netloc or target.fragment or target.path != path + "/image":
        raise ValueError("unexpected pet image location")
    headers = {"Accept": "image/webp"}
    if client.token:
        headers["Authorization"] = "Bearer " + client.token
    request = Request(client.base_url + url, headers=headers)
    with build_opener(NoRedirect).open(request, timeout=5) as response:
        data = response.read(LIMIT + 1)
    if len(data) > LIMIT:
        raise ValueError("pet image exceeds 16 MiB")
    return data


def decode_atlas(data):
    if data[:4] != b"RIFF" or data[8:12] != b"WEBP":
        raise ValueError("expected WebP")
    # Restrict decoding to a single WebP frame on stdin. No network or files.
    result = subprocess.run([
        "ffmpeg", "-v", "error", "-protocol_whitelist", "pipe", "-f", "webp_pipe",
        "-max_pixels", str(1536 * 1872), "-i", "pipe:0", "-frames:v", "1",
        "-vf", "crop=1536:1872", "-pix_fmt", "rgba", "-f", "rawvideo", "pipe:1",
    ], input=data, capture_output=True, timeout=8, check=True)
    if len(result.stdout) != 1536 * 1872 * 4:
        raise ValueError("invalid pet size")
    return result.stdout


def pack_rows(rgba):
    """Downsample each 192x208 cell separately, with a 96px square output."""
    if len(rgba) != 1536 * 1872 * 4:
        raise ValueError("invalid atlas")
    rows = []
    for row in ROWS:
        frames = []
        for col in range(8):
            frame = array("H", [0xc6fa]) * (96 * 96)
            visible = False
            for y in range(96):
                start = ((208 * row + y * 208 // 96) * 1536 + col * 192) * 4
                for x in range(88):
                    i = start + x * 192 // 88 * 4
                    r, g, b, a = rgba[i:i + 4]
                    if a <= 5:
                        continue
                    visible = True
                    r = (r * a + 193 * (255 - a)) // 255
                    g = (g * a + 223 * (255 - a)) // 255
                    b = (b * a + 212 * (255 - a)) // 255
                    frame[y * 96 + x + 4] = (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3)
            if visible:
                if sys.byteorder == "big":
                    frame.byteswap()
                frames.append(frame.tobytes().hex())
        if not frames:
            raise ValueError("missing pet animation")
        rows.append(frames)
    return rows


def selected_pet(client, agent_id):
    try:
        data = pet_atlas(client, agent_id)
        return pack_rows(decode_atlas(data)) if data else None
    except (OSError, ValueError, TypeError, AttributeError, subprocess.SubprocessError):
        return None
