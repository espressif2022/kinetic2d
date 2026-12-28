"""Fixed-length 2D hair chains for a screen-space art mesh."""

from dataclasses import dataclass
import math
import operator
from typing import Sequence

import numpy as np


@dataclass(frozen=True)
class HairChainSpec:
    """One lock, with a stiffness from 0 (loose) to 1 (firm).

    Supply an optional centerline sampled in root-relative screen pixels, starting
    at (0, 0). Its segment lengths take precedence over ``length_px``. Without a
    centerline, the resting chain is straight down and its arc length is
    ``length_px``. Omit ``phase_rad`` to use a phase drawn from the simulation seed.
    """

    length_px: float
    phase_rad: float | None = None
    stiffness: float = 0.5
    rest_xy: Sequence[Sequence[float]] | np.ndarray | None = None


class HairSimulation:
    """Advance a group of independent locks with a shared head pose each frame.

    Step with stable lock ordering. Inputs and returned offsets use screen
    pixels, with Y down. Add the offsets to the corresponding current art mesh
    samples. Each chain has five or six samples, including the pinned root.
    """

    def __init__(
        self,
        specs: Sequence[HairChainSpec],
        samples: int = 6,
        *,
        seed: int = 0,
        air_strength: float = 1.0,
    ) -> None:
        samples = operator.index(samples)
        if samples not in (5, 6):
            raise ValueError("samples must be 5 or 6")
        if not math.isfinite(air_strength) or air_strength < 0:
            raise ValueError("air_strength must be finite and nonnegative")

        specs = tuple(specs)
        self._samples = samples
        self._num_chains = len(specs)
        self._air_strength = air_strength
        phase = np.random.default_rng(seed).uniform(0, math.tau, len(specs))
        rest = np.empty((len(specs), samples, 2))
        stiffness = np.empty((len(specs), 1))
        for index, spec in enumerate(specs):
            if not math.isfinite(spec.length_px) or spec.length_px <= 0:
                raise ValueError("length_px must be positive and finite")
            if not 0 <= spec.stiffness <= 1:
                raise ValueError("stiffness must be between 0 and 1")
            stiffness[index] = spec.stiffness
            if spec.phase_rad is not None:
                if not math.isfinite(spec.phase_rad):
                    raise ValueError("phase_rad must be finite")
                phase[index] = spec.phase_rad % math.tau
            if spec.rest_xy is None:
                rest[index, :, 0] = 0
                rest[index, :, 1] = np.linspace(0, spec.length_px, samples)
            else:
                points = np.asarray(spec.rest_xy, dtype=float)
                if (
                    points.shape != (samples, 2)
                    or not np.isfinite(points).all()
                    or np.any(points[0] != 0)
                ):
                    raise ValueError(f"rest_xy must contain {samples} finite points starting at (0, 0)")
                rest[index] = points

        self._rest_vectors = np.diff(rest, axis=1)
        links = np.linalg.norm(self._rest_vectors, axis=2)
        if np.any(links < 1e-4) or not np.isfinite(links).all():
            raise ValueError("rest positions must have finite, nonzero links")
        arc_length = links.sum(axis=1, keepdims=True)
        along = (np.cumsum(links, axis=1) - links / 2) / arc_length
        self._rest_tangent_x = self._rest_vectors[:, :, 1] / links
        self._rest_tangent_y = -self._rest_vectors[:, :, 0] / links
        bend = along**0.8
        self._bend_per_px = bend / (bend * links).sum(axis=1, keepdims=True)
        response = (arc_length / 72.0) ** 0.25 * (1.10 - 0.20 * stiffness)
        self._motion_gain = response * (0.96 + 0.08 * np.cos(phase[:, None]))
        self._angle_limit = 16.9 * self._motion_gain * self._bend_per_px
        self._angle_limit = np.minimum(self._angle_limit, 0.5)
        frequency = (10.7 + 4.3 * stiffness) * (1 - 0.37 * along)
        self._spring = frequency**2
        self._damping = (1.43 + 0.30 * stiffness) * frequency
        self._air_phase = phase[:, None] - 0.92 * along
        self._air_frequency = math.tau * (0.47 + 0.058 * np.sin(phase[:, None]))
        self._breath_phase = 0.54 * phase[:, None] + 0.37 - 0.45 * along
        self._angle = np.zeros_like(links)
        self._spin = np.zeros_like(links)
        self._root_velocity = np.zeros((len(specs), 2))
        self._root_acceleration = np.zeros_like(self._root_velocity)
        self.reset()

    def reset(self) -> None:
        """Clear the motion and air phase clock before the next camera shot."""
        self._root_velocity.fill(0)
        self._root_acceleration.fill(0)
        self._angle.fill(0)
        self._spin.fill(0)
        self._previous_roots = None
        self._previous_yaw = 0.0
        self._previous_tilt = 0.0
        self._yaw_rate = 0.0
        self._tilt_rate = 0.0
        self._elapsed = 0.0

    def step(
        self,
        roots_xy: Sequence[Sequence[float]] | np.ndarray,
        yaw_deg: float,
        tilt_deg: float,
        dt: float = 1 / 30,
        *,
        cut: bool = False,
    ) -> np.ndarray:
        """Return offsets of shape ``(chains, samples, 2)`` for this frame.

        Pass head yaw and clockwise screen roll in degrees, and ``dt`` in
        seconds. Yaw can wrap at ±180°. The first step, a frame with ``cut=True``,
        or a gap over 150 ms records the new pose and returns zero offsets.
        """
        roots = np.asarray(roots_xy, dtype=float)
        if roots.shape != (self._num_chains, 2) or not np.isfinite(roots).all():
            raise ValueError(f"roots_xy must have shape ({self._num_chains}, 2) and finite values")
        if not all(map(math.isfinite, (yaw_deg, tilt_deg, dt))) or dt <= 0:
            raise ValueError("yaw, tilt and dt must be finite, and dt must be positive")
        yaw = math.radians(math.remainder(yaw_deg, 360))
        tilt = math.radians(math.remainder(tilt_deg, 360))
        offsets = np.zeros((self._num_chains, self._samples, 2))
        if cut or dt > 0.15:
            self.reset()
        if self._previous_roots is None:
            self._previous_roots = roots.copy()
            self._previous_yaw = yaw
            self._previous_tilt = tilt
            return offsets

        velocity_mix = -math.expm1(-dt / 0.063)
        accel_mix = -math.expm1(-dt / 0.070)
        root_speed = np.clip((roots - self._previous_roots) / dt, -480, 480)
        velocity_change = (root_speed - self._root_velocity) * velocity_mix
        self._root_velocity += velocity_change
        root_accel = np.clip(velocity_change / dt, -1400, 1400)
        self._root_acceleration += accel_mix * (root_accel - self._root_acceleration)
        yaw_rate = math.remainder(yaw - self._previous_yaw, math.tau) / dt
        tilt_rate = math.remainder(tilt - self._previous_tilt, math.tau) / dt
        self._yaw_rate += velocity_mix * (np.clip(yaw_rate, -15, 15) - self._yaw_rate)
        self._tilt_rate += velocity_mix * (np.clip(tilt_rate, -9, 9) - self._tilt_rate)
        self._previous_roots = roots.copy()
        self._previous_yaw = yaw
        self._previous_tilt = tilt

        # Air drag and root acceleration pull against travel. A rolled head
        # also lets the free length settle towards screen down.
        vx = self._root_velocity[:, :1]
        ax = self._root_acceleration[:, :1]
        ay = self._root_acceleration[:, 1:]
        horizontal = -0.043 * vx - 0.008 * ax - 5.5 * self._yaw_rate + 5.2 * self._tilt_rate
        horizontal += 8 * math.tanh(tilt / 0.70)
        horizontal = 14.5 * np.tanh(horizontal / 14.5)
        vertical = -5.0 * np.tanh(ay / 620)
        gravity = 25.0 * (1 - 0.48 * np.tanh(ay / 700))
        inertial_bend = self._rest_tangent_x * horizontal + self._rest_tangent_y * vertical

        substeps = math.ceil(dt * 120)
        sub_dt = dt / substeps
        for _ in range(substeps):
            self._elapsed += sub_dt
            wind = 4.3 * np.sin(self._air_frequency * self._elapsed + self._air_phase)
            breath = 1.35 * np.sin(math.tau * 0.68 * self._elapsed + self._breath_phase)
            airflow = self._air_strength * (wind + breath) * self._rest_tangent_x
            goal = self._bend_per_px * self._motion_gain * (inertial_bend + airflow)

            # Adjacent links share torque. Gravity acts on the deviation from
            # the artist's resting curve, which acts as a preloaded spring.
            neighbor_bend = np.diff(self._angle, axis=1)
            torque = self._spring * (goal - self._angle) - self._damping * self._spin
            gravity_bend = (
                self._rest_tangent_x * np.sin(self._angle)
                - self._rest_tangent_y * (np.cos(self._angle) - 1.0)
            )
            torque -= gravity * gravity_bend
            torque[:, :-1] += 28 * neighbor_bend
            torque[:, 1:] -= 28 * neighbor_bend
            self._spin += sub_dt * torque
            self._angle += sub_dt * self._spin
            self._spin[np.abs(self._angle) > self._angle_limit] = 0
            np.clip(self._angle, -self._angle_limit, self._angle_limit, out=self._angle)

        # Rebuild each segment by rotating its rest vector. This constrains both
        # stretching and shrinking without a projection pass or root drift.
        sine = np.sin(self._angle)
        cosine_delta = np.cos(self._angle) - 1.0
        rest_x = self._rest_vectors[:, :, 0]
        rest_y = self._rest_vectors[:, :, 1]
        offsets[:, 1:, 0] = np.cumsum(rest_x * cosine_delta + rest_y * sine, axis=1)
        offsets[:, 1:, 1] = np.cumsum(rest_y * cosine_delta - rest_x * sine, axis=1)
        return offsets
