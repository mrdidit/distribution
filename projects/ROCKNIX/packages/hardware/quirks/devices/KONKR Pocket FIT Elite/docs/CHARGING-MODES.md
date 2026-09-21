# KONKR Pocket FIT Elite charging modes

Project author and maintainer: **mrdidit**

Hardware investigation and on-device validation: **mrdidit**

KPFE has three charging paths:

- **Normal** uses the native Qualcomm charger and is always the default.
- **Slow** is a manually selected 25 W combined dual-HL7139 profile.
- **Fast** is a manually selected 36 W combined dual-HL7139 profile.

There is no Turbo or production single-pump mode. Slow and Fast always enable
both pumps as a healthy pair.

## Validated production state

The `ROCKNIX 20260821` production image, running Linux 7.1.3, passed the
following on-device charging checks through 2026-08-22:

- sustained Slow 25 W and Fast 36 W dual-pump operation with automatic
  Qualcomm rollback;
- Fast ending normally at the 4.38 V pump-local VBAT ceiling;
- Bypass selected before attachment, after attachment, and across physical
  detach/reconnect;
- persistent Bypass across suspend/resume and reboot;
- active Slow switching directly to Bypass without a pump restart; and
- the complete Limit 80 lifecycle: inhibit at 80%, remain inhibited through
  79/78/77/76%, return to `auto` at 75%, and resume Qualcomm with both pumps
  dormant.

Active Fast-to-Bypass, suspend while a manual pump profile is active, and the
Limit 100 hand-off from the 90% pump ceiling to Qualcomm remain separate
regression checks. They are not implied by the completed checks above.

## Manual dual-pump operation

Slow and Fast are experimental, manual-only choices for the current cable
connection. Connect an eligible PD-PPS source first, then run one of:

```sh
kpfe_fast_charge enable slow --acknowledge-experimental-risk
kpfe_fast_charge enable fast --acknowledge-experimental-risk
kpfe_fast_charge status
kpfe_fast_charge disable
```

Selecting Slow or Fast while disconnected is refused and is not remembered.
It is valid to enable either profile while the cable is already connected and
Qualcomm charging is active; the coordinator performs the guarded hand-off.
Unplugging returns to Normal and a later reconnect remains on Qualcomm until a
new manual command is issued.

Changing between Slow and Fast is not a live transition. Disable the active
profile completely, wait for the Qualcomm path to be restored, and then enable
the other profile. The helper performs the initial disable before selecting a
profile.

The selected profile and enable state are not persisted. They clear on unplug,
suspend, reboot, explicit disable, PD-PPS loss, bypass, a charge-limit stop,
the 90% pump ceiling, the constant-voltage endpoint, or any coordinator fault.
None of those events can automatically restart a pump profile. A non-PPS input
continues through Qualcomm charging with both HL7139 pumps off.

Both profiles retain the common 0-50 C battery-temperature gate and all VBUS,
current, power, SOC, pump-health, and fail-closed rollback checks. Slow uses its
validated 25 W limits; Fast uses its validated 36 W limits. There is currently
no automatic Fast-to-Slow thermal derating: reaching a guard ends the manual
session and returns to Normal.

## Endpoint diagnostics

The coordinator exposes a read-only `last_end_reason` attribute, and
`kpfe_fast_charge status` reports it as `last_end_reason=TOKEN`. It is latched
event history, not a control or an indication that a session is still active.
Each loaded coordinator instance starts with `none`. Within that instance, an
accepted Slow or Fast enable resets it to `none`, and the next selected or
active manual-session end latches its reason through rollback and the following
idle state. A refused enable does not erase the previous reason.

The stable reason tokens are:

```text
none
cable-removed
source-offline
source-not-pps
charge-behaviour
soc-limit
temperature-cold
temperature-hot
battery-vbat-entry
battery-vbat-active
pump-vbat
cv-taper
manual-disable
suspend
driver-stop
```

A reboot or driver reload creates a new instance at `none`. `driver-stop` is
preserved in the reason-specific kernel message during teardown; after removal,
the coordinator sysfs attributes naturally no longer exist.

`last_end_reason` is distinct from `last_error`. The reason token identifies a
normal eligibility, safety-endpoint, lifecycle, or manual stop and can remain
latched while `last_error=0`. `last_error` remains the numeric failure result
for coordinator, pump, property-read, or rollback errors; such a fault need not
produce a graceful endpoint reason. Interpret both alongside `enabled`,
`profile`, and `state`.

