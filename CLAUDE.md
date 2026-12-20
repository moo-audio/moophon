# Working on MooPhon

Notes for an agent picking up this repo. What the plugin is and why it is built this way: `README.md`,
`docs/design.md` (signal path, modulators, effects, touch UI, tabs, every UI workaround and why),
`docs/analog-sound.md`, `docs/presets.md` (program recipes, level matching). The SDK's own rules:
`../sdk/mpcsdk/AGENTS.md` and `../sdk/mpcsdk/docs/`.

## Layout

The SDK (MPC Plugin Builder SDK) sits next to this repo: `../sdk/mpcsdk`. `../claw-chain` (Claw Chain, its own repo) is another
plugin of ours, kept as a reference; don't change it from here.

## Build and check

1. `py ../sdk/mpcsdk/tools/build.py . --desktop` (writes `build/params.json`, needed by skin.py).
2. `py skin.py` (draws `skins/` from `art-src/`, runs the SDK's UI generator on `ui.json` and post-processes
   TUI.json / Q-Links.json). Its warnings about tab names longer than 8 characters and `"mpe": false` are expected.
3. Build again. Expect `0 errors, 0 warnings`.
4. `../sdk/mpcsdk/.sdk-tools/host_sim.exe build/native/moophon.dll test --seconds 2` must PASS (the state round
   trip included).
5. `py ../sdk/mpcsdk/tools/preview_ui.py . --out <a scratch folder>` must report 0 problems; look at the pictures.
   `--set "Name=v"` takes normalised 0..1 values.
6. Sound: `host_sim ... render --out x.wav --program N --notes t:note:vel:dur --seconds N`. New programs are level
   matched to their group by rendering (`kProgramVolume`, see `docs/presets.md`).

## Device and installs

- The user's MPC Live III (Gen2) is on the LAN at 192.168.0.116, in developer mode. From `../sdk/mpcsdk`:
  `py tools/mpc_remote.py --address 192.168.0.116 --yes update ../../MooPhon`, then
  `py tools/mpc_remote.py --address 192.168.0.116 --yes restart` (a new build loads only after a restart).
- Install, remove and restart only after the user says yes, each time; a yes to one install does not cover the
  next build. Ask about a restart separately, and before it have the user confirm the project is saved and the MPC
  is idle: a restart during a save once wiped a project (recovered from `.MPC_tmp_backups` next to it).
- The MPC 3 desktop app must be closed before a desktop install.
- The user's MPC One (Gen1) has no network: the user installs on it by hand from the release zip.

## Rules the user set

- Talk to the user in Russian. Everything in the repo (docs, comments, commits, release notes, PR texts) in English.
- Never patch or change the SDK, its generator or tools, and don't propose such hacks; stay within what the SDK
  supports. If something can't be done that way, say so.
- Don't download or run third-party code. Reading issues with `gh` is fine.
- No other manufacturers' names or logos in the plugin, skin, screenshots, descriptions or repo docs (the hardware
  it follows is "the reference hardware").
- `process()` stays realtime-safe; parameter 0 (Volume) stays harmless.
- Don't declare the MPE parameters or MPE page by hand (SDK AGENTS.md). Parameter ids and order, program order and
  the plugin's identity are fixed for released versions: add, don't reorder.
- Commits as `mikhail-eremin <3590390+mikhail-eremin@users.noreply.github.com>`, never another noreply address.
- Each outward step (push, tag, release, catalog PR, issue comment) needs its own yes. Never reuse a release tag
  (README "Open MPC catalog").

## Firmware limits (not fixable in the plugin)

- SDK issue 9: Live III pads send external plugins only note on / off and polyphonic aftertouch; no MPE X / Y.
  The plugin takes press as max(MPE pressure, poly aftertouch).
- SDK issue 14: the MPC's menu overlay shows blank items for external plugins, so MooPhon uses no menus (big knob
  overlays and toggles instead). TUI.json has no long-press event (only Mouse Down, Double Click, Enter Pressed).
- More such findings, with what was tried: `docs/design.md`.

## DSP sources considered

From an earlier web review (nothing downloaded or run): code that may be adapted into this MIT project only from
MIT / WTFPL / public-domain sources, keeping their notices; GPL and LGPL projects are reference only. Ideas ranked by
sound per CPU: per-voice imperfection (free-running phase, static offsets, drift), pre-filter drive with
antiderivative anti-aliasing (Parker, Zavalishin, Le Bivic, DAFx 2016), filter nonlinearity at 2x only where needed,
post-EQ for oscillator reset shape (Pekonen et al., EURASIP 2011). Poly CPU on Gen1 (armv7) is still unmeasured.
