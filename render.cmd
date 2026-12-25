@echo off
rem Full render: raw rgb24 frames piped straight from film.exe into ffmpeg.
rem Must run under cmd.exe so the pipe carries raw bytes (PowerShell re-encodes stdout).
setlocal
set HERE=%~dp0
cd /d "%HERE%."
"%HERE%film.exe" --pipe --from 0 --to 360 2>"%HERE%progress.txt" | "ffmpeg.exe" -y -loglevel error -stats -f rawvideo -pix_fmt rgb24 -s 960x400 -r 24 -i - -c:v libx264 -preset medium -crf 20 -pix_fmt yuv420p -movflags +faststart "%HERE%..\film.mp4" 2>"%HERE%ffmpeg.log"
echo FF_EXIT=%ERRORLEVEL%>>"%HERE%ffmpeg.log"
