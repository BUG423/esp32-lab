"""Servo pulse control. Inject a shared I2C bus or use the selected board pins."""
import math
from machine import I2C, Pin
from .PCA9685 import PCA9685


class ServoMotor:
    def __init__(self, scl=25, sda=26, address=0x40, freq=50,
                 min_us=600, max_us=2400, degrees=180, i2c=None):
        if not 24 <= freq <= 1526 or not 0 < min_us < max_us < 1000000 / freq or degrees <= 0:
            raise ValueError("invalid servo timing/angle limits")
        self._owns_bus = i2c is None
        self.i2c = i2c if i2c is not None else I2C(0, scl=Pin(scl), sda=Pin(sda), freq=100000)
        self.pca9685 = PCA9685(self.i2c, address)
        self.pwm = self.pca9685  # compatibility with motor.motor.ServoMotor
        self.pca9685.freq(freq)
        self.freq = freq
        self.period = 1000000 / freq
        self.min_duty = self._us2duty(min_us)
        self.max_duty = self._us2duty(max_us)
        self.degrees = degrees

    def _us2duty(self, us):
        return int(4096 * us / self.period + 0.5)

    def set_angle(self, channel, degrees):
        self.position(channel, degrees=degrees)

    def set_speed(self, channel, speed):
        self.pca9685.duty(channel, int(max(0, min(100, speed)) * 4095 / 100))

    def position(self, index, degrees=None, radians=None, us=None, duty=None):
        if sum(v is not None for v in (degrees, radians, us, duty)) > 1:
            raise ValueError("select one position unit")
        span = self.max_duty - self.min_duty
        if degrees is not None:
            duty = self.min_duty + span * degrees / self.degrees
        elif radians is not None:
            duty = self.min_duty + span * radians / math.radians(self.degrees)
        elif us is not None:
            duty = self._us2duty(us)
        elif duty is None:
            return self.pca9685.duty(index)
        self.pca9685.duty(index, int(max(self.min_duty, min(self.max_duty, duty))))

    def release(self, channel):
        self.pca9685.duty(channel, 0)

    def stop(self, channel):
        self.release(channel)

    def deinit(self):
        for channel in range(16):
            self.release(channel)
        if self._owns_bus:
            self.i2c.deinit()
