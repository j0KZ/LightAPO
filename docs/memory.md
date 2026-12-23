# LightAPO - Floating Memory

Short internal handoff between models, chats and sessions. Newest entry first. Add date, commit/tag, files touched, summary, verification and open follow-ups. No secrets or machine-specific data.

## 2026-12-23 - graphic EQ uses about half the CPU

- `src/apo/apo_engine.cpp`: the audio and the filter are real, so the upper half of each 256-bin spectrum mirrors the lower half. `h_spec_` and `xhist` keep bins 0 to 128 and `process_block()` rebuilds the rest before the inverse FFT. A flat curve does not use this path.
- `src/tests/test_engine.cpp`: two new checks, convolution across blocks and the 127-sample latency.
- Verified: `scripts\build.bat` BUILD_OK, `test_engine` 286 PASS, `test_com` 15 PASS. The engine runs 1.8 times faster (stereo at 48 kHz went from 2.7 % to 1.5 % of one core on one PC) and differs from the previous one only by float rounding. Installed over 1.2.27 on one PC: quiet tones read back the right level from the meter, flat and with bands.
- Same change for v1.2.29 in PR #1 of the j0KZ fork.

## 2026-12-22 - the window changes its size

- Branch `redesign/15-resize`. `src/gui/window_fit.h` decides: with more room the page has more logical pixels (`g_client_w`, `g_client_h`); with less than 1120 x 728 everything gets smaller, down to 80 %. The curve, the meter, the 31 bands, the lists and the report grow, and the mixer shows more apps. Settings keeps its width.
- The size and the maximized state are always remembered (`WindowW`, `WindowH`, `WindowMaximized`, for a screen at 100 %); the position only with its setting. A position outside of all the screens is ignored.
- UI tests: `--sizes` runs only the part of the sizes (every page in five sizes, maximize and open again). Dragging the border costs about 8 ms for each step.
- Not verified: moving the window between two real screens with different scales.

## 2026-12-22 - no crackle over full scale

- Branch `fix/audio-crackle`, from `main` and also merged into `redesign/14-fixes`. The last volume guard of `LightAPO.cpp` used one gain for each block, so the volume jumped every 10 ms when the sound went over the maximum. Now it goes down in a straight line that ends at the peak and comes back in about 100 ms, without delay. Own code: nothing was taken from pull request 50 of LightSuite, which changes the same lines.
- An engine that arrives during a crossfade waits in `pending_`; before, it could replace a newer one.
- `test_com` plays a pure tone while the settings change and measures what is not that tone: 0.14 before, 0.002 now. Cost: 7 us for each block of 10 ms, only while the sound is over the maximum.
- `redesign/14-fixes` also remembers the range of Advanced (`AdvancedRange`).
- Pull requests 50 and 51 of LightSuite touch the same window. By decision of the user, the redesign does not include them.

## 2026-12-22 - redesign: open with the last settings

- Branch `redesign/13-remember`. The app opens with what is in `config.txt`; if it differs from the preset, it shows as not saved and Revert works. Before, everything without Save was lost when the app closed, also in 1.2.26.
- `config.txt` keeps the settings while the equalizer is off (the engine ignores them then). Up to 1.2.26 it was flat, so a flat file with the switch off means "use the preset".
- What Auto clip lowered stays too, as a change without Save.
- Verified: `test_engine`, and UI tests that close and open the app, also with the switch off and with a file of the older version.

## 2026-12-22 - redesign: Settings after the first try by the user

- Branch `redesign/12-settings`, on top of `11-docs`. Settings follows the usual order of other apps: General, Appearance, Equalizer, Recording, Microphone, Connectors, Help.
- Appearance was hard to understand. Each theme now shows the main window in small and one line about it; the colors are in a card named after the theme in use, with what each row changes. The accent of Windows is one more color instead of a switch.
- Added the theme Studio Black (same shape as Studio Gray, which was called Studio) and the accent Orange. New themes and accents go at the end of their `enum`, because the number is saved; `kThemeOrder` is the order on screen.
- `redesign/11-docs` was installed on a real computer: the new audio component works there, with peak and LUFS from real sound.
- Verified: UI tests, the seven themes and 125, 150 and 200 %.

