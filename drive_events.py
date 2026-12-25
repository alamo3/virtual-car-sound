"""What the driver and car are doing: launch, regen, reverse, gears, cruising. No audio imports
(fx.py has the sounds), so the native mode can start without them."""
from __future__ import annotations

# --- detection settings -------------------------------------------------------------------
# Sign conventions on the battery-module block: confirm with a short drive (the window title
# shows both live). Usual Hyundai convention: current < 0 while regenerating.
REGEN_CURRENT_SIGN = -1.0      # multiply current by this: positive = regenerating
REGEN_FULL_A = 80.0            # regen current that gives the full regen sound
REVERSE_RPM_SIGN = -1.0        # multiply motor rpm by this: positive = reversing
REVERSE_MIN_RPM = 60.0
LAUNCH_PEDAL_RATE = 2.0        # pedal travel per second (0..1 per s) that counts as a stab
LAUNCH_MIN_PEDAL = 0.65
LAUNCH_MAX_KMH = 50.0
LAUNCH_COOLDOWN_SEC = 4.0
POWER_ON_AFTER_STALE_SEC = 5.0
# Virtual gears: upshift speeds (km/h). Pitch climbs GEAR_PITCH_DEPTH through each gear and
# drops back on the upshift, with a brief torque-cut duck and a thump.
GEAR_SHIFT_KMH = (30.0, 60.0, 90.0, 120.0)   # 1->2 at 30, 2->3 at 60 (as drivetrain.py)
GEAR_HYSTERESIS_KMH = 2.5
GEAR_PITCH_DEPTH = 0.08        # 8 % (~1.3 semitones) climb per gear
SHIFT_DUCK, SHIFT_DUCK_SEC = 0.55, 0.13
REVERSE_DUCK = 0.2
# Cruising: speed has stayed within CRUISE_BAND_KMH for CRUISE_WINDOW_SEC -> the voice
# eases down to CRUISE_GAIN, and comes straight back when speed moves or on a quick press.
CRUISE_BAND_KMH = 10.0
CRUISE_WINDOW_SEC = 4.0
CRUISE_GAIN = 0.5              # -6 dB
CRUISE_FADE_DOWN_SEC, CRUISE_FADE_UP_SEC = 1.5, 0.3


class DriveEvents:
    """Turns pedal/speed/car readings into effect levels and one-shot triggers."""

    def __init__(self):
        self.regen = 0.0
        self.reverse = False
        self.gear = 1
        self.pitch_mul = 1.0
        self.duck = 1.0
        self._prev_pedal = None
        self._pedal_rate = 0.0
        self._cooldown = 0.0
        self._duck_t = 0.0
        self._stale_for = 1e9          # so the first fresh data counts as a power-on
        self.cruising = False
        self.cruise_gain = 1.0
        self._speeds = []              # (time, speed) over the cruise window
        self._t = 0.0

    def step(self, dt, speed, pedal, fresh, *, current=None, signed_rpm=None, data_age=1e9,
             reverse_test=False, virtual_gears=False, regen_fade=0.35):
        """Advance one tick; returns a list of triggers: 'launch', 'up', 'down', 'power_on'."""
        triggers = []

        # power-on: first fresh data, or fresh again after a long silence
        if fresh:
            if self._stale_for >= POWER_ON_AFTER_STALE_SEC:
                triggers.append("power_on")
            self._stale_for = 0.0
        else:
            self._stale_for += dt

        live = data_age < 1.5
        # regen: battery current when we have it, else "off the pedal while moving"
        if current is not None and live:
            target = min(1.0, max(0.0, REGEN_CURRENT_SIGN * current / REGEN_FULL_A))
        else:
            off = max(0.0, 1.0 - pedal / regen_fade) if regen_fade > 0 else 0.0
            target = off * min(1.0, max(0.0, (speed - 3.0) / 25.0))
        self.regen += (target - self.regen) * min(1.0, dt / 0.3)

        # reverse: negative motor rpm (car) or the test switch (desk)
        if signed_rpm is not None and live:
            rev = REVERSE_RPM_SIGN * signed_rpm
            if rev > REVERSE_MIN_RPM:
                self.reverse = True
            elif rev < REVERSE_MIN_RPM / 2:
                self.reverse = False
        else:
            self.reverse = bool(reverse_test)

        # launch: a fast, deep pedal stab from low speed
        if self._prev_pedal is not None and dt > 0:
            rate = (pedal - self._prev_pedal) / dt
            self._pedal_rate += (rate - self._pedal_rate) * min(1.0, dt / 0.08)
        self._prev_pedal = pedal
        self._cooldown = max(0.0, self._cooldown - dt)
        if (self._pedal_rate > LAUNCH_PEDAL_RATE and pedal > LAUNCH_MIN_PEDAL
                and speed < LAUNCH_MAX_KMH and self._cooldown == 0.0 and not self.reverse):
            triggers.append("launch")
            self._cooldown = LAUNCH_COOLDOWN_SEC

        # virtual gears
        if virtual_gears and not self.reverse:
            up_at = GEAR_SHIFT_KMH[self.gear - 1] if self.gear <= len(GEAR_SHIFT_KMH) else 1e9
            down_at = (GEAR_SHIFT_KMH[self.gear - 2] - GEAR_HYSTERESIS_KMH
                       if self.gear > 1 else -1.0)
            if speed > up_at:
                self.gear += 1
                triggers.append("up")
                self._duck_t = SHIFT_DUCK_SEC
            elif speed < down_at:
                self.gear -= 1
                triggers.append("down")
            lo = GEAR_SHIFT_KMH[self.gear - 2] if self.gear > 1 else 0.0
            hi = GEAR_SHIFT_KMH[self.gear - 1] if self.gear <= len(GEAR_SHIFT_KMH) else lo + 40
            frac = min(1.0, max(0.0, (speed - lo) / (hi - lo)))
            self.pitch_mul = 1.0 - GEAR_PITCH_DEPTH + GEAR_PITCH_DEPTH * frac
        else:
            self.gear, self.pitch_mul = 1, 1.0

        # cruising: speed held within the band for the whole window
        self._t += dt
        self._speeds.append((self._t, speed))
        while self._speeds and self._t - self._speeds[0][0] > CRUISE_WINDOW_SEC:
            self._speeds.pop(0)
        window_full = self._t - self._speeds[0][0] >= CRUISE_WINDOW_SEC - 0.05
        spread = max(v for _, v in self._speeds) - min(v for _, v in self._speeds)
        tip_in = self._pedal_rate > LAUNCH_PEDAL_RATE * 0.5
        if tip_in:
            self._speeds = [(self._t, speed)]          # restart the window
        self.cruising = window_full and spread < CRUISE_BAND_KMH and speed > 1.0 and not tip_in
        target = CRUISE_GAIN if self.cruising else 1.0
        tau = CRUISE_FADE_DOWN_SEC if target < self.cruise_gain else CRUISE_FADE_UP_SEC
        self.cruise_gain += (target - self.cruise_gain) * min(1.0, dt / tau)

        self._duck_t = max(0.0, self._duck_t - dt)
        self.duck = (REVERSE_DUCK if self.reverse else 1.0) * \
            (SHIFT_DUCK if self._duck_t > 0 else 1.0)
        return triggers