The read-only coordinator `last_fault` attribute preserves the detailed first
fault snapshot after a failed Slow or Fast session. It reports `none` until a
fault occurs, remains available after rollback, and is cleared only when a new
manual profile is accepted or the driver is reloaded. Hard-trip snapshots
include the profile, state, power and current targets and limits, separate pump
currents, requested PPS voltage, and pump-local VBUS/VBAT readings. This avoids
losing the evidence when userspace observes the failure after the coordinator
has already restored Normal charging.

Reason-specific kernel messages also preserve the values that triggered each
endpoint. This telemetry is behavior-neutral: it does not change eligibility,
charging limits, safety thresholds, polling, rollback, or session-clearing
behavior.

Detailed captures and manifests are retained in the maintainer's private
validation archive and are not shipped by ROCKNIX. The provenance identifiers
below name those preserved records without creating links outside this
repository.

Fast endpoint telemetry was validated on 2026-08-21. The session ended at 62%
with `last_end_reason=pump-vbat` after the slave pump reported 4.3825 V against
the 4.38 V ceiling; rollback left both pumps off and Qualcomm charging resumed.
This proves that the observed stop near 62-63% was the intended pump-local CV
safety endpoint, not a fixed SOC cutoff, thermal stop, or implementation
failure. Private evidence:
`thermal-comparison/20260821-fast36-pump-vbat-endpoint-50-to62/FAST36-PUMP-VBAT-ENDPOINT-RESULT.md`.

## Input-power status

`kpfe_fast_charge status` appends a read-only, machine-parseable input-power
group:

```text
input_power_path=offline|qcom|dual-pump|transition|unavailable
input_power_valid=0|1
input_power_uw=<nonnegative integer>
```

`qcom` measures the Qualcomm-path USB input from USB voltage and current.
`dual-pump` measures each HL7139 input separately and reports their combined
power. Both calculations convert microvolts multiplied by microamps into
microwatts. The helper uses checked signed-64-bit arithmetic and publishes a
number only when coordinator, policy, source, and pump routing remain coherent
across the electrical sample.

Offline, transitional, failed, erroneous, or incoherent captures report an
invalid zero sentinel rather than retaining an earlier number. A changed route
during collection reports `transition`; missing or invalid data reports
`unavailable`. Normal requested-voltage regulation does not itself invalidate
an otherwise stable active pump route.

USB input power and battery charge power are different measurements. The QCOM
path can consume input power while Bypass or an inhibited Limit policy prevents
battery charging. Battery voltage/current and charge-counter movement remain
the evidence for battery-side flow.

## Bypass and charge limits

The KPFE kernel exposes bypass through the standard battery
`charge_behaviour` property:

- `auto`: permit battery charging;
- `inhibit-charge`: keep external input online while inhibiting battery
  charging.

A bypass policy selected before connection is automatically reapplied after
USB attach and PPS initialization. Ambiguous or late charger-service replies
are quarantined and fail closed with battery charging inhibited. A USB power
meter may show some input power while charging is inhibited, but USB
`online=1` only describes source presence. It does not guarantee that the
external input is providing meaningful system power. Battery current and the
charge counter establish whether the battery is charging.

Bypass-first, cable-first, and physical detach/reconnect were validated on
20260821. Cable-first produced 37/37 settled low-current and `Discharging`
samples with a flat charge counter, no automatic re-arm, no manual recovery,
and no new kernel error. Private evidence:
`thermal-comparison/20260821-cable-first-bypass/CABLE-FIRST-BYPASS-RESULT.md`.
Persistent Bypass across detach/reconnect performed exactly one automatic
re-arm and produced 35/35 settled low-current and `Discharging` samples, again
without manual recovery or a new kernel error. Private evidence:
`thermal-comparison/20260821-bypass-reconnect/BYPASS-RECONNECT-RESULT.md`.
Persistent Bypass also passed suspend/resume and reboot on 2026-08-22. Both
tests retained the saved policy, produced 35/35 settled low-current and
`Discharging` samples with flat charge counters, kept both pumps dormant, and
required no manual recovery. Private evidence:
`thermal-comparison/20260822-bypass-suspend-resume-persistence/BYPASS-SUSPEND-RESUME-RESULT.txt`
and
`thermal-comparison/20260822-bypass-reboot-persistence/BYPASS-REBOOT-PERSISTENCE-RESULT.txt`.

Switching from an active Slow profile directly to Bypass also passed on
2026-08-22. The coordinator ended the manual session with
`last_end_reason=charge-behaviour`, disabled both pumps, held all 35 settled
samples at low negative battery current with a flat charge counter, and did
not restart a pump when Normal was restored. Private evidence:
`thermal-comparison/20260822-active-slow-to-bypass-interlock/ACTIVE-SLOW-TO-BYPASS-RESULT.txt`.
The equivalent active Fast-to-Bypass regression remains pending.