## 2026-12-22 - redesign: README, pictures and documents

- Branch `redesign/11-docs`, the last one. New README text and pictures; the old GIF and collages are gone because they showed the old window.
- `--readme` in the UI tests makes the pictures with made-up apps, connectors and sound.
- Order for the pull requests: `fix/*` branches, `feat/accessibility-pr`, then `redesign/01-themes` to `redesign/11-docs`. `docs/redesign/plan.md` says which stage is in each branch.
- Verified: full build, `test_engine`, `test_com` and the UI tests with every page in the six themes.
- Next: review by the owner, install and try it on a real computer with `docs/testing-checklist.md`, version bump, address for Send report.

## 2026-12-22 - redesign stage 10: Presets and Recordings inside the window

- Branch `redesign/10-windows`. The last two separate windows are now pages, so everything is in one window and works with the keyboard and screen readers. About 900 lines less.
- The preset field of the main page opens a menu to change the preset without leaving the equalizer; its last line opens the page.
- `presets_window.*` is `presets.*` and `recordings_window.*` is `recordings.*`, without drawing. New `page_lists.cpp` and `list_logic.h`.
- Renaming a preset keeps its earlier versions (before, they stayed with the old name). Names with letters of any language work in the prompts.
- Tray texts match the window: PC audio, Auto level, Settings, Recordings.
- Verified: engine and UI tests, the six themes, playback with a silent file. Not verified: Copy into other programs (the code did not change).

## 2026-12-22 - redesign stage 9: report of a problem

- Branch `redesign/09-diagnostics`. Settings, Help has a field for what happened, a preview and Copy, which gives a GitHub issue ready to paste. The log can be left out.
- The old report is gone: the new one is shorter, has no preset name in the system part, hides the folder of any user, and leaves out the header of the installation log, which had the names of the user and of the computer (the released version copies them).
- Send report is written and tested, but hidden: `kReportEmail` in `page_help.cpp` is empty. A long text goes through the clipboard because some mail apps cut long links.
- The message loop uses the `W` functions; with the `A` ones the text boxes lose letters of other languages.
- Verified: engine and UI tests, the six themes, and the report with the real data of one computer. Not verified: the draft in real mail apps.

## 2026-12-22 - redesign stage 8: microphone, connectors and other drivers

- Branch `redesign/08-devices`. The Microphone and Connectors pages have a list of devices. Before, the microphone page only looked for Realtek.
- New `src/gui/microphone.*` (any driver) and `src/gui/connectors.h`; `rtk_audio.*` keeps only what depends on Realtek. New rows: Level and Automatic gain. The recorder can use a microphone other than the default one.
- Connectors of any brand come from Windows (place, color, plugged in). They can be changed only with Realtek; the page says why when there is none (USB, Bluetooth, screen, virtual).
- When the Realtek driver does not say where its connectors are, Windows does. The use of each one was also wrong in that case (see `fix/connector-use`).
- The level opens the microphone while its page is on screen, in its own thread, and keeps nothing.
- Verified with a read-only program on an ALC1220 board and a USB card: connectors, places and colors match the board. UI tests with made-up cards.
- Not verified: changing the use of a connector, automatic gain and format on real devices; the level with a real microphone; noise and echo on cards that are not Realtek.

## 2026-12-22 - redesign stage 7: Spectrum

- Branch `redesign/07-spectrum`. In `Advanced`, the sound that comes out of the equalizer is drawn behind the curve (input spectrum plus the curve). A button and a switch in Settings turn it off.
- Uses the `flat.bin` tap of the recorder, only while visible, and erases it when it stops. The audio engine did not change.
- Painting got cheaper: `WM_PAINT` uses a DIB section with the size of what changed and skips what is between two separate parts; square shapes use `FillRect`.
- Weight with sound: 0.193 % CPU in `Original`, 0.462 % with the spectrum (it was 1.0 % before the cheaper painting).
- Not verified: the spectrum with real sound in the installed app.

## 2026-12-22 - redesign stage 6: Simple and Advanced on screen

