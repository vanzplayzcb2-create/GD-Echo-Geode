# GD Echo · Windows beta

[Download GD Echo v0.11.0 for Geode](https://raw.githubusercontent.com/vanzplayzcb2-create/GD-Echo-Geode/main/downloads/v0.11.0/okad8m.gdecho.geode) · Geometry Dash 2.2091 · Geode 6.1.0

GD Echo tracks classic attempts and saves gameplay clips locally. The main menu shows session stats. The pause menu opens recording controls directly. You can use both without a GD Echo account.

## In-game updates

Once v0.11.0 is installed, open **ECHO → Updates** from the main menu. Echo checks this public GitHub repository once at startup unless you turn off **Auto check**. No account is required. Check now fetches the release information manually.

When a new compatible version appears, review the changes, select **Update now** and wait for **Installed**. Close and reopen GD. Echo downloads only its own versioned Windows package, verifies its SHA-256 and metadata, and saves a backup beside the installed file. If you need to roll back, close GD, move the new file out of the mods folder and rename the previous .bak to `okad8m.gdecho.geode`.

## First install or manual update

1. Close Geometry Dash. In Steam, right-click Geometry Dash and choose **Manage → Browse local files**.
2. Open `geode/mods`. If you already have `okad8m.gdecho.geode`, move that file outside the mods folder as a backup.
3. Put the downloaded `okad8m.gdecho.geode` in that folder without extracting it. Start the game and look for the replay button marked **ECHO**.

## First run

- **ECHO → Clips → Capture** sets video quality and automatic saves. **Low impact** records 720p at 30 FPS without changing the game's FPS limit.
- **Audio** lets you choose a mic, voice filter and levels. The microphone is optional. Arm the recorder before starting a normal or StartPos attempt. Wait for **REC**.
- Press **F8** to keep the current attempt when it ends. **Pause → ECHO → Save now** ends and saves the current take immediately. Pausing alone keeps recording. Losing focus can discard the take.
- **Clips → Account → Folder** opens your saved videos. Practice mode tracks stats only.

## Data and account linking

The mod saves attempt history, settings and clips under `%LOCALAPPDATA%\GDEcho`. Click timing is optional. Clips and mic audio stay on the PC. Linking an invite-only GD Echo account enables private attempt sync, including level identifiers and names, mode, progress, timing and outcome. You can pause sync or unlink. Recording presets transfer only when requested.

## Build and verification

Use a Windows C++23 toolchain with CMake, Geode CLI and the Geode SDK. Set `GEODE_SDK` to the SDK directory and run `geode build` from the repository root. A native Windows build runs the audio mixer checks. The in-game design uses runtime game sprites. No game artwork is bundled.

This is an independent beta with AI-generated code. It has not been reviewed or listed by the Geode Index. The Windows build passed automated checks. In-game layout and recording performance still need testing on real setups.

SHA-256 of the v0.11.0 package

`c1793e6025a59e8f90f10a5d6ed022646d1e846d94ec8d7742c5ad25d0859d9c`
