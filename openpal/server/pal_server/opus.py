"""Small libopus binding. Optional system library, no ML or codec dependency
on the ESP32 PCM firmware. One encoder/decoder pair belongs to one device.
"""
from __future__ import annotations

import ctypes as c
from ctypes.util import find_library
from functools import lru_cache


@lru_cache(maxsize=1)
def library():
    name = find_library("opus")
    if not name:
        raise RuntimeError("libopus missing; install libopus0 (Debian/Ubuntu)")
    lib = c.CDLL(name)
    lib.opus_decoder_create.argtypes = [c.c_int, c.c_int, c.POINTER(c.c_int)]
    lib.opus_decoder_create.restype = c.c_void_p
    lib.opus_encoder_create.argtypes = [c.c_int, c.c_int, c.c_int, c.POINTER(c.c_int)]
    lib.opus_encoder_create.restype = c.c_void_p
    lib.opus_decode.argtypes = [c.c_void_p, c.c_void_p, c.c_int, c.c_void_p, c.c_int, c.c_int]
    lib.opus_encode.argtypes = [c.c_void_p, c.c_void_p, c.c_int, c.c_void_p, c.c_int]
    lib.opus_decoder_destroy.argtypes = [c.c_void_p]
    lib.opus_encoder_destroy.argtypes = [c.c_void_p]
    return lib


def opus_available() -> bool:
    try:
        library()
        return True
    except (OSError, RuntimeError):
        return False


class OpusCodec:
    def __init__(self, input_rate: int, output_rate: int, frame_ms: int = 60):
        if input_rate not in (8000, 12000, 16000, 24000, 48000) or output_rate not in (
            8000, 12000, 16000, 24000, 48000
        ) or frame_ms not in (20, 40, 60):
            raise ValueError("unsupported Opus sample rate or frame duration")
        self.lib = library()
        self.input_rate = input_rate
        self.output_rate = output_rate
        self.frame_samples = output_rate * frame_ms // 1000
        self.decoder = self.encoder = None
        error = c.c_int()
        self.decoder = self.lib.opus_decoder_create(input_rate, 1, c.byref(error))
        if error.value or not self.decoder:
            raise RuntimeError(f"Opus decoder: {error.value}")
        self.encoder = self.lib.opus_encoder_create(output_rate, 1, 2048, c.byref(error))
        if error.value or not self.encoder:
            self.close()
            raise RuntimeError(f"Opus encoder: {error.value}")

    def decode(self, packet: bytes) -> bytes:
        if not packet or len(packet) > 4096:
            raise ValueError("invalid Opus packet size")
        samples = (c.c_int16 * (self.input_rate * 120 // 1000))()
        size = self.lib.opus_decode(self.decoder, packet, len(packet), samples, len(samples), 0)
        if size < 0:
            raise ValueError(f"invalid Opus packet ({size})")
        return bytes(samples)[:size * 2]

    def encode(self, pcm: bytes) -> bytes:
        if len(pcm) != self.frame_samples * 2:
            raise ValueError("Opus encode needs one complete PCM frame")
        samples = (c.c_int16 * self.frame_samples).from_buffer_copy(pcm)
        packet = (c.c_ubyte * 4096)()
        size = self.lib.opus_encode(self.encoder, samples, self.frame_samples, packet, len(packet))
        if size < 0:
            raise ValueError(f"Opus encode failed ({size})")
        return bytes(packet[:size])

    def close(self):
        if self.decoder:
            self.lib.opus_decoder_destroy(self.decoder)
            self.decoder = None
        if self.encoder:
            self.lib.opus_encoder_destroy(self.encoder)
            self.encoder = None
