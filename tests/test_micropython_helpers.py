import importlib.util
import importlib
from pathlib import Path
import sys
import time
import types
import pytest
ROOT=Path(__file__).resolve().parents[1]/'firmware-expansion-board/overlay/extmod/txd'

class Pin:
    IN=0; OUT=1
    def __init__(self, number, *args): self.number=number; self.level=0
    def value(self, level=None):
        if level is not None: self.level=level
        return self.level

class I2C:
    def __init__(self,*args,**kwargs): self.options=kwargs; self.memory=bytearray(256); self.closed=False
    def writeto_mem(self,address,register,data): self.memory[register:register+len(data)]=data
    def readfrom_mem(self,address,register,size): return bytes(self.memory[register:register+size])
    def writeto(self,*args): pass
    def deinit(self): self.closed=True

class ADC:
    ATTN_11DB=3
    def __init__(self,pin): self.pin=pin; self.raw=3500
    def atten(self,value): pass
    def read(self): return self.raw

@pytest.fixture
def machine(monkeypatch):
    module=types.ModuleType('machine');module.Pin=Pin;module.I2C=I2C;module.ADC=ADC
    module.time_pulse_us=lambda *args: -2
    monkeypatch.setitem(sys.modules,'machine',module)
    monkeypatch.setattr(time,'sleep_us',lambda us: None,raising=False)
    package=types.ModuleType('test_motor');package.__path__=[str(ROOT/'motor')]
    monkeypatch.setitem(sys.modules,'test_motor',package)
    for key in ('test_motor.PCA9685','test_motor.servor'):
        monkeypatch.delitem(sys.modules,key,raising=False)
    return module

def load(name, path):
    spec=importlib.util.spec_from_file_location(name,ROOT/path)
    module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module);return module


def test_pca9685_frequency_and_full_on_off(machine):
    cls=importlib.import_module('test_motor.PCA9685').PCA9685
    bus=I2C();pwm=cls(bus);pwm.freq(50)
    assert bus.memory[0xfe]==121
    assert pwm.freq()==pytest.approx(50.0288,rel=1e-5)
    pwm.duty(0,4095);assert pwm.pwm(0)==(4096,0) and pwm.duty(0)==4095
    pwm.duty(0,0);assert pwm.pwm(0)==(0,4096) and pwm.duty(0)==0
    with pytest.raises(ValueError): pwm.pwm(16,0,0)
    with pytest.raises(ValueError): pwm.freq(1)


def test_servo_uses_requested_pins_and_preserves_shared_bus(machine):
    cls=importlib.import_module('test_motor.servor').ServoMotor
    own=cls(scl=22,sda=21)
    assert own.i2c.options['scl'].number==22 and own.i2c.options['sda'].number==21
    own.position(0,degrees=90)
    assert own.position(0)==307
    own.position(0,degrees=1000);assert own.position(0)==own.max_duty
    with pytest.raises(ValueError): own.position(0,degrees=90,us=1000)
    shared=I2C();servo=cls(i2c=shared);servo.deinit();assert not shared.closed
    own.deinit();assert own.i2c.closed


def test_soil_distinct_inputs_gpio_zero_and_calibration(machine):
    cls=load('soil','SoilMoistureSensor/SoilMoistureSensor.py').SoilMoistureSensor
    with pytest.raises(ValueError): cls(pin=35,p_in=35)
    sensor=cls(pin=0,p_in=4,dry=4000,wet=2000)
    assert sensor.pin.pin.number==0
    sensor.pin.raw=3000;assert sensor.moisture_percent()==50
    sensor.pin.raw=5000;assert sensor.moisture_percent()==0
    sensor.pin.raw=1000;assert sensor.moisture_percent()==100
    assert sensor.read_digital()==0


def test_ultrasonic_timeout_is_not_a_distance(machine):
    cls=load('ultra','Ultrasonic/Ultrasonic.py').Ultrasonic
    sensor=cls(5,4)
    with pytest.raises(OSError): sensor.distance()
    with pytest.raises(ValueError): cls(4,4)
