@echo off
rem Generates the test sounds with ffmpeg into build\fixtures.
set "F=%~dp0..\build\fixtures"
if not exist "%F%" mkdir "%F%"
cd /d "%F%"
set "FF=ffmpeg -v error -y -f lavfi -i"
%FF% "sine=f=1000:r=44100:d=3,volume=4" -ac 1 mono44.wav
%FF% "sine=f=1000:r=48000:d=3,volume=4" -ac 2 st48.mp3
%FF% "sine=f=1000:r=44100:d=3,volume=4" -ac 2 st.m4a
%FF% "sine=f=1000:r=96000:d=3,volume=4" -ac 2 st96.flac
%FF% "sine=f=1000:r=48000:d=3,volume=4" -ac 2 -c:a libvorbis st.ogg
%FF% "sine=f=1000:r=48000:d=3,volume=4" -ac 2 -c:a libopus st.opus
%FF% "aevalsrc='0.5*sin(2*PI*(500*t+5*t*t))':s=48000:d=120" -ac 2 climb.wav
for %%x in (m4a flac) do ffmpeg -v error -y -i climb.wav climb.%%x
ffmpeg -v error -y -i climb.wav -q:a 0 climbv.mp3
echo junk> bad.mp3