- Branch `redesign/06-simple-advanced`. `page_eq.cpp` draws the three modes; the selector is in the top bar and Settings has an Equalizer page with 4, 6 or 8 bands for Simple.
- Gestures: drag moves frequency and gain (Shift is finer), wheel changes the width, double-click on a point goes back to 0 dB, double-click on the curve of Advanced adds a band, right click opens its menu, arrows and Delete work from the keyboard.
- Only the chosen point is listed for screen readers; the others are reached with the numbered buttons (Simple) or the arrows (Advanced).
- `Control` gained `fine`, `side` and `twice`; the wheel now obeys `wheel` on every control.

## 2026-12-22 - redesign stage 5: mixer inside the window

- Branch `redesign/05-mixer`. `page_mixer.cpp` replaces `mixer_window.*`: the line under the recorder opens and closes it, the equalizer gets shorter and nothing else changes size. Open or closed is remembered.
- Five apps fit; arrows appear with more. Closing the mixer, quitting or a shutdown of Windows gives back the sound of the apps muted by a solo; hiding in the tray does not.
- Long names now end in "..." everywhere (`ui_text.cpp` skipped those three dots before).
- Weight with sound: 0.294 % CPU closed, 0.300 % open. Not verified: volume and solo of real apps through the new panel.

## 2026-12-22 - redesign stage 4: new window and Settings

- Branch `redesign/04-window`, on top of `03-meter`. The window is 1120x728: equalizer in the middle, recorder and mixer below it, Master with vertical meter, LUFS and Windows volume at the right. Settings has a list of pages and replaces More, Microphone and Connectors.
- `eq_gui.cpp` lost all its painting and hit testing (5,787 to about 2,900 lines). Pages are functions over `ui_kit`; see `AGENTS.md`. The mixer still opens in its own window.
- `LightAPOTest.exe` now uses a made-up sound card (`src/tests/fake_audio.cpp`), so the UI tests press every control. They also check that hovering a control changes that control and nothing else, on every page, and that everything fits at 125, 150 and 200 %.
- Weight, before and after, measured with the new `--weight`: visible without sound 0.360 to 0.016 % CPU; with sound 0.365 to 0.278 %; private memory 4.7 to 3.5 MB.
- Not verified: real recording and real Realtek controls through the new window.

## 2026-12-22 - redesign approved on paper (docs only, nothing programmed)

- Added `docs/redesign/` (research, plan in 14 stages, exact theme colors, sketches, English summary for the owner) and `skills/lightapo-redesign/SKILL.md`; listed the skill in `AGENTS.md`.
- Decisions: equalizer stays the center; Simple, Advanced and Original modes, each with its own bands and a shared Bass point; the GUI sends 512 `graphic_eq` points, so the engine does not change; mixer becomes a folding panel; Preamp stays in the Master column; Auto clip is dimmed while the limiter is on; colors come from `palettes.md`.
- Verified: links, contrast of all 609 color pairs, sketches rendered without cut or overlapping text. No code was changed.
- Next: talk with the owner, then get approval before stage 1. The six fix branches below go first.

## 2026-12-22 - pre-redesign audit and fixes (local branches, not pushed)

- Base `8d53ea3`. One local branch per PR: `fix/installer-hardening`, `fix/clean-uninstall`, `fix/settings-hover-offset`, `fix/minimize-to-taskbar`, `fix/recording-on-shutdown`, `feat/accessibility`. The first five are independent and merge without conflicts; `feat/accessibility` goes on top of them. `local/integration` holds everything.
- Uninstall now removes settings, autostart, logs and the MPO change made by the app; presets, history and config stay unless the user asks. The Realtek popup setting is left as is on purpose.
- Fixed: row highlight above the settings list, minimize hiding the window, recordings and settings lost on shutdown, a change lost when another program was reading `config.txt`, no size limit for config files.
- Accessibility: `page_controls()` in `eq_gui.cpp` describes every painted control for the keyboard, UI Automation and the FlaUI tests in `src/tests/ui` (isolated copy, invisible desktop). Not covered yet: Mixer, Presets and Recordings windows.
- Verified locally: builds, `test_engine` 224 PASS, `test_com` exit 0, installer and uninstaller helper tests, 35 UI checks repeated 15 times; the tests fail when the old bugs are put back. App stays at 0 % CPU when idle.
- Not verified: real install/uninstall with the new scripts, the new CI steps on GitHub, a real recording during shutdown, Narrator by hand.
- Signing: `v1.2.26` is unsigned. SignPath Foundation is the chosen route; the owner has to apply. Pending are version metadata in the exe and dll, a code signing policy and privacy text in the README, and the release workflow.

