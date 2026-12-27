"""Read a selected xangi-avatar character and produce a small RGB565 image."""

import binascii
import struct
import zlib
from urllib.parse import urlencode
from urllib.request import Request, build_opener

from bridge import NoRedirect

PREFIX = "/api/extensions/xangi-avatar/service"
IMAGE_SIZE = 96


def png_rgb565(data):
    if len(data) > 8 * 1024 * 1024 or not data.startswith(b"\x89PNG\r\n\x1a\n"):
        raise ValueError("PNG image required")
    position, dimensions, compressed, palette, transparency = 8, None, bytearray(), b"", b""
    ended = False
    while position + 12 <= len(data):
        length = struct.unpack_from("!I", data, position)[0]
        end = position + 12 + length
        if end > len(data):
            raise ValueError("Truncated PNG")
        kind = data[position + 4:position + 8]
        body = data[position + 8:position + 8 + length]
        crc = struct.unpack_from("!I", data, position + 8 + length)[0]
        if binascii.crc32(kind + body) & 0xffffffff != crc:
            raise ValueError("Invalid PNG checksum")
        if kind == b"IHDR":
            if dimensions is not None or length != 13 or position != 8:
                raise ValueError("Invalid PNG header")
            width, height, depth, colour, compression, filtering, interlace = struct.unpack("!IIBBBBB", body)
            if not 1 <= width <= 2048 or not 1 <= height <= 2048 or depth != 8 or colour not in (0, 2, 3, 4, 6) or compression or filtering or interlace:
                raise ValueError("Unsupported PNG format")
            dimensions = width, height, colour
        elif kind == b"PLTE":
            palette = body
        elif kind == b"tRNS":
            transparency = body
        elif kind == b"IDAT":
            compressed.extend(body)
        elif kind == b"IEND":
            ended = True
            break
        elif kind and not kind[0] & 32:
            raise ValueError("Unsupported PNG critical chunk")
        position = end
    if not ended or not dimensions or not compressed:
        raise ValueError("Incomplete PNG")
    width, height, colour = dimensions
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[colour]
    stride = width * channels
    expected = (stride + 1) * height
    decompressor = zlib.decompressobj()
    raw = decompressor.decompress(bytes(compressed), expected + 1)
    if len(raw) != expected or not decompressor.eof or decompressor.unused_data:
        raise ValueError("Invalid PNG data size")
    if colour == 3 and (not palette or len(palette) % 3 or len(palette) > 768):
        raise ValueError("Invalid PNG palette")
    if transparency and colour in (0, 2):
        raise ValueError("Unsupported PNG transparency")
    rows, previous = [], bytearray(stride)
    for y in range(height):
        offset = y * (stride + 1)
        mode, scan = raw[offset], bytearray(raw[offset + 1:offset + 1 + stride])
        if mode > 4:
            raise ValueError("Invalid PNG filter")
        for i in range(stride):
            left = scan[i - channels] if i >= channels else 0
            above = previous[i]
            upper_left = previous[i - channels] if i >= channels else 0
            if mode == 1:
                value = left
            elif mode == 2:
                value = above
            elif mode == 3:
                value = (left + above) // 2
            elif mode == 4:
                prediction = left + above - upper_left
                distances = (abs(prediction - left), abs(prediction - above), abs(prediction - upper_left))
                value = (left, above, upper_left)[distances.index(min(distances))]
            else:
                value = 0
            scan[i] = (scan[i] + value) & 255
        rows.append(scan)
        previous = scan
    # Fit portrait and landscape art into the fixed square without stretching.
    longest = max(width, height)
    w = max(1, round(width * IMAGE_SIZE / longest))
    h = max(1, round(height * IMAGE_SIZE / longest))
    left, top = (IMAGE_SIZE - w) // 2, (IMAGE_SIZE - h) // 2
    background = (246 >> 3) << 11 | (245 >> 2) << 5 | (244 >> 3)
    output = bytearray(struct.pack("<H", background) * IMAGE_SIZE**2)
    for y in range(h):
        row = rows[y * height // h]
        for x in range(w):
            pos = (x * width // w) * channels
            values = row[pos:pos + channels]
            if colour == 6:
                r, g, b, alpha = values
            elif colour == 2:
                r, g, b = values
                alpha = 255
            elif colour == 4:
                r = g = b = values[0]
                alpha = values[1]
            elif colour == 3:
                index = values[0]
                if index * 3 + 3 > len(palette):
                    raise ValueError("PNG palette index out of range")
                r, g, b = palette[index * 3:index * 3 + 3]
                alpha = transparency[index] if index < len(transparency) else 255
            else:
                r = g = b = values[0]
                alpha = 255
            r = (r * alpha + 246 * (255 - alpha)) // 255
            g = (g * alpha + 245 * (255 - alpha)) // 255
            b = (b * alpha + 244 * (255 - alpha)) // 255
            offset = ((top + y) * IMAGE_SIZE + left + x) * 2
            struct.pack_into("<H", output, offset, (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3))
    return output.hex()


def agent_choices(client):
    data = client.get_json(PREFIX + "/api/avatar/config")
    configured = {c.get("agentId") for c in data.get("characterSettings", {}).get("customCharacters", [])}
    agents = [{"id": a["id"], "name": str(a.get("name") or a["id"])[:80]}
              for a in data["agents"] if isinstance(a.get("id"), str) and 0 < len(a["id"].encode()) <= 96]
    return sorted(agents, key=lambda a: (a["id"] not in configured, a["name"].casefold()))[:96]


def generic_face():
    # RGB565, same little-endian layout as the pet frames.
    return "".join("c51a" if (18 <= x < 78 and 24 <= y < 72 and
                   not ((27 <= x < 37 or 59 <= x < 69) and 36 <= y < 48)
                   and not (38 <= x < 58 and 56 <= y < 60)) else "9def"
                   for y in range(96) for x in range(96))


def selected_avatar(client, *, animate=False, agent_id=None):
    data = client.get_json(PREFIX + "/api/avatar/config")
    settings = data.get("characterSettings", {})
    selected = settings.get("selectedCharacter")
    character = next((c for c in settings.get("customCharacters", []) if c.get("id") == selected), None)
    if agent_id is not None:
        if not isinstance(agent_id, str) or not any(a.get("id") == agent_id for a in data.get("agents", [])):
            raise ValueError("Unknown agent")
        if not character or character.get("agentId") != agent_id:
            character = next((c for c in settings.get("customCharacters", []) if c.get("agentId") == agent_id),
                             {"agentId": agent_id, "stt": "whisper", "generic": True})
    if not character or not character.get("agentId"):
        raise ValueError("xangi-avatarでキャラクターとAgentを設定してください")
    agent_id = character["agentId"]
    agent = next((a for a in data.get("agents", []) if a.get("id") == agent_id), {})
    name = str(agent.get("name") or "xangi")[:80]
    headers = {"Accept": "image/png"}
    if client.token:
        headers["Authorization"] = "Bearer " + client.token
    def fetch_image(path):
        query = urlencode({"agentId": agent_id, "path": path})
        with build_opener(NoRedirect).open(Request(client.base_url + PREFIX + "/api/avatar/workspace-image?" + query, headers=headers), timeout=30) as response:
            return png_rgb565(response.read(8 * 1024 * 1024 + 1))
    frames = None
    if animate:
        from pets import selected_pet

        frames = selected_pet(client, agent_id)
    if frames:
        closed, opened = frames[0][0], frames[3][0]
        mouth_available = True
    elif character.get("generic"):
        closed = opened = generic_face()
        mouth_available = False
    else:
        closed = fetch_image(character.get("imageClosed") or "./assets/xangi-avatar/closed.png")
        try:
            opened = fetch_image(character.get("imageOpen") or "./assets/xangi-avatar/open.png")
            mouth_available = True
        except Exception:
            opened = closed
            mouth_available = False
    language = str(character.get("language") or "ja-JP")[:20]
    stt = str(character.get("stt") or "browser")[:20]
    tts = str(character.get("tts") or "browser")[:20]
    speaker = character.get("speaker", 1)
    if not isinstance(speaker, int) or isinstance(speaker, bool) or not 0 <= speaker <= 1000000:
        speaker = 1
    return {"pet": frames, "name": name, "agentId": agent_id, "language": language,
            "stt": stt, "tts": tts, "speaker": speaker, "pixels": closed,
            "mouthPixels": opened, "mouthAvailable": mouth_available}
