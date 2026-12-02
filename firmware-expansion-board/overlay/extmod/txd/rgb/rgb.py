import machine,neopixel
import time

class RGB:
    def __init__(self, pin = 14):
        self.n = 1
        self.p = pin
        self.np = neopixel.NeoPixel(machine.Pin(self.p),self.n)
    
    def set_color(self, r, g, b):
        self.np[0] = (r, g, b)
        self.np.write()
    
    def fade_in_out(self, color, wait):
        colors = {'red': (1,0,0), 'green': (0,1,0), 'blue': (0,0,1),
                  'purple': (1,0,1), 'yellow': (1,1,0), 'teal': (0,1,1), 'white': (1,1,1)}
        if color not in colors or wait < 0:
            raise ValueError("invalid color or delay")
        for level in list(range(0, 256, 8)) + list(range(255, -1, -8)) + [0]:
            self.set_color(*(level * channel for channel in colors[color]))
            time.sleep_ms(wait)