## 2026-12-22 - v1.2.27, safer setup

- `src/setup/setup.cpp` and `scripts/build.bat`: setup loads DLLs only from System32, never from the folder it runs in (usually Downloads). It removes links without following them.
- `scripts/install.ps1`: the legacy `%ProgramData%\LightEQ` folder is migrated only when Administrators or SYSTEM own it; links are skipped and only `.txt` and `.json` files are copied.
- Verified: `scripts\build.bat` BUILD_OK, `test_engine` 205 PASS, `test_com` 7 PASS and the new `src/tests/test_installer.ps1` 6 PASS (it also runs in CI). With test DLLs next to it, the code of the 1.2.26 setup loads one of them and this one loads none; the same with administrator rights in an update on a real PC, with a local build that has these setup changes.
- Not verified yet: uninstall and a clean PC.

## 2026-12-22 - LightSuite organization migration

- Repository moved from `LeSoviet/LightAPO` to `LightSuite/LightAPO`; local origin updated.
- Updated release/license badges and download links (`README.md`), update-check API and release URL validation (`src/common/update_check.cpp`, `src/gui/eq_gui.cpp`) and test expectations (`src/tests/test_engine.cpp`) from `LeSoviet` to `LightSuite`.
- Verified: `scripts\build.bat` BUILD_OK, `test_engine` exit 0, `test_com` exit 0; locally installed build hash matches `build\LightAPO.exe` and the app was reopened.

## 2026-12-22 - v1.2.26 release

- Fixes presets window sections: bundled profile names always appear under "Default presets" and only non-bundled profiles under "Your presets" (`src/gui/presets_window.cpp`).
- Verified: `scripts\build.bat` BUILD_OK, `test_engine` exit 0, `test_com` exit 0; packaged `dist\LightAPO-v1.2.26-win64.zip` and `LightAPO-Setup.exe`; installed locally with matching hash.

## 2026-12-22 - presets sections by bundled name

- Presets window classified bundled profiles by content comparison against embedded RCDATA; older installed profile copies without the new limiter fields were flagged as user presets (13 items in "Your presets"). Changed `src/gui/presets_window.cpp` so bundled names are always in "Default presets" and only non-bundled profiles are in "Your presets".
- Verified: `scripts\build.bat` BUILD_OK, `test_engine` exit 0, `test_com` exit 0; local install hash matches build; presets window screenshot shows YOUR PRESETS (4) and DEFAULT PRESETS (9).

## 2026-12-22 - v1.2.25 mixer button placement

- Main header restored to preset selector + Cancel/Save + More + Bypass; Mixer button moved into the Peak meter card at the left of the L/R bars, vertically centered. Removed the "Peak meter" label; GR readout moved under the Mixer button when the limiter is on; meter bars restored to their original x/width.
- Verified: `scripts\build.bat` BUILD_OK, `test_engine` exit 0, `test_com` exit 0; packaged `dist\LightAPO-v1.2.25-win64.zip` and `LightAPO-Setup.exe`.

## 2026-12-22 - delivery rule clarified

- Updated the workspace `AGENTS.md`, LightAPO `AGENTS.md` and `skills\lightapo-engineering\SKILL.md` to require delivering the updated installed LightAPO build running and visible for the user after every edit/fix/feature (not only releases); build/test artifacts or `build\LightAPO.exe` alone are not a deliverable. Same delivery rule clarified for LightAPM and LightMonitor docs.
- Docs/rule files only; no code changes.

## 2026-12-22 - v1.2.24 release

- Release `v1.2.24` packages the installer security checks (`install.ps1`, setup error path, diagnostics log path), complete-profile presets with explicit limiter defaults, main header Mixer button, themed horizontal-bar mixer with shared preset controls and crisp alpha icons, and the DirectWrite ellipsis lifetime fix.
- Verified: `scripts\build.bat` BUILD_OK, `test_engine` exit 0, `test_com` exit 0; `release-local.ps1 -NoInstall` packaged `dist\LightAPO-v1.2.24-win64.zip` and `LightAPO-Setup.exe` with matching SHA-256 files.

