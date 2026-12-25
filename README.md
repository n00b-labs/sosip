<div align="center">

# sosip

**S**mall **O**ld-**S**chool **I**nternet **P**hone

A SIP softphone for Windows: one window, one call at a time, one `.exe`.<br>
C++20, on [baresip](https://github.com/baresip/baresip) and [RmlUi](https://github.com/mikke89/RmlUi).

<img src="docs/demo.gif" width="400" alt="A call from the dialpad, then the history and the contacts">

</div>

## What it does

- Makes and answers calls through your SIP provider: dialpad, DTMF, mute, speaker and microphone levels.
- Keeps several accounts, one of them active, over UDP or TCP.
- Lets each account have its own microphone and speaker, virtual audio cables included.
- Plays ringing and the other call sounds on a device of their own, if you choose one: ringing in the headset while the
  voice goes to a virtual cable.
- Shows the call by colour and sound: blue while it is being sent, yellow with ringing, green with a short signal once
  the other side answers, red with short beeps when it fails. The sounds are switched off in "Settings".
- Keeps a call history and an address book, both with search.
- Records calls to stereo WAV files, you on the left, the other side on the right: every call from its answer, or only
  the ones where you press REC. A recorded call has a red dot in the history; its menu plays the file or shows it in its
  folder.
- Puts a call on hold: you do not hear each other, and the other side hears music. A melody is built in; "Settings"
  takes your own file (MP3, WAV, M4A, WMA, FLAC or AAC, its first five minutes) or switches the music off, and then the
  server decides what is heard.
- Do not disturb, and auto answer for calls that come from your account's server.
- Closing the window leaves it in the tray, so calls keep arriving.
- Can be driven by an AI agent through MCP, from a server inside the window or a separate one.

## What it does not do

- No encryption: neither TLS for SIP nor SRTP for the sound.
- No STUN, TURN or ICE.
- Only the G.711 codecs (PCMA, PCMU).
- No conference calls.

## What it needs

- Windows 10 or 11, x64.
- An account at a SIP provider or on your own PBX.

To build it yourself:

- Visual Studio 2022 or its Build Tools, with the C++ x64 tools.
- Git, CMake 3.20 or newer and Ninja on `PATH`.

## How to build

```powershell
./build.ps1
```

The script finds Visual Studio, downloads the libraries at pinned versions into `third_party/`, builds them and then
sosip, and runs the unit tests. Later runs skip the downloads. The result is `build/sosip.exe`; it needs the
`build/assets` folder beside it.

## How to start

1. Download `sosip-<version>-win64.zip` from [Releases](https://github.com/n00b-labs/sosip/releases), unpack the whole
   folder and start `sosip.exe`. There is nothing to install. The program is not signed, so Windows SmartScreen may
   warn: "More info", then "Run anyway". If you built it yourself, start `build/sosip.exe`.
2. On the "Settings" tab press "+ New account" and fill in the login, server, port, transport and password.
3. Choose the microphone and the speaker on the same tab.
4. When the bar at the bottom says "Online", type a number on the "Phone" tab and press "Call".

To quit, use "Exit" in the menu of the tray icon.

## Where the data is

Everything is in `%APPDATA%\sosip`:

| file | what is in it |
|---|---|
| `accounts.json` | the accounts; passwords are encrypted with Windows DPAPI for your Windows user |
| `contacts.json`, `history.json` | the address book and the call history |
| `settings.json` | the window's settings and the MCP server's port and token |
| `recordings\` | the recorded calls, about 2 MB a minute; another folder can be chosen in "Settings", best on this computer: a network drive that does not answer holds up the call |
| `hold_music\` | copies of the music you chose for held calls, so the originals can go; sosip never deletes them |
| `sosip.log` | the log |

## Version

`sosip --version` prints the version and the commit it was built from, for example `sosip 0.1.0 (abc1234)`; the
"Settings" tab and the file's properties show them too. The version is written in `project(sosip VERSION ...)` in
`CMakeLists.txt`. `mcp/pyproject.toml` has a copy, and the build stops when the two differ.

## Command line

```powershell
sosip --version
sosip --list-devices
sosip --account list
sosip --account add --login alice --server sip.example.com --port 5060 --password-stdin
sosip --account remove --id <id>
```

`--password-stdin` reads the password from standard input, so it never appears among the arguments. The `--headless`
modes are for tests: they bind SIP to 127.0.0.1.

## Agents (MCP)

The simplest way is the server inside the window: turn it on in "Settings" → "MCP server", press "Copy client config"
and run the copied command. For Claude Code it looks like this:

```powershell
claude mcp add --transport http sosip-app http://127.0.0.1:8765/mcp
```

It listens on 127.0.0.1 only. An agent connected to it can place real calls, and without a token so can any program on
your computer: turn on "Require token" if you do not trust them all. Passwords are never given out, and changing the
server of an account needs its password again.

The second server, in `mcp/`, is started by the client. It also reports when the window is closed and runs the
command-line modes. It needs [uv](https://docs.astral.sh/uv/):

```powershell
uv tool install --editable ./mcp
claude mcp add --scope user sosip -- sosip-mcp
```

Its tools and details: [mcp/README.md](mcp/README.md).

## How to package

```powershell
./package.ps1
```

It builds sosip and its libraries once more into `build/dist`, with the C++ runtime linked in, and writes
`dist/sosip-<version>-win64.zip` and its SHA-256. It refuses uncommitted changes, and an archive that has a folder or
the user name of your machine inside.

## Tests

```powershell
./build/sosip_tests.exe                              # unit tests
./tests/integration/loopback.ps1 -Audio ausine       # two copies call each other on 127.0.0.1
./tests/integration/register.ps1                     # registration against a fake server; needs Python
python tests/integration/window_security.py          # hostile peers and clients against a real window; needs Python
python tests/integration/window_recording.py         # recording and hold in a real window; needs Python
python tests/integration/window_hold_music.py        # what the other side hears on hold; needs Python
cd mcp; uv run pytest                                # the MCP server
```

The repository has git hooks that refuse secrets and paths of one machine. Turn them on once per clone:
`git config core.hooksPath .githooks` ([details](.githooks/README.md)).

## Responsible use

The software is provided as is, without warranty of any kind. Laws on recording calls differ between countries: tell
the other side, and get their consent where the law asks for it. Do not rely on sosip for emergency calls.

## Licences

The code: MIT with a rider that grants no rights to OpenAI, Anthropic and those acting for them, see
[LICENSE](LICENSE). The libraries and the fonts keep their own licences:

| what | licence |
|---|---|
| [re](https://github.com/baresip/re), [baresip](https://github.com/baresip/baresip) | BSD 3-Clause |
| [RmlUi](https://github.com/mikke89/RmlUi) | MIT |
| [FreeType](https://freetype.org) | FreeType License |
| [OpenSSL](https://www.openssl.org) | Apache 2.0 |
| the fonts Play and Russo One, in `assets/ui/fonts` | SIL Open Font License 1.1, the text beside each font |
