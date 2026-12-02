# Copyright (c) 2016 Adafruit Industries
# Author: Tony DiCola
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
# THE SOFTWARE.
"""PCA9685 driver using MicroPython's machine.I2C interface (25 MHz oscillator)."""
import time
import struct


def software_reset(i2c):
    i2c.writeto(0x00, b"\x06")


class PCA9685:
    def __init__(self, i2c, address=0x40):
        self.i2c = i2c
        self.address = address
        self.reset()

    def _write(self, register, value):
        self.i2c.writeto_mem(self.address, register, bytes((value,)))

    def _read(self, register):
        return self.i2c.readfrom_mem(self.address, register, 1)[0]

    def reset(self):
        self._write(0x00, 0x20)  # auto-increment; oscillator running
        self._write(0x01, 0x04)  # totem-pole outputs

    def freq(self, hz=None):
        if hz is None:
            return 25000000 / (4096 * (self._read(0xFE) + 1))
        if not 24 <= hz <= 1526:
            raise ValueError("frequency must be 24..1526 Hz")
        prescale = max(3, min(255, int(25000000 / (4096 * hz) + 0.5) - 1))
        old = self._read(0x00)
        self._write(0x00, (old & 0x7F) | 0x10)
        self._write(0xFE, prescale)
        self._write(0x00, old & ~0x10)
        time.sleep_us(500)
        self._write(0x00, (old & ~0x10) | 0xA0)

    def pwm(self, channel, on=None, off=None):
        if not 0 <= channel < 16:
            raise ValueError("channel must be 0..15")
        register = 0x06 + channel * 4
        if on is None and off is None:
            return struct.unpack("<HH", self.i2c.readfrom_mem(self.address, register, 4))
        if on is None or off is None or not 0 <= on <= 4096 or not 0 <= off <= 4096:
            raise ValueError("PWM counters must be 0..4096")
        self.i2c.writeto_mem(self.address, register, struct.pack("<HH", on, off))

    def duty(self, channel, value=None, invert=False):
        if value is None:
            on, off = self.pwm(channel)
            value = 4095 if on & 4096 else (0 if off & 4096 else (off - on) & 4095)
            return 4095 - value if invert else value
        if not 0 <= value <= 4095:
            raise ValueError("duty must be 0..4095")
        value = 4095 - value if invert else value
        self.pwm(channel, 4096 if value == 4095 else 0, 4096 if value == 0 else (0 if value == 4095 else int(value)))

    def set_pwm_freq(self, hz):
        self.freq(hz)

    def set_pwm(self, channel, on, off):
        self.pwm(channel, on, off)

    def set_all_pwm(self, on, off):
        for channel in range(16):
            self.pwm(channel, on, off)
