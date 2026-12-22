sosip @VERSION@: a SIP softphone for Windows. One window, one call at a time, one .exe.

Needs: Windows 10 or 11, x64, and an account at a SIP provider or on your own PBX. Nothing else to install.

1. Unpack the whole folder anywhere. sosip.exe needs the "assets" folder beside it.
2. Start sosip.exe. It is not signed, so Windows SmartScreen may warn: "More info", then "Run anyway".
3. On the "Settings" tab press "+ New account" and fill in the login, server, port, transport and password.
4. Choose the microphone and the speaker on the same tab.
5. When the bar at the bottom says "Online", type a number on the "Phone" tab and press "Call".

Closing the window leaves sosip in the tray, so calls keep arriving. To quit, use "Exit" in the menu of the tray icon.

What it does not do:
- no encryption: neither TLS for SIP nor SRTP for the sound;
- no STUN, TURN or ICE;
- only the G.711 codecs (PCMA, PCMU);
- no conference calls: the CONF button is there, but switched off.

Accounts, contacts, history, recordings and the log are in %APPDATA%\sosip. To remove sosip, delete this folder and
that one.

Command line: sosip --version, sosip --list-devices, sosip --account list.

The software is provided as is, without warranty of any kind. Laws on recording calls differ between countries: tell
the other side, and get their consent where the law asks for it. Do not rely on sosip for emergency calls.

Licence: LICENSE. The libraries and the fonts keep their own: licenses\THIRD-PARTY.txt.