## 2026-12-22 - local polish: security, presets, mixer, icons

- Installer (`scripts/install.ps1`, `src/setup/setup.cpp`, `src/gui/diagnostics.cpp`): refuse reparse-point/junction or non-Administrators/SYSTEM-owned `%ProgramData%\LightAPO`; reject reparse points for fixed data paths; move `install.log` to `%SystemRoot%\Logs\LightAPO-install.log`; diagnostics reads it with legacy fallback. Verified script parser + helper behavior (user-owned dir refused, installed admin-owned dir accepted, junction refused); full UAC install smoke pending.
- Presets (`resources/profiles/*.txt`, `resources/default_config.txt`, `README.md`): preset remains a complete profile including limiter/normalizer; all bundled profiles now carry explicit limiter defaults. Limiter edits use existing Save/Ignore flow.
- GUI/mixer (`src/gui/eq_gui.cpp`, `src/gui/mixer_window.cpp`, `src/gui/mixer_window.h`, `src/gui/ui_text.cpp`): Mixer button in main header; mixer UI reworked to the main window's horizontal-bar style (960x824, card header, Applications rows with Volume/Pan bars, Output card with L/R meters, Limiter card); mixer header mirrors the main preset controls (preset selector opens Presets, Cancel/Save when unsaved, Close) sharing the active profile state; app icons use shell image-list + alpha-preserving DIB extraction; System sounds uses SIID_DESKTOPPC; ellipsis trimming sign lifetime fixed in DirectWrite helper.
- Verified: `scripts\build.bat` BUILD_OK, `test_engine` and `test_com` exit 0; light mixer screenshot inspected; theme changes propagate through `mixer_set_theme`.

## 2026-12-22 - pending work checklist

- Added `docs/todo.md` with actionable LightAPO checklist: PR #48 silence-gap fix, installer reparse-point/log hardening, preset = complete profile (EQ + limiter/normalizer) persistence and built-in defaults, mixer button in main window + themed mixer UI rework.
- Merged PR #49 on `main` (`832a039`); fixed PR #48 with a silence-gap reset in `FlatFallback`, added continuous-audio tests, and merged it as `ab56058` (included `bc58655`).
- Verified on the merged PR branch before merge: `scripts\build.bat` BUILD_OK, `test_engine` and `test_com` exit 0.
- Next: preset/profile persistence decision, mixer button + themed mixer UI, installer security follow-up with Jokz.

## 2026-12-22 - README presentation polish

- `README.md`, `docs/screenshots/icon.png`: centered icon/title/badge header with release, Windows, C++17, Win32, APO/WASAPI and Media Foundation badges, quick links, centered demo/screenshots and consistent Author section. Content/compatibility matrix preserved.
- Docs only; no code or build changes. Verified all referenced image files exist.

## 2026-12-22 - v1.2.23 compatibility hardening release

- Recorder (`src/gui/audio_recorder.cpp`): Media Foundation init failures now report the failed stage and HRESULT and mention installing the Media Feature Pack on Windows N/KN; MP3 flow unchanged.
- APO (`src/apo/LightAPO.cpp`, `src/tests/test_com.cpp`): documented and asserted that `APOInitSystemEffects`/`2`/`3` share the endpoint-properties prefix; `Initialize` accepts SE2/SE3 sized data while keeping the Windows 10 legacy path. `test_com` covers SE2 and SE3 initialization.
- GUI (`src/gui/eq_gui.cpp`): unavailable Realtek states clear stale control state, ignore hidden control hit tests, avoid writing Realtek settings, and show a driver hint on the Microphone page.
- Docs (`README.md`): added compatibility/support matrix covering Windows 10 22H2/11 x64, N/KN Media Feature Pack, shared-mode-only APO/loopback, DRM, new endpoints, Realtek driver requirement, admin rights and the Windows 11 CAPX/`IAudioSystemEffects3` limitation.
- Verified: `scripts\build.bat` BUILD_OK, `test_engine` exit 0, `test_com` exit 0 (including SE2/SE3 init). Tagged `v1.2.23` and published via Release workflow.

