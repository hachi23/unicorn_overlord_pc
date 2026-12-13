# Issue 136 Windows handoff

Branch `investigate/136-1440p-blur` contains the experimental 1440p option from
`d6b4977`. The original artifact is unresolved. No blur-specific fix is claimed.

On an RX 9070 XT (Windows driver 32.0.32015.7029), the native renderer reported
2560x1440. The Unicorn Ring battle map was panned in multiple directions using
a copy of slot 01. No obvious block breakup appeared in the 33 native captures.
A hidden SDL window was used for capture. Graphics settings and restart tests passed.

The original removal in `9f61a20` predates the native renderer in `aac548f`.
The last pre-removal revision `5fc0722` built locally and reported 2560x1440
on the shadPS4 path. The test stopped before the battle-map comparison.

On the next PC, use a separate checkout of `5fc0722` with its own submodules
and a copy of a battle save. Compare 1080p, 1440p and 4K on the same camera
route. Record the driver, renderer and map. Check the bottom foreground
during motion. Use VW_FRAME_DUMP_TRIGGER and VW_DUMP_DIR on the old build,
and VW_NATIVE_SHOT_TRIGGER on native. Keep the world map canvas unchanged
(see issue 69). Screenshots and saves are not committed.
