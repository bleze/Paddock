# Paddock

A Windows desktop app (C++20 / Qt 6) for running large language models on your own PC with
[llama.cpp](https://github.com/ggml-org/llama.cpp). It reads your hardware and your model files, works out
settings that fit, starts `llama-server`, watches it so it stops before Windows runs out of memory, and points
coding agents such as Claude Code, OpenCode or Codex at it.

![Configure page: recommended settings and where every byte goes](docs/screenshots/launch.png)

## What it does

- **Setup in a few clicks.** On a fresh PC a setup screen checks the hardware, picks folders, downloads the
  llama.cpp build that matches your graphics card (with the CUDA runtime) and suggests a first model that runs
  well on this PC.
- **Settings that fit.** For each model Paddock simulates where the weights, KV cache and lookup tables go (VRAM,
  RAM, disk), recommends context size, KV cache type, threads, GPU/CPU split, an expert cache for MoE models,
  prompt batch, prompt cache and MTP speculative decoding, and runs pre-flight checks before it starts anything.
  Three presets trade speed for context: **Fast**, **Balanced** and **Long context**.
- **A server that doesn't take the PC down.** Live GPU/CPU load, temperature, VRAM, RAM and commit graphs, a
  watchdog that stops `llama-server` before Windows runs out of commit memory, a warning when Windows moves part of
  the model out of VRAM for another program, page file advice, crash diagnosis
  from the log and exit code, and measured tokens per second.
- **Runs in the background.** Paddock stays in the notification area when you close the window, can start when
  you sign in, and answers on the server port itself: the first request loads the model, a quiet period (30
  minutes by default) unloads it again, and a request that names another model on this PC switches to it, with
  that model's own settings. Each model has a short alias (set it on the Models page), so `/model qwen` in
  Claude Code or OpenCode is enough.
- **Stays out of the way of games.** While a game, a renderer or another program keeps the GPU busy, requests load
  no model and a loaded one is unloaded once its replies are done. Programs get a 503 with `Retry-After`, and
  `/health` says `"status":"paused"`. Paddock is ready again when the program ends or has been quiet for two
  minutes. **Pause model loading** in the tray menu does the same by hand.
- **A name for each PC.** `/health` returns the PC's name, or a name and description you choose in Settings, without the API key and
  without loading a model: `{"app":"Paddock","name":"Gaming PC","status":"ok","loaded":false}`.
- **Reasoning effort per request.** Claude Code's `/effort` and the effort setting of OpenCode and other tools
  reach the model: Paddock reads which levels the model's chat template accepts and sends the nearest one, so
  `max` becomes `xhigh` on a model that stops there instead of failing.
- **Benchmark.** Starts the model with the Configure page settings and the Fast, Balanced and Long context presets,
  sends the same prompt a few times, and keeps load time, prompt and generation speed, VRAM and commit next to
  the planner's estimate.
- **Your models at a glance.** The Models page shows each model as a card with its maker's logo, alias,
  size, measured or estimated speed and what it can do (vision, reasoning, MTP), with buttons to start, configure or
  benchmark it. A list view is there for comparing many files. Under **Parts** each model shows its files by what
  they do (the model, lookup tables, vision, speed-up), lets you pick which one is used, and lists the files it
  doesn't use so you can move them to the Recycle Bin. The parts of a split model are found in any model folder.
- **Models from Hugging Face.** Browse Unsloth (or any author's) GGUF repositories and see which quant runs best
  on this PC. The search box also takes a version (`Qwen UD-Q6_K_XL` lists the models that have it), a file name or
  a huggingface.co link. **Get it** asks what you want (the version, more precise lookup tables, reading images, a separate
  speed-up head), says what each costs here, and downloads exactly those files with resume, skipping what is
  already on the PC. **All files** is there to pick files by hand.
- **Photos in Mosavo.** [Mosavo](https://bleze.dk) is a home for your photos, and with a model on your PC it can
  describe them, so you can search for what's on them. One button on the Mosavo page installs llama.cpp and a model
  that can see and fits this PC, and opens Paddock to your home network with a key. Mosavo finds the PC by itself,
  and gets the key when you click **Allow**, with the same four digits on both.
- **Coding tools.** Install Claude Code, OpenCode, Codex, Qwen Code, Aider or Grok Build, keep them up to date,
  and start them against the local server in a terminal in your project folder, as a new session or continuing an
  earlier one (offered only when the folder has one, for Claude Code and Aider). One button in the sidebar starts
  your tool, and the model loads on its first request. OpenCode and Grok Build get every model on this PC in
  their model list. VSCodium and its Continue extension install and update from here too: **Open in VSCodium**
  opens the project with every model on this PC in Continue's model list. One checkbox gives Claude Code,
  OpenCode, Codex and Continue Paddock's web search and page reader, with the same site rules and activity log
  as Llama Chat.
- **Tool-call check.** On the Models page, **Check tool calls** tries a made-up tool through both the OpenAI and
  the Anthropic API, including handing its result back, and tells you whether a model's tool calls work before
  a coding agent stalls on them.
- **More than one GPU.** With two or more cards Paddock plans each one: it splits the layers between
  them, keeps a margin free on each, shows a VRAM bar per card, and lets you choose which cards to use.
- **Web access in the chat.** One checkbox gives Llama Chat a DuckDuckGo search and a page reader, built into
  Paddock (it runs as an MCP server for llama-server), so nothing extra is installed. Only public sites can be
  read, not your PC or network. A Web activity window lists every search and page, with allow and block
  lists (a site and its subdomains, or a whole ending like `cn`) and an optional "ask me first" for new sites.
- **llama.cpp updates.** Checks GitHub for new builds and installs them next to the current one, so you can switch
  back.

| | |
|---|---|
| ![This PC](docs/screenshots/system.png) | ![Local models](docs/screenshots/models.png) |
| **This PC**: CPU, GPU, RAM bandwidth, page file and disks | **Models**: a card per model, with its alias and speed |
| ![Hugging Face](docs/screenshots/hub-files.png) | ![Coding tools](docs/screenshots/tools.png) |
| **Hugging Face**: the best quant for this PC, per file | **Coding tools**: install, configure and start agents |
| ![Pick a first model](docs/screenshots/setup-4.png) | ![Start a coding tool](docs/screenshots/tool-start.png) |
| **First start**: a model that runs well here | **Start a tool**: project folder and session |
| ![Benchmark](docs/screenshots/bench.png) | ![In the background](docs/screenshots/settings-background.png) |
| **Benchmark**: measured speed next to the estimate | **In the background**: tray, load on demand, sleep, idle unload |

![Web activity: every search and page the chat opened, with allow and block lists](docs/screenshots/web-activity.png)

## Requirements

- Windows 10 or 11, 64-bit.
- An NVIDIA, AMD or Intel GPU helps a lot but isn't required. Models that don't fit in VRAM run partly on the
  CPU from system RAM. Two or more GPUs are used together, so their VRAM adds up.
- AMD and Intel cards run through llama.cpp's Vulkan build and are planned and watched like NVIDIA ones, without
  temperature and power. This part has not been tried on a real AMD or Intel card yet: please report how it goes.
  Graphics built into the processor have no memory of their own, so models are planned for RAM.
- A page file. Without one, Windows can't back the memory llama.cpp commits while loading a model, which is the
  most common cause of crashes. Paddock tells you when to set a fixed size.

## Install

Download `Paddock-<version>-setup.exe` from the releases page and run it. It installs per user (no admin rights)
into `%LOCALAPPDATA%\Programs\Paddock`. On first start the setup screen downloads llama.cpp and a model.

Paddock looks for a new release when it starts (Settings → Paddock, where **Check now** also is) and offers
to update: it downloads the installer, closes, installs the new version and starts again.

## Using it

1. **Configure**: pick a model and press one of the recommended presets (**Fast**, **Balanced** or **Long context**).
   The right-hand side shows the expected speed, where memory goes, and anything that needs attention.
2. **Start model**: Paddock switches to the **Server** page and shows the log and live graphs. The model is
   ready when the health check turns green. Each card on the Models page has the same button, which starts the
   model with its saved settings and stays on that page.
3. **Coding tools**: pick a tool (install it from here if it's missing), then use **Start in terminal** or the
   button at the bottom of the sidebar. Choose the project folder, then **New session**, **Continue last** or
   **Pick a session…**.
4. **Web access** (optional): tick **Web access in Llama Chat** on the Configure page before starting the model.
   **Web activity…** shows what the chat searched and read. Block or allow a site from there, or set sites on
   neither list to **Ask me first** to get a popup on each new site (no answer within about 40 seconds blocks it).
5. **In the background** (Settings): with **Load the model when a request comes in** on, Paddock listens on the
   server port and runs llama-server behind it on a private port. Programs keep using the same address. The
   status bar says **Idle** while nothing is loaded. `/v1/models` lists every model on this PC, and a request for
   another model's alias (or any part of its name only that model has) waits until the running model's requests
   are done, then loads it. After a crash or a watchdog stop, requests get an error until you start the model
   in Paddock again.
   With a llama.cpp build that has it, **Run models through llama.cpp's router** (on by default) runs
   llama-server without a model and lets it start a llama-server per model, from settings Paddock writes for
   each one. Paddock still checks every model before it loads. **Keep up to N models loaded at once** keeps
   several models in memory when they fit next to each other; a request for one more unloads the one used
   longest ago, or all of them when the new one only fits alone. **Let the model sleep after N min** frees the
   model's VRAM and RAM but keeps its llama-server, so the next request wakes it in seconds.
6. **Switch models** from a tool: `/model <alias>` in Claude Code, or pick the model in OpenCode's `/models`
   list. The aliases are on the Models page (double-click the alias or press F2 to change it) and on the Coding tools page.
   Llama Chat doesn't know `/model`; there it is just a message to the model.
7. **Benchmark**: pick a model and the settings to compare, then **Run benchmark**. A running model is stopped
   for the test and started again afterwards; programs get a "busy" answer meanwhile.

Launchers in `%USERPROFILE%\.paddock\bin` (such as `claude-local.cmd`) set the endpoint, model and context for
that one session, so your normal tool settings stay untouched. Config changes Paddock makes are backed up first
and can be removed again.

## Build

Requirements: Visual Studio 2022 or later (MSVC), CMake 3.25+, Qt 6.12 (msvc2022_64) with the Svg module.

Create `CMakeUserPresets.json` pointing at your Qt:

```json
{
  "version": 6,
  "configurePresets": [
    {
      "name": "local-release",
      "inherits": "release",
      "cacheVariables": { "Qt6_DIR": "C:/Qt/6.12.1/msvc2022_64/lib/cmake/Qt6" }
    }
  ],
  "buildPresets": [{ "name": "local-release", "configurePreset": "local-release", "configuration": "Release" }]
}
```

Then:

```
cmake --preset local-release
cmake --build --preset local-release
```

The app lands in `build/bin/Release/Paddock.exe`, with Qt and the MSVC runtime deployed next to it.

Command-line helpers:

- `--report <file>` writes what the app detects and recommends (API keys masked).
- `--simulate-gpu "NVIDIA GeForce RTX 3080,12288"` plans as if that GPU (name, MiB) were also installed, to
  try a second card before buying it.
- `--without-nvidia-smi` reads the graphics cards from Windows, as on a PC with an AMD or Intel card.
- `--screenshots <dir>` saves every page as PNG. Your user name, home folder and PC name are replaced with
  placeholders, so the images can be shared.

### Installer

```powershell
winget install JRSoftware.InnoSetup   # once
powershell -ExecutionPolicy Bypass -File scripts\build-installer.ps1
```

This builds Release and writes `dist\Paddock-<version>-setup.exe`, bundling Qt and the MSVC runtime. llama.cpp
and models are downloaded by the setup screen. Uninstalling keeps settings, llama.cpp builds and models.

GitHub Actions builds the installer on every push to `main` (download it from the workflow run's artifacts).
Pushing a tag such as `v0.9.0` that matches the version in `CMakeLists.txt` also publishes it as a GitHub
release.

## Notes

- Settings live in `%APPDATA%\Paddock\Paddock.ini`, crash reports in `%APPDATA%\Paddock\crash-reports`
  (API keys masked).
- Web access rules are in `%USERPROFILE%\.paddock\web-policy.json` and the activity log in
  `web-activity.jsonl` next to it. Only Llama Chat gets web access; coding tools started from Paddock don't.
- The API key you set on the Configure page is written in plain text into launchers and tool configs, because the
  tools need it to connect. Keep the server on `127.0.0.1` unless you mean to share it.
- Without an API key, only Llama Chat and programs can use the server; web pages from other addresses are
  refused. Set a key, or add `--cors-origins <address>` to the extra arguments, to let one in.
- Speed figures are estimates from memory bandwidth. The Server page shows the real numbers once you send a
  prompt.
- Hugging Face and GitHub requests carry no personal data; a Hugging Face token is only needed for gated or
  private repositories.

## Donate

If Paddock saves you time or just makes running models on your own PC less painful, consider saying thanks or
supporting continued development (**Donate** at the bottom of the sidebar has QR codes):

| Platform | Link | Fee |
|----------|------|-----|
| PayPal | [paypal.me/blezedk](https://paypal.me/blezedk) | ~3% |
| ⚡ Lightning | `bleze@cake.cash` | ~0% |

## License

Paddock is under the [MIT License](LICENSE). It uses [Qt](https://www.qt.io/) under the LGPL v3, linked
dynamically; see [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md) for what ships with the installer and where
to get the Qt sources.