## 2026-12-22 - v1.2.21 release

- Release `v1.2.21` via the `Release` CI workflow. Docs/rules follow-up: interaction-direction guidance in `AGENTS.md`/skills and this memory; binaries retain the v1.2.20 feature set with the version stamp updated.
- Verified: `scripts\build.bat` BUILD_OK, `test_engine` and `test_com` exit 0, local install hash matches build.

## 2026-12-22 - interaction direction rule

- Added the interaction-direction rule (wheel up = increase value / scroll toward top; drag up/right = increase; scrollbar thumb moves with offset) to `AGENTS.md` and `skills\lightapo-engineering\SKILL.md`.
- Audited LightAPO slider/knob drags, wheel handlers and list scrollbars (main EQ, mixer, presets/history, recordings): directions are consistent; LightMonitor native trackbar wheel was inverted and fixed in the LightMonitor repo.

## 2026-12-22 - v1.2.20 release

- Release `v1.2.20` via the `Release` CI workflow. Includes README cleanup, UI spacing/text hierarchy rules, presets window scrollbars plus user/default sections (edited default detection), tray left-click status notification with `NIF_REALTIME` throttle, and installer auto-launch of LightAPO after install.
- Verified locally: `scripts\build.bat` BUILD_OK, `test_engine` exit 0, `test_com` exit 0, `release-local.ps1` install hash matches build, presets window checked visually.

## 2026-12-22 - UI spacing and text hierarchy rules

- Added mandatory UI spacing (4/8/12/16 px scale, >= 8 px gutters, centered scrollbars) and text hierarchy rules to `AGENTS.md` and `skills\lightapo-engineering\SKILL.md`; mirrored the rule in LightMonitor's `AGENTS.md` and skill.
- Presets window hierarchy: added small semibold font (`g_small_bold_font`), exposed `small_bold_font`/`title_font` to `PresetsHost`; title 26 semibold, subtitle small secondary, column headers 14 semibold primary, section headers small semibold uppercase secondary, body standard, status feedback small semibold accent.
- Verified: `scripts\build.bat` BUILD_OK, `test_engine` and `test_com` exit 0, installed local build, visually checked presets window screenshot.

## 2026-12-22 - installer auto-launch, tray notification throttle, presets sections

- `src/setup/setup.cpp`: after a successful install, launches `LightAPO.exe` through the shell user token (`CreateProcessWithTokenW`, `explorer.exe` fallback) before the success dialog. Setup message flow otherwise unchanged.
- `src/gui/tray.cpp` and LightMonitor `src/lightmonitor.c`: tray status notifications use `NIF_INFO | NIF_REALTIME` so repeated left clicks discard instead of queueing stale toasts.
- Presets window (`presets_logic.*`, `presets_window.cpp`, `resources/LightAPO.rc`): added visible draggable scrollbars for profiles/history; profiles grouped into "Your presets" (created or edited by user) above "Default presets". Bundled profile RCDATA is embedded in the GUI exe to detect edited defaults by content comparison; user-first order also applies to tray preset list.
- Verified: `scripts\build.bat` BUILD_OK, `test_engine` exit 0 (new scrollbar/section checks), `test_com` exit 0, local install matches build, presets window visually checked (sections, scrollbar spacing, scrolling).

## 2026-12-22 - tray left-click status notification

- Single left click on the tray icon now shows a Windows notification with `EQ: On/Off` and `Preset: <active preset>` instead of opening the tray menu; right click still opens the menu and double click restores the window.
- Added `tray_status_summary()` in `src/gui/tray_logic.h`, wired it in `src/gui/eq_gui.cpp` (`TIMER_TRAY_CLICK`) and covered it with two `test_engine` checks.
- Verified: `scripts\build.bat` BUILD_OK, `test_engine` exit 0, `test_com` exit 0.

## 2026-12-22 - README cleanup

- Rewrote `README.md` into concise sections (EQ/output, mixer, recorder, Realtek, desktop integration, download/install, requirements, screenshots, build) and tightened build/release instructions.
- Docs only; no code or build changes. Verified all referenced screenshots and license file exist.