The device quirk persists these independent battery policies in `system.cfg`:

- `battery.charging.mode`: `normal`, `bypass`, or `limit`;
- `battery.charging.limit`: `50`, `60`, `70`, `80`, `90`, or `100`.

They are controlled separately from the dual-pump profiles:

```sh
charging_mode normal
charging_mode bypass
charging_mode limit 80
charging_mode status
```

Normal mode selects `charge_behaviour=auto` and the standard 95%/100%
start/end thresholds. Bypass selects `inhibit-charge` without discarding the
saved limit. Limit mode writes the matching firmware-backed thresholds and
uses a five-point userspace hysteresis policy over `charge_behaviour`. The
firmware interface cannot represent an end threshold below 55%, so the 50%
selection uses 50%/55% kernel thresholds while the monitor enforces the exact
50% stop.

Charge limits work without Slow or Fast. If a manual pump profile is running,
reaching its configured end threshold stops both pumps, clears the selection,
and returns control to the normal path. For an 80% limit, charging remains
inhibited until 75%; Qualcomm may then resume, but Slow or Fast does not. With
a 100% limit, the pump profile ends at the conservative 90% pump ceiling and
Qualcomm may finish the remaining charge.

The full Limit 80 lifecycle passed on-device on 2026-08-22. Charging changed
to `inhibit-charge` at 80%, remained inhibited at every observed percentage
from 79% through 76%, returned to `auto` at 75%, and resumed through Qualcomm
only; neither pump automatically restarted. The saved policy, monitor state,
and coordinator remained coherent and no relevant charging-kernel error was
recorded. Private evidence:
`thermal-comparison/20260822-limit80-full-lifecycle-pass/LIMIT80-FULL-LIFECYCLE-RESULT.txt`.

Two earlier Limit 80 directories preserve validator findings rather than
charging failures. One run stopped when firmware briefly reported
`Not charging` at 79% despite approximately `+3.96 A` battery current; the
validator now uses coherent electrical state instead of that transient status
alone. Private evidence:
`thermal-comparison/20260822-limit80-upper-validator-false-negative/LIMIT80-FULL-LIFECYCLE-RESULT.txt`.
Another run completed the electrical lifecycle but was rejected because the
log filter treated Chipone touchscreen errors on `a90000.i2c` as charging
errors. Private evidence:
`thermal-comparison/20260822-limit80-touchscreen-filter-false-positive/LIMIT80-FULL-LIFECYCLE-RESULT.txt`.
Charging-bus checks remain strict for `a94000.i2c`; unrelated touchscreen
errors no longer contaminate charging validation. Accordingly, "kernel clean"
in charging results means no new relevant charging-kernel error, not a globally
message-free kernel.

### Known charging-icon presentation issue

At the Limit 80 endpoint, the kernel can correctly report `status=Full` while
`charge_behaviour=inhibit-charge`, battery current is negative, and the charge
counter is flat. The current EmulationStation status mapping treats `Full` as
an active charging state and can therefore leave the charging symbol visible.
This is a presentation issue, not evidence that Limit mode is still charging.
Until it is corrected, use `charging_mode status`, battery current, and charge
counter movement to distinguish active charging from an inhibited full state.

During the 2026-08-22 Limit 80 observation, the external USB meter varied from
0 W to roughly 0.5 W and on-device samples were mostly about 0.05-0.17 W while
the battery supplied the running system. That observation characterizes power
sourcing in this inhibited Limit state; it does not invalidate the confirmed
80% charging stop and must not be generalized as a completed manual-Bypass
power-source test.

The coordinator independently reads `charge_behaviour`, the end threshold,
SOC, temperature, voltage, source type, and both pumps. Selecting bypass while
a pump profile is active therefore disables both pumps, returns connected PPS
to 5 V, restores the Qualcomm input-current limit, and leaves firmware
charging inhibited. Normal Qualcomm charging, charge limits, and bypass do not
require experimental dual-pump charging.

The boot monitor has a transient PID that changes across boots. Basic BusyBox
`ps` output can abbreviate its long command line, so do not hard-code its PID or
infer that it is absent from an abbreviated process listing. Integrations
should obtain charging state from `charging_mode status`. For monitor-specific
diagnostics, inspect the full process arguments and
`/run/charging-mode-monitor.lock`; the quirk must run exactly one instance.
