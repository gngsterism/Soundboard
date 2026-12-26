# Soundboard

Play sounds and music through your mic in Discord and games. A small native Windows app: one exe under 0.5 MB, about 20 MB of memory, and close to zero CPU in the tray.

![Soundboard](docs/screenshot.png)

**[Download Soundboard.exe](https://github.com/gngsterism/Soundboard/releases/latest)**

## Features

- Play, pause and skip around in any sound, with a volume slider on each one
- Global hotkeys that work while you are in a game
- Coloured categories, filters and search
- Drag and drop files, or paste a YouTube or MyInstants link
- Separate volumes for your mic, what others hear and what you hear
- Runs from the tray and can start with Windows

## Setup

1. Install [VB-CABLE](https://vb-audio.com/Cable/), a free virtual microphone, and restart your PC.
2. [Download `Soundboard.exe`](https://github.com/gngsterism/Soundboard/releases/latest), put it in a folder of its own and run it. It finds your mic and the cable by itself.
3. In Discord and in your games, choose **CABLE Output** as the microphone.
4. In Discord, turn off noise suppression, echo cancellation and automatic gain control. They remove music.

Windows may say "Windows protected your PC", because the app is not code-signed. Click **More info**, then **Run anyway**.

Keep Soundboard running while you talk, because your voice goes through it too. Closing the window keeps it in the tray.

### Pasting links (optional)

Put [`yt-dlp.exe`](https://github.com/yt-dlp/yt-dlp/releases/latest) next to `Soundboard.exe`, and install [ffmpeg](https://ffmpeg.org/) and [Node.js](https://nodejs.org/). ffmpeg also lets you add `.ogg`, `.opus` and `.webm` files. Only download what you have the right to use.

## Build

You need Windows 10 or 11 and Visual Studio 2022 (or its Build Tools) with **Desktop development with C++**.

```bat
build.bat
```

To run the tests, which need ffmpeg:

```bat
tests\make-fixtures.bat
build-tests.bat
build\test.exe build\fixtures decode
```

The other test parts are `voices`, `seek` and `mic`.

## Games and anti-cheat

Soundboard uses only normal Windows audio and hotkey features. It does not touch other programs, hook the keyboard or press keys for you. No anti-cheat vendor has reviewed it or VB-CABLE, so use it at your own risk.

## License

[MIT](LICENSE)