## 2026-12-22 - v1.2.19 issue 16 refactor merged

- Merged PRs #44 (presets/history), #45 (diagnostics report), #46 (tray icon/menu), #47 (recordings window), rebasing each onto main to resolve shared-file conflicts (`eq_gui.cpp`, `scripts/build.bat`, `src/tests/test_engine.cpp`).
- `src/gui/eq_gui.cpp` reduced from 6921 to 5196 lines; modules live in `presets_window.*`/`presets_logic.*`, `diagnostics.*`/`diagnostics_logic.*`, `tray.*`/`tray_logic.h`, `recordings_window.*`/`recordings_window_logic.h`.
- Rebase integration: recordings `open_recordings_window` and `copy_file_to_clipboard` now use the recordings module from tray/recorder paths (`tray_open_recordings`, `recordings_host()`); tray host callback signature unchanged.
- Verified: `scripts\build.bat` BUILD_OK, `test_engine` 183 PASS / 0 FAIL (presets, diagnostics, tray, recordings checks all in one binary), `test_com` PASS, GUI smoke (main + More render correctly). Closed issue #16 with v1.2.19 release.

## 2026-12-22 - #16 refactor PRs (pending review)

- Four independent PRs from `main` (`cef1502`), each moving one module out of `src/gui/eq_gui.cpp` with no behavior changes and Win32-free logic covered by `test_engine` (all built with `scripts\build.bat`, `test_engine` + `test_com` green):
  - #44 `refactor/presets-history`: presets/history helpers + presets window (`presets_window.*`, `presets_logic.*`), eq_gui 6921 -> 6259, 91 PASS.
  - #45 `refactor/diagnostics-report`: diagnostics report (`diagnostics.*`, `diagnostics_logic.*`), eq_gui -> 6655, 102 PASS.
  - #46 `refactor/tray-icon-menu`: tray icons/menu (`tray.*`, `tray_logic.h`), eq_gui -> 6691, 109 PASS.
  - #47 `refactor/recordings-window`: recent recordings window (`recordings_window.*`, `recordings_window_logic.h`), eq_gui -> 6341, 118 PASS.
- Branches are parallel from main, so they conflict on shared files (`eq_gui.cpp`, `scripts/build.bat`, `src/tests/test_engine.cpp`); merge order will need rebasing.
- Worktrees under `..\lightapo-wt\{presets,diagnostics,tray,recordings}` kept for review follow-ups. Do not merge until owner review.

## 2026-12-22 - v1.2.18 window layout polish

- Fixed window size for all pages (`kClientH = 824`); removed the per-page resizing experiment (user disliked the window jumping).
- More page: header title aligned with Back; Diagnostics card same internal padding as Updates (24 px, h=88, 40 px button); Updates/Diagnostics gaps even with ~16 px bottom margin.
- Main page fills the window: peak meter card moved down (y=508, bars 532/552, scale 568, CLIP block+hit+text all consistent), recorder card y=600 h=208 with content shifted down (+12 px) and recorder meter scale below the L/R rows (no overlap with the "R" label).
- Local-only iteration first, then released as v1.2.18.

## 2026-12-22 - v1.2.17 per-endpoint flat ring and optional signing

- Release `v1.2.17` (CI workflow). PR #42 (fixes #4): APO reads `PKEY_AudioEndpoint_GUID` from `pAPOEndpointProperties` and uses `flat-<endpoint GUID>.bin` (`lighteq_flat_path_for_endpoint`), legacy `flat.bin` fallback; removed persistent `write_lock`/`ref_count` (magic `LEF3`); recorder opens default endpoint ring then legacy and falls back to WASAPI loopback if the tap sequence stalls >1.5 s; install/uninstall clear legacy and per-endpoint rings.
- PR #43 (refs #11): optional Authenticode signing in `Release` workflow via repo secrets `WINDOWS_PFX_BASE64` / `WINDOWS_PFX_PASSWORD`; signs exe/dll, rebuilds setup with `scripts\build.bat setup`, signs setup; skipped when secrets absent. Certificate still needed to actually sign.
- Remaining open: #16 (more `eq_gui.cpp` modules), #4 live hardware verification of multi-endpoint capture.
- #11 closed as not planned: no paid Authenticode certificate; CI build + GitHub provenance attestations + SHA-256 are in place and the workflow keeps optional signing steps ready for `WINDOWS_PFX_BASE64` / `WINDOWS_PFX_PASSWORD` secrets if a certificate or free OSS signing service becomes available.

