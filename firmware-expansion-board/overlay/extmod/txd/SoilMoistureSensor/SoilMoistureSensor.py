"""Separate analog and digital soil inputs; calibrate against your own sensor."""
from machine import Pin, ADC


class SoilMoistureSensor:
    def __init__(self, pin=35, p_in=None, dry=4100, wet=3100):
        if pin is not None and pin == p_in:
            raise ValueError("analog and digital inputs need distinct pins")
        if dry == wet:
            raise ValueError("wet and dry readings must differ")
        self.pin = ADC(Pin(pin)) if pin is not None else None
        if self.pin is not None:
            self.pin.atten(ADC.ATTN_11DB)
        self.p_in = Pin(p_in, Pin.IN) if p_in is not None else None
        self.dry, self.wet = dry, wet

    def read_analog(self):
        if self.pin is None:
            raise ValueError("analog pin not configured")
        return self.pin.read()

    def read_digital(self):
        if self.p_in is None:
            raise ValueError("digital pin not configured")
        return self.p_in.value()

    def moisture_percent(self):
        return max(0, min(100, (self.dry - self.read_analog()) * 100 / (self.dry - self.wet)))

    # Preserve historic method behavior; new code should use the explicit names.
    def getMoisAo(self):
        return self.read_digital()

    def getMoisDo(self):
        return self.read_analog()