## 2026-12-22 - v1.2.16 preset helpers module

- Release `v1.2.16` (CI workflow). PR #41 (refs #16): extracted `trim_copy`, `valid_preset_name`, `history_date_key`, `history_label` from `eq_gui.cpp` into `src/common/preset_utils.{h,cpp}` with 9 new `test_engine` checks; `build.bat` compiles the module in GUI and test_engine targets.
- Remaining open: #16 (more modules from `eq_gui.cpp`), #11 (Authenticode certificate), #4 (pagefile-backed per-endpoint shared ring replacing `flat.bin`).

## 2026-12-22 - v1.2.15 limiter smoothing, mixer and install wait

- Release `v1.2.15` (published by Release CI workflow). Merged contributor PRs #38, #39, #40:
  - #38: limiter moved to `src/apo/limiter.{h,cpp}` with moving-minimum release + box-filter smoothing, new limiter tests in `test_engine`; default release kept automatic (0 ms) as follow-up on main; `build.bat` test_com also excludes `atls.lib`.
  - #39 / #30: per-app **Mixer** window in `src/gui/mixer_window.*`, `mixer_sessions.*`, `mixer_logic.h`, `ui_theme.h` (volume, pan, mute, solo with saved `MixerSoloMuted` recovery, meters, master volume + limiter controls incl. `limiter_lookahead_ms`). Opened from tray `Mixer...`. Follow-up on main removed the header Mixer button so the preset selector keeps its 244 px width (no ellipsis); Auto clip stays paused while limiter is on.
  - #40: `install.ps1` waits for `LightAPO`/`LightEQ` processes to exit and retries DLL/EXE copy for ~5 s.
- Remaining open issues: #16 (split remaining `eq_gui.cpp` modules), #11 (Authenticode signing pending certificate), #4 (pagefile-backed per-endpoint shared ring replacing `flat.bin`).

## 2026-12-22 - v1.2.14 soft output limiter

- Release `v1.2.14` (version bump commit `af6164b`, PR #37). Published by the `Release` GitHub Actions workflow (build + tests + SHA-256 + build provenance attestation). Installed locally and verified.
- #29 soft limiter: `src/apo/apo_engine.cpp/.h` implements a stereo-linked 3 ms lookahead limiter (instant attack, hold, exponential release, no RT allocations) after EQ/preamp/low-shelf, also active when EQ is bypassed. `src/common/config_format.*` adds `limiter_enabled` (default off), `limiter_ceiling_db` (-12..0, default -1), `limiter_release_ms` (0 = auto 80 ms). `src/common/meter_shared.h` publishes gain reduction dB. GUI exposes Tray > Output limiter (Enabled, Ceiling, Release) and `GR x.x dB` in the Peak meter. Diagnostics reports limiter settings.
- Tests: `test_engine` covers parser clamp, ceiling enforcement, linked stereo gain, 271-sample total latency at 48 kHz and quiet passthrough; `test_com` covers APO + flat capture checks.
- Earlier same day: #35 single-precision runtime FFT (`v1.2.13`), #36 extracted update check helpers to `src/common/update_check.*` with tests (first step of #16), #27 replaced #31 for flat-tap heartbeat/cleanup, #34 UTF-8 preset/recording paths, #33 CI release workflow, #32 hard safety limiter, #28 flat-curve fast path. `v1.2.12` and `v1.2.13` also built by CI.
- Open issues: #30 per-app mixer proposal, #16 split remaining `eq_gui.cpp` modules, #11 Authenticode signing (needs certificate), #4 pagefile-backed per-endpoint shared ring replacing `flat.bin`. #3 closed as fixed by #27.
- Contributor j0KZ has been greenlit on #29/#30/#4; check for duplicate/open PRs before starting work on those issues.
